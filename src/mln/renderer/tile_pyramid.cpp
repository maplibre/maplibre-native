#include <mln/renderer/tile_pyramid.hpp>
#include <mln/renderer/paint_parameters.hpp>
#include <mln/renderer/render_source.hpp>
#include <mln/renderer/tile_parameters.hpp>
#include <mln/renderer/query.hpp>
#include <mln/map/transform.hpp>
#include <mln/math/clamp.hpp>
#include <mln/math/log2.hpp>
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

// The DEM tile each tile of the terrain mesh draws from: its own, or past the source's maxzoom its
// ancestor at it (the mesh goes deeper than the DEM). A tile at the maxzoom takes the overscaled zoom
// util::tileCover gives it. Nearest `origin` first when there is one, as a cover gives its tiles.
// Tiles of the mesh shallower than the source's minzoom have none.
std::vector<OverscaledTileID> demTilesOfMesh(const std::vector<UnwrappedTileID>& meshTiles,
                                             const Range<uint8_t>& zoomRange,
                                             const int32_t tileZoom,
                                             const std::optional<std::array<double, 2>>& origin) {
    std::unordered_set<UnwrappedTileID> seen;
    std::vector<OverscaledTileID> tiles;
    for (const auto& meshTile : meshTiles) {
        if (meshTile.canonical.z < zoomRange.min) continue;
        const auto z = std::min(meshTile.canonical.z, zoomRange.max);
        const UnwrappedTileID demTile(meshTile.wrap, meshTile.canonical.scaledTo(z));
        if (seen.insert(demTile).second) {
            tiles.emplace_back(
                z == zoomRange.max ? std::max<int32_t>(tileZoom, z) : z, demTile.wrap, demTile.canonical);
        }
    }
    if (origin) {
        const auto distance2 = [&](const OverscaledTileID& id) {
            const double scale = static_cast<double>(1u << id.canonical.z);
            const double dx = (id.canonical.x + 0.5) / scale + id.wrap - (*origin)[0];
            const double dy = (id.canonical.y + 0.5) / scale - (*origin)[1];
            return dx * dx + dy * dy;
        };
        std::ranges::stable_sort(
            tiles, [&](const OverscaledTileID& a, const OverscaledTileID& b) { return distance2(a) < distance2(b); });
    }
    return tiles;
}
} // namespace

TilePyramid::TilePyramid(const TaggedScheduler& threadPool_)
    : cache(threadPool_),
      observer(&nullObserver) {}

TilePyramid::~TilePyramid() = default;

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
                         std::function<std::unique_ptr<Tile>(const OverscaledTileID&, TileObserver*)> createTile) {
    emptyTileIDs.clear();

    // If we need a relayout, abandon any cached tiles; they're now stale.
    if (needsRelayout) {
        cache.clear();
    }

    // If we're not going to render anything, move our existing tiles into
    // the cache (if they're not stale) or abandon them, and return.
    if (!needsRendering) {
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
        // The walk stops at the cap below instead of covering the whole view first: an exaggerated
        // terrain stands every tile up into the view, and the cover then ran to a quarter of a million
        // tiles a frame to keep a few hundred.
        .tileLimit = parameters.coverTileLimit,
        .tileLimitOrigin = parameters.coverTileLimitOrigin,
        .elevationProvider = parameters.elevationProvider,
        .tileLodOrigin = parameters.tileLodOrigin,
        .minZoomReach = parameters.coverMinZoomReach,
        .requestedCenterZoom = zoom + util::log2(util::tileSize_D / tileSize)};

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
                // The prefetch cover is that many zooms coarser than the zoom the view asks for (before
                // a raster source's max zoom clamp), so it asks for that many fewer.
                util::TileCoverParameters panCoverParameters = tileCoverParameters;
                panCoverParameters.requestedCenterZoom = *tileCoverParameters.requestedCenterZoom -
                                                         (overscaledZoom - panZoom);
                panTiles = util::tileCover(panCoverParameters, panZoom, zoomRange);
            }
        }

        // The terrain's DEM source takes the mesh's tiles instead (below), so its own cover would be
        // walked for nothing
        const bool demOfMesh = parameters.meshTiles && !parameters.meshTiles->empty();
        if (!demOfMesh) {
            idealTiles = util::tileCover(tileCoverParameters, idealZoom, zoomRange, tileZoom);
        }
        if (parameters.mode == MapMode::Tile && type != SourceType::Raster && type != SourceType::RasterDEM &&
            idealTiles.size() > 1) {
            mln::Log::Warning(mln::Event::General,
                              "Provided camera options returned " + std::to_string(idealTiles.size()) +
                                  " tiles, only " + util::toString(idealTiles[0]) + " is taken in Tile mode.");
            idealTiles = {idealTiles[0]};
        }

        // Where the source is the terrain's DEM: the tile each mesh tile draws from and no other. The
        // source's own cover takes its zooms from a different range than the mesh's and in places
        // picked the children of a mesh tile. Keeping only the mesh tiles and their ancestors then
        // left that mesh tile with no DEM: drawn flat at sea level, under its neighbors' skirts.
        if (demOfMesh) {
            idealTiles = demTilesOfMesh(*parameters.meshTiles, zoomRange, tileZoom, parameters.tileLodOrigin);
            // The coarser tiles asked for first while panning: the DEM tiles' ancestors
            std::unordered_set<UnwrappedTileID> drawnFrom;
            for (const auto& demTile : idealTiles) {
                for (int32_t z = demTile.canonical.z; z >= 0; --z) {
                    const UnwrappedTileID ancestor(demTile.wrap, demTile.canonical.scaledTo(static_cast<uint8_t>(z)));
                    if (!drawnFrom.insert(ancestor).second) break;
                }
            }
            std::erase_if(panTiles, [&](const OverscaledTileID& id) { return !drawnFrom.contains(id.toUnwrapped()); });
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

    // Stores a list of all the tiles that we're definitely going to retain.
    // There are two kinds of tiles we need: the ideal tiles determined by the
    // tile cover. They may not yet be in use because they're still loading. In
    // addition to that, we also need to retain all tiles that we're actively
    // using, e.g. as a replacement for tile that aren't loaded yet.
    std::set<OverscaledTileID> retain;

    auto retainTileFn = [&](Tile& tile, TileNecessity necessity) -> void {
        if (retain.emplace(tile.id).second) {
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

    // One function renders for both passes below, so that updateRenderables is compiled once. The
    // pan pass only retains its tiles.
    bool renderPass = false;
    auto renderTileFn = [&](const UnwrappedTileID& tileID, Tile& tile) {
        if (!renderPass) {
            return;
        }
        addRenderTile(tileID, tile);
        previouslyRenderedTiles.erase(tileID); // Still rendering this tile, no need for special fading logic.
        tile.markRenderedIdeal();
    };

    renderedTiles.clear();

    if (!panTiles.empty()) {
        algorithm::updateRenderables(getTileFn,
                                     createTileFn,
                                     retainTileFn,
                                     renderTileFn,
                                     panTiles,
                                     emptyPrefetchedTiles,
                                     zoomRange,
                                     maxParentTileOverscaleFactor);
    }

    renderPass = true;
    algorithm::updateRenderables(getTileFn,
                                 createTileFn,
                                 retainTileFn,
                                 renderTileFn,
                                 idealTiles,
                                 tiles,
                                 zoomRange,
                                 maxParentTileOverscaleFactor);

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
