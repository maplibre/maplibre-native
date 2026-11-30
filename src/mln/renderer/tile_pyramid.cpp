#include <mln/renderer/tile_pyramid.hpp>
#include <mln/renderer/paint_parameters.hpp>
#include <mln/renderer/render_source.hpp>
#include <mln/renderer/tile_parameters.hpp>
#include <mln/renderer/tile_warming.hpp>
#include <mln/storage/file_source.hpp>
#include <mln/storage/resource.hpp>
#include <mln/storage/response.hpp>
#include <mln/util/async_request.hpp>
#include <mln/util/tileset.hpp>
#include <mln/renderer/query.hpp>
#include <mln/map/transform.hpp>
#include <mln/math/clamp.hpp>
#include <mln/actor/scheduler.hpp>
#include <mln/util/projection.hpp>
#include <mln/util/tile_cover.hpp>
#include <mln/util/tile_range.hpp>
#include <mln/util/enum.hpp>
#include <mln/util/logging.hpp>

#include <mln/algorithm/update_renderables.hpp>

#include <mapbox/geometry/envelope.hpp>

#include <cmath>
#include <algorithm>
#include <unordered_set>

namespace mln {

using namespace style;

namespace {
TileObserver nullObserver;
const std::map<OverscaledTileID, std::unique_ptr<Tile>> emptyPrefetchedTiles;
} // namespace

TilePyramid::TilePyramid(const TaggedScheduler& threadPool_)
    : cache(threadPool_),
      observer(&nullObserver) {}

TilePyramid::~TilePyramid() {
    cancelWarming();
}

bool TilePyramid::isLoaded() const {
    for (const auto& pair : tiles) {
        if (!pair.second->isComplete()) {
            return false;
        }
    }

    return true;
}

Tile* TilePyramid::getTile(const OverscaledTileID& tileID) {
    auto it = tiles.find(tileID);
    return it == tiles.end() ? cache.get(tileID) : it->second.get();
}

const Tile* TilePyramid::getRenderedTile(const UnwrappedTileID& tileID) const {
    auto it = renderedTiles.find(tileID);
    return it != renderedTiles.end() ? &it->second.get() : nullptr;
}

void TilePyramid::update(const std::vector<Immutable<style::LayerProperties>>& layers,
                         const bool needsRendering,
                         const bool needsRelayout,
                         const TileParameters& parameters,
                         const style::Source::Impl& sourceImpl,
                         const uint16_t tileSize,
                         const Range<uint8_t> zoomRange,
                         std::optional<LatLngBounds> bounds,
                         std::function<std::unique_ptr<Tile>(const OverscaledTileID&, TileObserver*)> createTile,
                         const Tileset* warmingTileset) {
    emptyTileIDs.clear();

    // If we need a relayout, abandon any cached tiles; they're now stale.
    if (needsRelayout) {
        cache.clear();
    }

    // If we're not going to render anything, move our existing tiles into
    // the cache (if they're not stale) or abandon them, and return.
    if (!needsRendering) {
        cancelWarming();
        for (auto& entry : tiles) {
            if (!needsRelayout) {
                // These tiles are invisible, we set optional necessity
                // for them and thus suppress network requests on
                // tiles expiration (see `OnlineFileRequest`).
                entry.second->setNecessity(TileNecessity::Optional);
                cache.add(entry.first, std::move(entry.second));
            } else {
                cache.deferredRelease(std::move(entry.second));
            }
        }

        tiles.clear();
        renderedTiles.clear();
        cache.deferPendingReleases();

        return;
    }

    handleWrapJump(static_cast<float>(parameters.transformState.getLatLng().longitude()));

    // Optionally shift the zoom level
    double zoom = util::clamp<double>(parameters.transformState.getZoom() + parameters.tileLodZoomShift,
                                      parameters.transformState.getMinZoom(),
                                      parameters.transformState.getMaxZoom());

    const auto type = sourceImpl.type;
    // Determine the overzooming/underzooming amounts and required tiles.
    int32_t overscaledZoom = util::coveringZoomLevel(zoom, type, tileSize);
    int32_t tileZoom = overscaledZoom;
    int32_t panZoom = zoomRange.max;

    const std::optional<uint8_t>& sourcePrefetchZoomDelta = sourceImpl.getPrefetchZoomDelta();
    const std::optional<uint8_t>& maxParentTileOverscaleFactor = sourceImpl.getMaxOverscaleFactorForParentTiles();
    const Duration minimumUpdateInterval = sourceImpl.getMinimumTileUpdateInterval();
    const bool isVolatile = sourceImpl.isVolatile();

    std::vector<OverscaledTileID> idealTiles;
    std::vector<OverscaledTileID> panTiles;

    util::TileCoverParameters tileCoverParameters = {
        .transformState = parameters.transformState,
        .tileLodMinRadius = parameters.tileLodMinRadius,
        .tileLodScale = parameters.tileLodScale,
        .tileLodPitchThreshold = parameters.tileLodPitchThreshold,
        .tileLodMode = parameters.tileLodMode,
        .roundZoom = type == SourceType::Raster || type == SourceType::Video,
        .elevationProvider = parameters.elevationProvider,
        .tileLodOrigin = parameters.tileLodOrigin,
        .minZoomReach = parameters.coverMinZoomReach};

    if (std::cmp_greater_equal(overscaledZoom, zoomRange.min)) {
        int32_t idealZoom = std::min<int32_t>(zoomRange.max, overscaledZoom);

        // Make sure we're not reparsing overzoomed raster tiles.
        if (type == SourceType::Raster) {
            tileZoom = idealZoom;
        }

        // Only attempt prefetching in continuous mode.
        if (parameters.mode == MapMode::Continuous && type != style::SourceType::GeoJSON &&
            type != style::SourceType::Annotations) {
            // Request lower zoom level tiles (if configured to do so) in an attempt
            // to show something on the screen faster at the cost of a little of bandwidth.
            const uint8_t prefetchZoomDelta = sourcePrefetchZoomDelta ? *sourcePrefetchZoomDelta
                                                                      : parameters.prefetchZoomDelta;
            if (prefetchZoomDelta) {
                panZoom = std::max<int32_t>(tileZoom - prefetchZoomDelta, zoomRange.min);
            }

            if (panZoom < idealZoom) {
                panTiles = util::tileCover(tileCoverParameters, panZoom, zoomRange);
            }
        }

        idealTiles = util::tileCover(tileCoverParameters, idealZoom, zoomRange, tileZoom);
        if (parameters.mode == MapMode::Tile && type != SourceType::Raster && type != SourceType::RasterDEM &&
            idealTiles.size() > 1) {
            mln::Log::Warning(mln::Event::General,
                              "Provided camera options returned " + std::to_string(idealTiles.size()) +
                                  " tiles, only " + util::toString(idealTiles[0]) + " is taken in Tile mode.");
            idealTiles = {idealTiles[0]};
        }

        // Only the tiles the terrain mesh draws from, where the source is the terrain's DEM
        if (parameters.meshTiles && !parameters.meshTiles->empty()) {
            std::unordered_set<UnwrappedTileID> drawnFrom;
            for (const auto& meshTile : *parameters.meshTiles) {
                for (int32_t z = meshTile.canonical.z; z >= 0; --z) {
                    // The tile itself and every ancestor, the zoom steps down to the root
                    const UnwrappedTileID ancestor(meshTile.wrap, meshTile.canonical.scaledTo(static_cast<uint8_t>(z)));
                    if (!drawnFrom.insert(ancestor).second) break;
                }
            }
            for (auto* cover : {&idealTiles, &panTiles}) {
                std::erase_if(*cover,
                              [&](const OverscaledTileID& id) { return !drawnFrom.contains(id.toUnwrapped()); });
            }
        }

        // The tile over each position the cover leaves out, at the cover's finest zoom.
        for (const auto& position : parameters.alsoCover) {
            const auto at = Projection::project(position, idealZoom);
            const UnwrappedTileID unwrapped(static_cast<uint8_t>(idealZoom),
                                            static_cast<int64_t>(std::floor(at.x)),
                                            static_cast<int64_t>(std::floor(at.y)));
            const OverscaledTileID extra(static_cast<uint8_t>(tileZoom), unwrapped.wrap, unwrapped.canonical);
            if (std::none_of(idealTiles.begin(), idealTiles.end(), [&](const OverscaledTileID& tile) {
                    return tile.wrap == extra.wrap &&
                           (tile.canonical == extra.canonical || extra.canonical.isChildOf(tile.canonical));
                })) {
                idealTiles.push_back(extra);
            }
        }
    }

    if (parameters.coverTileLimit > 0) {
        util::keepNearestTiles(idealTiles, parameters.coverTileLimit, parameters.coverTileLimitOrigin);
        util::keepNearestTiles(panTiles, parameters.coverTileLimit, parameters.coverTileLimitOrigin);
    }

    // After the cap, so that it keeps the tiles it did and only these go
    if (parameters.leaveOutEmptyTiles && (type == SourceType::Vector || type == SourceType::GeoJSON)) {
        const auto buildsNothing = [&](const OverscaledTileID& id) {
            return std::none_of(layers.begin(), layers.end(), [&](const auto& layer) {
                const auto& impl = *layer->baseImpl;
                return id.overscaledZ >= std::floor(impl.minZoom) && id.overscaledZ < std::ceil(impl.maxZoom);
            });
        };
        for (auto* cover : {&idealTiles, &panTiles}) {
            for (const auto& id : *cover) {
                if (buildsNothing(id)) emptyTileIDs.push_back(id.toUnwrapped());
            }
            std::erase_if(*cover, buildsNothing);
        }
        std::sort(emptyTileIDs.begin(), emptyTileIDs.end());
        emptyTileIDs.erase(std::unique(emptyTileIDs.begin(), emptyTileIDs.end()), emptyTileIDs.end());
    }

    updateWarming(parameters, sourceImpl, tileSize, zoomRange, tileCoverParameters, idealTiles, warmingTileset);

    // Stores a list of all the tiles that we're definitely going to retain.
    // There are two kinds of tiles we need: the ideal tiles determined by the
    // tile cover. They may not yet be in use because they're still loading. In
    // addition to that, we also need to retain all tiles that we're actively
    // using, e.g. as a replacement for tile that aren't loaded yet.
    std::set<OverscaledTileID> retain;
    std::size_t viewPendingNow = 0;

    auto retainTileFn = [&](Tile& tile, TileNecessity necessity) -> void {
        // Its request ahead is on its way: the tile waits for that one rather than ask again
        // (updateWarming lets go of the request once the wait is over)
        if (necessity == TileNecessity::Required &&
            (warming.contains(tile.id.canonical) || heldBack.contains(tile.id.canonical))) {
            necessity = TileNecessity::Optional;
        }
        if (retain.emplace(tile.id).second) {
            if (necessity == TileNecessity::Required && !tile.isLoaded()) ++viewPendingNow;
            tile.setUpdateParameters({.minimumUpdateInterval = minimumUpdateInterval, .isVolatile = isVolatile});
            tile.setNecessity(necessity);
        }

        if (needsRelayout) {
            tile.setLayers(layers, parameters.globalState);
        }
    };
    auto getTileFn = [&](const OverscaledTileID& tileID) -> Tile* {
        auto it = tiles.find(tileID);
        return it == tiles.end() ? nullptr : it->second.get();
    };

    // The min and max zoom for TileRange are based on the updateRenderables
    // algorithm. Tiles are created at the ideal tile zoom or at lower zoom
    // levels. Child tiles are used from the cache, but not created.
    std::optional<util::TileRange> tileRange = std::nullopt;
    if (bounds) {
        // A variable-zoom cover asks for tiles finer than the nominal zoom near the camera, so
        // a bounded source has to size its range to its own max zoom. Capping at the nominal
        // zoom refuses those tiles, and updateRenderables drops the parents they would have
        // replaced without a fallback, which reads as the layer blinking to the background.
        const bool variableZoom = parameters.tileLodMode == TileLodMode::Distance ||
                                  parameters.tileLodMode == TileLodMode::Adaptive;
        int32_t maxZoom = variableZoom ? zoomRange.max : std::min(tileZoom, static_cast<int32_t>(zoomRange.max));
        tileRange = util::TileRange::fromLatLngBounds(*bounds, zoomRange.min, maxZoom);
    }
    auto createTileFn = [&](const OverscaledTileID& tileID) -> Tile* {
        if (tileRange && !tileRange->contains(tileID.canonical)) {
            return nullptr;
        }
        std::unique_ptr<Tile> tile = cache.pop(tileID);
        if (!tile) {
            tile = createTile(tileID, observer);
            if (!tile) return nullptr;
            tile->setLayers(layers, parameters.globalState);
        }

        return tiles.emplace(tileID, std::move(tile)).first->second.get();
    };

    // Keep ancestors of the ideal cover that are already loaded (but not rendered) when asked to -
    // see TileParameters::retainAncestorLevels. Never request one: that fetched up to eight extra
    // levels and made still renders wait for them. As maplibre-gl-js does, only a parent that has
    // already loaded is bound.
    if (parameters.retainAncestorLevels > 0) {
        std::set<OverscaledTileID> ancestors;
        for (const auto& id : idealTiles) {
            const auto& c = id.canonical;
            for (uint8_t level = 1; level <= parameters.retainAncestorLevels && level <= c.z; ++level) {
                const auto az = static_cast<uint8_t>(c.z - level);
                if (az < zoomRange.min) {
                    break;
                }
                ancestors.emplace(az, id.wrap, CanonicalTileID(az, c.x >> level, c.y >> level));
            }
        }
        for (const auto& id : ancestors) {
            Tile* tile = getTileFn(id);
            if (!tile) {
                // Back from the cache only if it is complete: an incomplete one held as Optional
                // would wait on a cache-only load, and still renders on it (isLoaded)
                const auto& cached = cache.getTiles();
                if (const auto it = cached.find(id); it != cached.end() && it->second->isComplete()) {
                    tile = tiles.emplace(id, cache.pop(id)).first->second.get();
                }
            }
            if (tile && tile->isComplete()) {
                retainTileFn(*tile, TileNecessity::Optional);
            }
        }
    }

    auto previouslyRenderedTiles = std::move(renderedTiles);

    auto renderTileFn = [&](const UnwrappedTileID& tileID, Tile& tile) {
        addRenderTile(tileID, tile);
        previouslyRenderedTiles.erase(tileID); // Still rendering this tile, no need for special fading logic.
        tile.markRenderedIdeal();
    };

    renderedTiles.clear();

    if (!panTiles.empty()) {
        algorithm::updateRenderables(
            getTileFn,
            createTileFn,
            retainTileFn,
            [](const UnwrappedTileID&, Tile&) {},
            panTiles,
            emptyPrefetchedTiles,
            zoomRange,
            maxParentTileOverscaleFactor);
    }

    algorithm::updateRenderables(getTileFn,
                                 createTileFn,
                                 retainTileFn,
                                 renderTileFn,
                                 idealTiles,
                                 tiles,
                                 zoomRange,
                                 maxParentTileOverscaleFactor);

    if (warmingShared) {
        warmingShared->viewPending -= std::min(warmingShared->viewPending, viewPending);
        warmingShared->viewPending += viewPendingNow;
        viewPending = viewPendingNow;
    }

    if (TileWarmingStats& stats = tileWarmingStats();
        stats.enabled && (parameters.meshTiles || parameters.coverTileLimit > 0)) {
        const auto now = Clock::now();
        if (statsUpdated && !idealTiles.empty()) {
            const double dt = std::min(0.25, std::chrono::duration<double>(now - *statsUpdated).count());
            std::vector<std::pair<double, bool>> byDistance;
            size_t missing = 0;
            for (const auto& id : idealTiles) {
                const Tile* tile = getTileFn(id);
                const bool isMissing = !tile || !tile->isRenderable();
                const double scale = static_cast<double>(1u << id.canonical.z);
                const double dx = (id.canonical.x + 0.5) / scale + id.wrap - parameters.coverTileLimitOrigin[0];
                const double dy = (id.canonical.y + 0.5) / scale - parameters.coverTileLimitOrigin[1];
                byDistance.emplace_back(dx * dx + dy * dy, isMissing);
                if (isMissing) ++missing;
            }
            std::sort(byDistance.begin(), byDistance.end());
            size_t missingNear = 0;
            for (size_t i = 0; i < std::min<size_t>(12, byDistance.size()); ++i) {
                if (byDistance[i].second) ++missingNear;
            }
            const size_t kind = type == SourceType::RasterDEM ? 1 : type == SourceType::Raster ? 0 : 2;
            stats.missingTileSeconds[kind] += static_cast<double>(missing) * dt;
            stats.missingNearTileSeconds[kind] += static_cast<double>(missingNear) * dt;
        }
        statsUpdated = now;
    }

    for (auto previouslyRenderedTile : previouslyRenderedTiles) {
        Tile& tile = previouslyRenderedTile.second;
        tile.markRenderedPreviously();
        if (tile.holdForFade()) {
            // Since it was rendered in the last frame, we know we have it
            // Don't mark the tile "Required" to avoid triggering a new network request
            retainTileFn(tile, TileNecessity::Optional);
            addRenderTile(previouslyRenderedTile.first, tile);
        }
    }

    if (type != SourceType::Annotations && cacheEnabled) {
        auto conservativeCacheSize = static_cast<size_t>(
            std::max(static_cast<double>(parameters.transformState.getSize().width) / tileSize, 1.0) *
            std::max(static_cast<double>(parameters.transformState.getSize().height) / tileSize, 1.0) *
            (parameters.transformState.getMaxZoom() - parameters.transformState.getMinZoom() + 1) * 0.5);
        cache.setSize(conservativeCacheSize);
    } else {
        cache.setSize(0);
    }

    // Remove stale tiles. This goes through the (sorted!) tiles map and retain
    // set in lockstep and removes items from tiles that don't have the
    // corresponding key in the retain set.
    {
        auto tilesIt = tiles.begin();
        auto retainIt = retain.begin();
        while (tilesIt != tiles.end()) {
            if (retainIt == retain.end() || tilesIt->first < *retainIt) {
                // Remove the tile from the map.
                // If it requires re-layout, discard it asynchronously, otherwise keep it in the cache
                const auto key = tilesIt->first;
                if (std::unique_ptr<Tile> tile = std::move(tiles.extract(tilesIt++).mapped())) {
                    if (needsRelayout) {
                        cache.deferredRelease(std::move(tile));
                    } else {
                        tile->setNecessity(TileNecessity::Optional);
                        cache.add(key, std::move(tile));
                    }
                }
            } else {
                if (!(*retainIt < tilesIt->first)) {
                    ++tilesIt;
                }
                ++retainIt;
            }
        }
    }

    for (auto& pair : tiles) {
        pair.second->setShowCollisionBoxes(parameters.debugOptions & MapDebugOptions::Collision);
    }

    // Initialize renderable tiles and update the contained layer render data.
    for (auto& entry : renderedTiles) {
        Tile& tile = entry.second;
        assert(tile.isRenderable());
        tile.usedByRenderedLayers = false;

        const bool holdForFade = tile.holdForFade();
        for (const auto& layerProperties : layers) {
            const auto* typeInfo = layerProperties->baseImpl->getTypeInfo();
            if (holdForFade && typeInfo->fadingTiles == LayerTypeInfo::FadingTiles::NotRequired) {
                continue;
            }
            tile.usedByRenderedLayers |= tile.layerPropertiesUpdated(layerProperties);
        }
    }

    cache.deferPendingReleases();
}

void TilePyramid::cancelWarming(const bool keepViewCount) {
    if (warmingShared) {
        warmingShared->inFlight -= std::min(warmingShared->inFlight, warming.size());
        if (!keepViewCount) warmingShared->viewPending -= std::min(warmingShared->viewPending, viewPending);
    }
    if (!keepViewCount) viewPending = 0;
    tileWarmingStats().aheadLetGo += warming.size();
    warming.clear();
    cameraHeading = false;
    aheadIDs.clear();
    heldBack.clear();
}

void TilePyramid::onWarmed(const CanonicalTileID& id, const Response&) {
    const auto it = warming.find(id);
    if (it == warming.end()) return;
    // Outlives this call: it is the request whose callback this is
    const auto finished = std::move(it->second.request);
    const double took = std::chrono::duration<double>(Clock::now() - it->second.started).count();
    warming.erase(it);
    ++tileWarmingStats().aheadAnswered;
    if (warmingShared) {
        if (warmingShared->inFlight > 0) --warmingShared->inFlight;
        warmingShared->roundTripSeconds += 0.25 * (took - warmingShared->roundTripSeconds);
    }

    // Whatever came back, the tile is not asked for ahead again for a while.
    constexpr std::size_t remembered = 512;
    if (warmed.insert(id).second) {
        warmedOrder.push_back(id);
        if (warmedOrder.size() > remembered) {
            warmed.erase(warmedOrder.front());
            warmedUsed.erase(warmedOrder.front());
            warmedOrder.pop_front();
        }
    }

    // A tile of the view that waited for this request reads the cache: it is made again
    for (const auto& entry : tiles) {
        if (entry.first.canonical == id && !entry.second->isRenderable()) {
            warmedInView.insert(id);
            if (observer) observer->onTileChanged(*entry.second);
            break;
        }
    }
}

void TilePyramid::updateWarming(const TileParameters& parameters,
                                const style::Source::Impl& sourceImpl,
                                const uint16_t tileSize,
                                const Range<uint8_t> zoomRange,
                                const util::TileCoverParameters& viewCover,
                                const std::vector<OverscaledTileID>& idealTiles,
                                const Tileset* tileset) {
    const TileWarmingFrame* frame = parameters.warming;
    if (!frame) {
        cancelWarming();
        warmedInView.clear();
        return;
    }
    // The waiting tiles of every source's view take request slots, also those of a source that
    // asks for nothing ahead (see `busy` below), so every source counts its own (in update).
    warmingShared = frame->shared;
    if (!tileset || tileset->tiles.empty() || !parameters.fileSource ||
        !parameters.fileSource->supportsCacheOnlyRequests() || sourceImpl.isVolatile()) {
        // Without a cache a response fetched ahead has nowhere to wait
        cancelWarming(/*keepViewCount*/ true);
        warmedInView.clear();
        return;
    }
    const TileWarmingOptions& options = tileWarmingOptions();

    // Tiles whose request ahead arrived while the view waited: dropped here, made again below
    if (!warmedInView.empty()) {
        for (auto it = tiles.begin(); it != tiles.end();) {
            if (warmedInView.contains(it->first.canonical) && !it->second->isRenderable()) {
                cache.deferredRelease(std::move(it->second));
                it = tiles.erase(it);
            } else {
                ++it;
            }
        }
        warmedInView.clear();
    }

    // The cover of the view the camera is heading for, worked out as the view's own is
    std::vector<OverscaledTileID> ahead;
    if (frame->state) {
        const auto type = sourceImpl.type;
        const double zoom = util::clamp<double>(frame->state->getZoom() + parameters.tileLodZoomShift,
                                                frame->state->getMinZoom(),
                                                frame->state->getMaxZoom());
        const int32_t overscaledZoom = util::coveringZoomLevel(zoom, type, tileSize);
        if (std::cmp_greater_equal(overscaledZoom, zoomRange.min)) {
            const int32_t idealZoom = std::min<int32_t>(zoomRange.max, overscaledZoom);
            const int32_t tileZoom = type == SourceType::Raster ? idealZoom : overscaledZoom;
            util::TileCoverParameters aheadCover = viewCover;
            aheadCover.transformState = *frame->state;
            if (viewCover.tileLodOrigin) aheadCover.tileLodOrigin = frame->origin;
            ahead = util::tileCover(aheadCover, idealZoom, zoomRange, tileZoom);
            if (frame->meshTiles && !frame->meshTiles->empty()) {
                std::unordered_set<UnwrappedTileID> drawnFrom;
                for (const auto& meshTile : *frame->meshTiles) {
                    for (int32_t z = meshTile.canonical.z; z >= 0; --z) {
                        const UnwrappedTileID ancestor(meshTile.wrap,
                                                       meshTile.canonical.scaledTo(static_cast<uint8_t>(z)));
                        if (!drawnFrom.insert(ancestor).second) break;
                    }
                }
                std::erase_if(ahead, [&](const OverscaledTileID& id) { return !drawnFrom.contains(id.toUnwrapped()); });
            }
            if (parameters.coverTileLimit > 0) {
                util::keepNearestTiles(ahead, parameters.coverTileLimit, frame->origin);
            }
        }
    }

    aheadIDs.clear();
    for (const auto& id : ahead) aheadIDs.insert(id.canonical);
    cameraHeading = frame->state.has_value();
    std::set<CanonicalTileID> viewIDs;
    for (const auto& id : idealTiles) {
        viewIDs.insert(id.canonical);
        if (warmed.contains(id.canonical) && warmedUsed.insert(id.canonical).second) {
            ++tileWarmingStats().aheadUsed;
        }
    }

    // Held back: the tiles of the view that are new to it and not where the camera is heading.
    // One that stays in view, or is in view when the camera stops, is asked for as usual.
    std::erase_if(heldBack, [&](const CanonicalTileID& id) {
        return !cameraHeading || !viewIDs.contains(id) || aheadIDs.contains(id);
    });
    // Not the terrain's elevation source: its cover is the mesh's, and it also holds the tiles
    // under the eye and the centre, which the view ahead is not asked about.
    if (options.holdBackLeaving && cameraHeading && !parameters.meshTiles) {
        for (const auto& id : idealTiles) {
            if (!aheadIDs.contains(id.canonical) && !tiles.contains(id) && !cache.has(id)) {
                heldBack.insert(id.canonical);
            }
        }
    }

    // Let go of the requests the camera has turned away from, and of those a tile of the view has
    // waited on long enough: that tile then asks for itself.
    const auto handOver = std::chrono::duration<double>(options.handOverSeconds);
    for (auto it = warming.begin(); it != warming.end();) {
        if (frame->jumped) {
            it = warming.erase(it);
            if (warmingShared->inFlight > 0) --warmingShared->inFlight;
            ++tileWarmingStats().aheadLetGo;
            continue;
        }
        const bool inView = viewIDs.contains(it->first);
        const bool waitedOut = inView && std::chrono::duration<double>(Clock::now() - it->second.started) >= handOver;
        const bool turnedAway = !inView && frame->state && !aheadIDs.contains(it->first);
        if (waitedOut || turnedAway) {
            ++(waitedOut ? tileWarmingStats().aheadWaitedOut : tileWarmingStats().aheadLetGo);
            it = warming.erase(it);
            if (warmingShared->inFlight > 0) --warmingShared->inFlight;
        } else {
            ++it;
        }
    }

    // A request ahead is made only while there is a free slot for it to start in at once, with
    // some left over: one that had to wait its turn behind the view's own requests would be no
    // further ahead, and a tile of the view that waits on it (see `warming` in update) would wait
    // on a request that has not started.
    constexpr std::size_t keptFree = 4;
    const std::size_t busy = warmingShared->viewPending + warmingShared->inFlight + keptFree;
    std::size_t room = busy < util::DEFAULT_MAXIMUM_CONCURRENT_REQUESTS
                           ? util::DEFAULT_MAXIMUM_CONCURRENT_REQUESTS - busy
                           : 0;
    if (!frame->state || room == 0 || warmingShared->inFlight >= options.maxInFlight) return;

    // Nearest the camera first: that is where a missing tile shows most
    const auto distance = [&](const OverscaledTileID& id) {
        const double scale = static_cast<double>(1u << id.canonical.z);
        const double dx = (id.canonical.x + 0.5) / scale + id.wrap - frame->origin[0];
        const double dy = (id.canonical.y + 0.5) / scale - frame->origin[1];
        return dx * dx + dy * dy;
    };
    std::stable_sort(ahead.begin(), ahead.end(), [&](const OverscaledTileID& a, const OverscaledTileID& b) {
        return distance(a) < distance(b);
    });

    for (const auto& id : ahead) {
        if (room == 0 || warmingShared->inFlight >= options.maxInFlight) break;
        const CanonicalTileID& canonical = id.canonical;
        if (viewIDs.contains(canonical) || warming.contains(canonical) || warmed.contains(canonical) ||
            tiles.contains(id) || cache.has(id)) {
            continue;
        }
        Resource resource = Resource::tile(tileset->tiles.front(),
                                           parameters.pixelRatio,
                                           static_cast<int32_t>(canonical.x),
                                           static_cast<int32_t>(canonical.y),
                                           static_cast<int8_t>(canonical.z),
                                           tileset->scheme,
                                           Resource::LoadingMethod::All);
        resource.setPriority(Resource::Priority::Low);
        Warming& entry = warming[canonical];
        entry.started = Clock::now();
        ++warmingShared->inFlight;
        ++tileWarmingStats().aheadMade;
        --room;
        entry.request = parameters.fileSource->request(
            resource, [this, canonical](const Response& response) { onWarmed(canonical, response); });
    }
}

void TilePyramid::handleWrapJump(float lng) {
    // On top of the regular z/x/y values, TileIDs have a `wrap` value that specify
    // which cppy of the world the tile belongs to. For example, at `lng: 10` you
    // might render z/x/y/0 while at `lng: 370` you would render z/x/y/1.
    //
    // When lng values get wrapped (going from `lng: 370` to `long: 10`) you expect
    // to see the same thing on the screen (370 degrees and 10 degrees is the same
    // place in the world) but all the TileIDs will have different wrap values.
    //
    // In order to make this transition seamless, we calculate the rounded difference of
    // "worlds" between the last frame and the current frame. If the map panned by
    // a world, then we can assign all the tiles new TileIDs with updated wrap values.
    // For example, assign z/x/y/1 a new id: z/x/y/0. It is the same tile, just rendered
    // in a different position.
    //
    // This enables us to reuse the tiles at more ideal locations and prevent flickering.

    const float lngDifference = lng - prevLng;
    const float worldDifference = lngDifference / 360.f;
    const auto wrapDelta = static_cast<int16_t>(std::round(worldDifference));
    prevLng = lng;

    if (wrapDelta) {
        std::map<OverscaledTileID, std::unique_ptr<Tile>> newTiles;
        std::map<UnwrappedTileID, std::reference_wrapper<Tile>> newRenderTiles;
        for (auto& tile : tiles) {
            auto newID = tile.second->id.unwrapTo(tile.second->id.wrap + wrapDelta);
            tile.second->id = newID;
            newTiles.emplace(newID, std::move(tile.second));
        }
        tiles = std::move(newTiles);

        for (auto& tile : renderedTiles) {
            UnwrappedTileID newID = tile.first.unwrapTo(tile.first.wrap + wrapDelta);
            newRenderTiles.emplace(newID, tile.second);
        }
        renderedTiles = std::move(newRenderTiles);
    }
}

std::unordered_map<std::string, std::vector<Feature>> TilePyramid::queryRenderedFeatures(
    const ScreenLineString& geometry,
    const TransformState& transformState,
    const std::unordered_map<std::string, const RenderLayer*>& layers,
    const RenderedQueryOptions& options,
    const GlobalStateMap* globalState,
    const mat4& projMatrix,
    const SourceFeatureState& featureState) const {
    std::unordered_map<std::string, std::vector<Feature>> result;
    if (renderedTiles.empty() || geometry.empty()) {
        return result;
    }

    LineString<double> queryGeometry;
    queryGeometry.reserve(geometry.size());

    for (const auto& p : geometry) {
        queryGeometry.push_back(
            TileCoordinate::fromScreenCoordinate(transformState, 0, {p.x, transformState.getSize().height - p.y}).p);
    }

    mapbox::geometry::box<double> box = mapbox::geometry::envelope(queryGeometry);

    auto cmp = [](const UnwrappedTileID& a, const UnwrappedTileID& b) {
        return std::tie(a.canonical.z, a.canonical.y, a.wrap, a.canonical.x) <
               std::tie(b.canonical.z, b.canonical.y, b.wrap, b.canonical.x);
    };

    std::map<UnwrappedTileID, std::reference_wrapper<Tile>, decltype(cmp)> sortedTiles{
        renderedTiles.begin(), renderedTiles.end(), cmp};

    auto maxPitchScaleFactor = transformState.maxPitchScaleFactor();

    for (const auto& entry : sortedTiles) {
        const UnwrappedTileID& id = entry.first;
        Tile& tile = entry.second;

        const auto scale = static_cast<float>(transformState.getScale() /
                                              (1 << id.canonical.z)); // equivalent to std::pow(2,
                                                                      // transformState.getZoom() - id.canonical.z);
        auto queryPadding = maxPitchScaleFactor * tile.getQueryPadding(layers) * util::EXTENT / util::tileSize_D /
                            scale;

        GeometryCoordinate tileSpaceBoundsMin = TileCoordinate::toGeometryCoordinate(id, box.min);
        if (tileSpaceBoundsMin.x - queryPadding >= util::EXTENT ||
            tileSpaceBoundsMin.y - queryPadding >= util::EXTENT) {
            continue;
        }

        GeometryCoordinate tileSpaceBoundsMax = TileCoordinate::toGeometryCoordinate(id, box.max);
        if (tileSpaceBoundsMax.x + queryPadding < 0 || tileSpaceBoundsMax.y + queryPadding < 0) {
            continue;
        }

        GeometryCoordinates tileSpaceQueryGeometry;
        tileSpaceQueryGeometry.reserve(queryGeometry.size());
        for (const auto& c : queryGeometry) {
            tileSpaceQueryGeometry.push_back(TileCoordinate::toGeometryCoordinate(id, c));
        }

        tile.queryRenderedFeatures(
            result, tileSpaceQueryGeometry, transformState, layers, options, globalState, projMatrix, featureState);
    }

    return result;
}

std::vector<Feature> TilePyramid::querySourceFeatures(const SourceQueryOptions& options,
                                                      const GlobalStateMap* globalState) const {
    std::vector<Feature> result;

    for (const auto& pair : tiles) {
        pair.second->querySourceFeatures(result, options, globalState);
    }

    return result;
}

void TilePyramid::setCacheEnabled(bool enable) {
    cacheEnabled = enable;
}

void TilePyramid::reduceMemoryUse() {
    cache.clear();
}

void TilePyramid::setObserver(TileObserver* observer_) {
    observer = observer_;
}

void TilePyramid::dumpDebugLogs() const {
    for (const auto& pair : tiles) {
        pair.second->dumpDebugLogs();
    }
}

void TilePyramid::clearAll() {
    fadingTiles = false;
    tiles.clear();
    renderedTiles.clear();
    cache.clear();
}

void TilePyramid::addRenderTile(const UnwrappedTileID& tileID, Tile& tile) {
    assert(tile.isRenderable());
    renderedTiles.emplace(tileID, tile);
}

void TilePyramid::updateFadingTiles() {
    fadingTiles = false;
    for (auto& entry : renderedTiles) {
        Tile& tile = entry.second;
        if (tile.holdForFade()) {
            fadingTiles = true;
            tile.performedFadePlacement();
        }
    }
}

} // namespace mln
