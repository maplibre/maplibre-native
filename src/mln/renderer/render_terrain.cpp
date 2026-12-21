#include <mln/renderer/render_terrain.hpp>
#include <mln/renderer/sources/render_tile_source.hpp>
#include <mln/renderer/tile_pyramid.hpp>
#include <mln/renderer/update_parameters.hpp>
#include <mln/renderer/render_source.hpp>
#include <mln/renderer/render_tile.hpp>
#include <mln/renderer/render_pass.hpp>
#include <mln/renderer/render_tree.hpp>
#include <mln/renderer/render_static_data.hpp>
#include <mln/renderer/render_orchestrator.hpp>
#include <mln/renderer/render_target.hpp>
#include <mln/renderer/dem_elevation_provider.hpp>
#include <mln/renderer/sources/render_raster_dem_source.hpp>
#include <mln/renderer/paint_parameters.hpp>
#include <mln/renderer/change_request.hpp>
#include <mln/renderer/layer_group.hpp>
#include <mln/renderer/layers/terrain_layer_tweaker.hpp>
#include <mln/renderer/buckets/hillshade_bucket.hpp>
#include <mln/geometry/dem_data.hpp>
#include <mln/util/tile_cover.hpp>
#include <mln/tile/raster_dem_tile.hpp>
#include <mln/tile/tile.hpp>
#if MLN_RENDER_BACKEND_OPENGL
#include <mln/gl/context.hpp>
#include <mln/gl/texture_2d_array.hpp>
#include <mln/gl/drawable_gl.hpp> // gl::DrawableGL::setArrayTexture for the instanced depth DEM
#endif
#include <mln/gfx/context.hpp>
#include <mln/gfx/renderable.hpp>
#include <mln/gfx/renderer_backend.hpp>
#include <mln/gfx/drawable.hpp>
#include <mln/gfx/drawable_impl.hpp>
#include <mln/gfx/drawable_builder.hpp>
#include <mln/gfx/shader_registry.hpp>
#include <mln/gfx/color_mode.hpp>
#include <mln/gfx/texture2d.hpp>
#include <mln/shaders/shader_source.hpp>
#include <mln/shaders/terrain_layer_ubo.hpp>
#include <mln/shaders/shader_defines.hpp>
#include <mln/shaders/segment.hpp>
#include <mln/util/constants.hpp>
#include <mln/util/geo.hpp>
#include <mln/util/projection.hpp>
#include <mln/math/angles.hpp>
#include <mln/math/log2.hpp>
#include <mln/util/logging.hpp>
#include <mln/util/image.hpp>
#include <mln/util/mat4.hpp>
#include <mln/util/monotonic_timer.hpp>
#include <mln/map/transform_state.hpp>
#include <mln/map/camera.hpp>
#include <mln/util/convert.hpp>         // util::cast for the instanced depth UBO matrix
#include <mln/util/hash.hpp>            // util::hash_combine for the depth-instance set signature
#include <mln/gfx/vertex_attribute.hpp> // VertexAttributeArray for the a_instance attribute

#include <algorithm>
#include <bitset>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <iomanip>
#include <numbers>
#include <sstream>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace mln {

namespace {

// Scale and x/y offset mapping a child tile's local space into the (possibly
// ancestor) DEM tile that covers it: a child dz levels deeper occupies the
// 1/scale sub-square at (dx, dy) of the ancestor.
struct DEMSubTileOffset {
    float scale;
    float dx;
    float dy;
};

// Squared distance from `origin` (normalized web-mercator) to the tile's centre.
double tileCentreDistance2(const UnwrappedTileID& id, const std::array<double, 2>& origin) {
    const double scale = static_cast<double>(1u << id.canonical.z);
    const double dx = (static_cast<double>(id.canonical.x) + 0.5) / scale + id.wrap - origin[0];
    const double dy = (static_cast<double>(id.canonical.y) + 0.5) / scale - origin[1];
    return dx * dx + dy * dy;
}

// Whether tile `a` lies nearer `origin` than `b`. Ties go by tile ID, so the same view keeps the
// same tiles from one call to the next.
bool nearerTo(const std::array<double, 2>& origin, const UnwrappedTileID& a, const UnwrappedTileID& b) {
    const double da = tileCentreDistance2(a, origin);
    const double db = tileCentreDistance2(b, origin);
    return da < db || (da == db && a < b);
}

DEMSubTileOffset demSubTileOffset(const CanonicalTileID& child, const CanonicalTileID& ancestor) {
    const int dz = child.z - ancestor.z;
    return {.scale = static_cast<float>(1u << dz),
            .dx = static_cast<float>(child.x - (ancestor.x << dz)),
            .dy = static_cast<float>(child.y - (ancestor.y << dz))};
}

/// Bilinear interpolation of a DEM tile's texels at a point given in a (possibly descendant) tile's
/// local space, as maplibre-gl-js Terrain.getDEMElevation. Unexaggerated metres.
/// Pixel i holds the height of its cell, centred at (i + 0.5) / dim, where hillshade and
/// color-relief draw it (gl-js #8420), so a point maps to pixel coordinate uv * dim - 0.5.
/// Within half a pixel of the tile's edge that reaches into the backfilled border.
float sampleDEM(const DEMData& demData, const DEMSubTileOffset& off, float x, float y) {
    const float xInDem = (off.dx * util::EXTENT + x) / off.scale;
    const float yInDem = (off.dy * util::EXTENT + y) / off.scale;
    const auto dim = static_cast<float>(demData.dim);
    const float px = util::clamp(xInDem / util::EXTENT * dim - 0.5f, -0.5f, dim - 0.5f);
    const float py = util::clamp(yInDem / util::EXTENT * dim - 0.5f, -0.5f, dim - 0.5f);
    const auto x0 = static_cast<int32_t>(std::floor(px));
    const auto y0 = static_cast<int32_t>(std::floor(py));
    const float fx = px - static_cast<float>(x0);
    const float fy = py - static_cast<float>(y0);
    const auto tl = demData.getElevation(x0, y0);
    const auto tr = demData.getElevation(x0 + 1, y0);
    const auto bl = demData.getElevation(x0, y0 + 1);
    const auto br = demData.getElevation(x0 + 1, y0 + 1);
    const float top = tl + (tr - tl) * fx;
    const float bottom = bl + (br - bl) * fx;
    return top + (bottom - top) * fy;
}

/// Every DEM tile the source currently holds with decoded data - rendered ones and the
/// ancestors retained for elevation lookups - keyed by unwrapped tile.
struct LoadedDEMTile {
    UnwrappedTileID id;
    const DEMData* data;
};

std::vector<LoadedDEMTile> loadedDEMTiles(const RenderSource* demSource) {
    std::vector<LoadedDEMTile> out;
    std::unordered_set<UnwrappedTileID> seen;
    // Core builds without RTTI; a raster-dem render source is always a RenderTileSource.
    if (!demSource || demSource->baseImpl->type != style::SourceType::RasterDEM) {
        return out;
    }
    const auto* tileSource = static_cast<const RenderTileSource*>(demSource);
    for (const auto& [id, tile] : tileSource->getTilePyramid().getTiles()) {
        if (!tile || tile->kind != Tile::Kind::RasterDEM) {
            continue;
        }
        auto* demTile = static_cast<RasterDEMTile*>(tile.get());
        auto* bucket = demTile->getBucket();
        if (!bucket) {
            continue;
        }
        const auto& demData = bucket->getDEMData();
        if (!demData.getImagePtr() || demData.getImagePtr()->size.isEmpty() || demData.dim <= 0) {
            continue;
        }
        // Overscaled ids can share an unwrapped tile; the first one wins
        const UnwrappedTileID unwrapped = id.toUnwrapped();
        if (!seen.insert(unwrapped).second) {
            continue;
        }
        out.push_back({.id = unwrapped, .data = &demData});
    }
    return out;
}

// Set by tests only (RenderTerrain::setLeaveOutEmptyTilesForTesting)
std::atomic<bool> leaveOutEmptyTiles{true};
// Set by tests only (RenderTerrain::setSourcesEndBelowMinZoomForTesting)
std::atomic<bool> sourcesEndBelowMinZoom{true};

// Set by tests only (RenderTerrain::setMaxDEMTexturesForTesting); 0 keeps the default cap
std::atomic<size_t> demTextureCapOverride{0};

std::function<bool(const UnwrappedTileID&)> meshCoverFilter;

} // namespace

RenderTerrain::RenderTerrain(Immutable<style::Terrain::Impl> impl_)
    : impl(std::move(impl_)) {}

RenderTerrain::~RenderTerrain() = default;

std::set<UnwrappedTileID> RenderTerrain::fullSizeDrapeTilesOf(const std::set<UnwrappedTileID>& cover,
                                                              const std::array<double, 2>& origin,
                                                              const std::set<UnwrappedTileID>& hadFullSize,
                                                              size_t nearest) {
    uint8_t finestZoom = 0;
    for (const auto& id : cover) finestZoom = std::max(finestZoom, id.canonical.z);
    const auto isFinest = [&](const UnwrappedTileID& id) {
        return id.canonical.z >= finestZoom;
    };

    std::vector<UnwrappedTileID> candidates;
    for (const auto& id : cover) {
        if (isFinest(id) || hadFullSize.contains(id)) candidates.push_back(id);
    }
    std::sort(candidates.begin(), candidates.end(), [&](const UnwrappedTileID& a, const UnwrappedTileID& b) {
        return nearerTo(origin, a, b);
    });
    std::set<UnwrappedTileID> full;
    size_t taken = 0;
    for (const auto& id : candidates) {
        if (taken == nearest) break;
        if (isFinest(id)) {
            full.insert(id);
            ++taken;
        }
    }
    for (const auto& id : candidates) {
        if (full.size() >= fullSizeDrapeMax) break;
        if (hadFullSize.contains(id)) full.insert(id);
    }
    return full;
}

RenderTerrain::DrapeSizes RenderTerrain::drapeSizesFor(MapMode mode,
                                                       int drapeCap,
                                                       const std::set<UnwrappedTileID>& cover,
                                                       const std::array<double, 2>& origin,
                                                       const std::set<UnwrappedTileID>& hadFullSize) {
    if (mode == MapMode::Continuous) {
        return {.fullSizeTiles = fullSizeDrapeTilesOf(cover, origin, hadFullSize),
                .maxResizes = static_cast<size_t>(std::max(drapeCap, 0))};
    }
    return {.fullSizeTiles = fullSizeDrapeTilesOf(cover, origin, {}, fullSizeDrapeMax), .maxResizes = 0};
}

void RenderTerrain::setLeaveOutEmptyTilesForTesting(bool leaveOut) {
    leaveOutEmptyTiles = leaveOut;
}

bool RenderTerrain::leavesOutEmptyTiles() {
    return leaveOutEmptyTiles;
}

size_t RenderTerrain::meshTileCap(const size_t modeCap,
                                  const double pitch,
                                  const double fieldOfView,
                                  const bool oneZoom) {
    const bool topEdgeOnTheGround = pitch + fieldOfView / 2.0 < std::numbers::pi / 2.0;
    return oneZoom && topEdgeOnTheGround ? modeCap * 2 : modeCap;
}

std::optional<uint8_t> RenderTerrain::sourceMinZoomReach() {
    return sourcesEndBelowMinZoom ? std::optional<uint8_t>{0} : std::nullopt;
}

void RenderTerrain::setSourcesEndBelowMinZoomForTesting(bool end) {
    sourcesEndBelowMinZoom = end;
}

void RenderTerrain::setMaxDEMTexturesForTesting(size_t cap) {
    demTextureCapOverride = cap;
}

void RenderTerrain::setMeshCoverFilterForTesting(std::function<bool(const UnwrappedTileID&)> keep) {
    meshCoverFilter = std::move(keep);
}

uint8_t RenderTerrain::skirtEdges(const UnwrappedTileID& tile, const std::set<UnwrappedTileID>& cover) {
    // The two tiles' edges on the grid of the finer zoom, in tiles across the unwrapped world
    struct Box {
        int64_t x0, x1, y0, y1;
    };
    const auto boxAt = [](const UnwrappedTileID& id, int zoom) {
        const int shift = zoom - id.canonical.z;
        const int64_t x = static_cast<int64_t>(id.wrap) * (int64_t{1} << id.canonical.z) + id.canonical.x;
        return Box{.x0 = x << shift,
                   .x1 = (x + 1) << shift,
                   .y0 = int64_t{id.canonical.y} << shift,
                   .y1 = (int64_t{id.canonical.y} + 1) << shift};
    };
    const auto overlap = [](int64_t a0, int64_t a1, int64_t b0, int64_t b1) {
        return std::max(a0, b0) < std::min(a1, b1);
    };

    uint8_t edges = 0;
    for (const auto& other : cover) {
        if (other == tile) {
            continue;
        }
        const int zoom = std::max(tile.canonical.z, other.canonical.z);
        const Box a = boxAt(tile, zoom);
        const Box b = boxAt(other, zoom);
        if (a.y0 == b.y1 && overlap(a.x0, a.x1, b.x0, b.x1)) edges |= 1;
        if (a.x1 == b.x0 && overlap(a.y0, a.y1, b.y0, b.y1)) edges |= 2;
        if (a.y1 == b.y0 && overlap(a.x0, a.x1, b.x0, b.x1)) edges |= 4;
        if (a.x0 == b.x1 && overlap(a.y0, a.y1, b.y0, b.y1)) edges |= 8;
    }
    return edges;
}

std::set<UnwrappedTileID> RenderTerrain::computeMeshCover(
    const TransformState& state, const std::shared_ptr<UpdateParameters>& updateParameters) const {
    std::set<UnwrappedTileID> out;
    if (!demSource) {
        return out;
    }

    // Elevation-aware visibility: terrain leaning towards the camera occupies
    // screen space its flat footprint does not, so the cover is tested against the
    // DEM height rather than the z=0 plane (as util::tileCover / gl-js do).
    DEMElevationProvider elevationProvider(demSource, getExaggeration());

    // Cover at the tile size the DEM source selects tiles with, so the mesh lands on the zoom its
    // DEM tiles are on. Meshing shallower than the DEM leaves its tiles descendants, which the
    // per-tile lookup cannot match, so the mesh renders flat off the placeholder; it also
    // undersamples the DEM, aliasing the relief into waves on the fixed 128x128 mesh. Still the
    // elevation-aware ideal cover from the view, not the DEM's loaded tile set.
    const uint16_t terrainCoverTileSize = demSource->getTileSize();
    // Deeper than the DEM goes, as maplibre-gl-js does: a tile past its maxzoom samples its DEM
    // ancestor through a sub-tile offset (the ancestor fallback in update()), and its drape
    // target covers a smaller area. Capped at the DEM's maxzoom, a close-up at z16 over a
    // z12 DEM stretched each target 8x (dotted roads, blocky imagery). How deep depends on the
    // load mode (meshMaxZoom): Quality and Balanced follow the view as gl-js does; Performance
    // stops sooner, since each level deeper adds tiles, and drape memory with them.
    const TerrainLoadMode loadMode = updateParameters ? updateParameters->terrainLoadMode : TerrainLoadMode::Quality;
    const Range<uint8_t> zoomRange{0, meshMaxZoom(loadMode, demSource->getMaxZoom())};

    // LOD parameters from the frame drive the same near-high/far-low zoom
    // selection every other source uses, so the near field drapes at a higher
    // zoom (smaller ground area per drape target = sharper draped content).
    util::TileCoverParameters coverParams{.transformState = state, .elevationProvider = &elevationProvider};
    // The finest tiles go under the camera (where the screen is densest), as the mesh-tile cap below
    // keeps the tiles nearest it; measured from the map centre, a steep pitch gives the ground at the
    // bottom of the screen the coarsest tiles of the cover.
    coverParams.tileLodOrigin = meshTileCapOrigin(state);
    // The walk stops at the tiles nearest the camera that the cap below could still keep, with every
    // far tile merged into its ancestor as far as coarsenFarMeshTiles goes and the cap at its widest
    // (meshTileCap). A view's cover holds far fewer, so this changes none. An exaggerated terrain
    // stands every tile up into the view, and the walk then covered a quarter of a million of them
    // a frame to keep a few dozen.
    coverParams.tileLimit = terrainLoadBudget(loadMode).maxMeshTiles * 2 * (size_t{1} << (2 * maxCoarseningLevels));
    coverParams.tileLimitOrigin = *coverParams.tileLodOrigin;
    double zoomShift = 0.0;
    if (updateParameters) {
        coverParams.tileLodMinRadius = updateParameters->tileLodMinRadius;
        coverParams.tileLodScale = updateParameters->tileLodScale;
        coverParams.tileLodPitchThreshold = updateParameters->tileLodPitchThreshold;
        coverParams.tileLodMode = updateParameters->tileLodMode;
        zoomShift = updateParameters->tileLodZoomShift;
    }

    const double zoom = util::clamp<double>(state.getZoom() + zoomShift, state.getMinZoom(), state.getMaxZoom());
    const int32_t overscaledZoom = util::coveringZoomLevel(zoom, style::SourceType::RasterDEM, terrainCoverTileSize);
    coverParams.requestedCenterZoom = zoom + util::log2(util::tileSize_D / terrainCoverTileSize);
    if (std::cmp_less(overscaledZoom, zoomRange.min)) {
        return out;
    }
    const int32_t idealZoom = std::min<int32_t>(zoomRange.max, overscaledZoom);
    for (const auto& id : util::tileCover(
             coverParams, static_cast<uint8_t>(idealZoom), zoomRange, static_cast<uint8_t>(overscaledZoom))) {
        out.insert(id.toUnwrapped());
    }

    // One-ring cover dilation. tileCover is a top-down DFS that only descends into tiles
    // whose (sea-level) ancestor intersects the frustum, so a frontier tile whose terrain
    // rises into view but whose flat ancestor was culled is never even visited - it stays
    // out of the cover, and the terrain draws a skirt with nothing behind it, until a
    // camera nudge shifts the frustum and pulls it in. Add every 8-neighbour of the cover,
    // then keep only those whose elevation-extended bounds still intersect the frustum
    // (frustumCull, using the DEM provider's conservative fallback range for the
    // not-yet-loaded neighbours). The elevation sign decides which neighbours survive, so
    // this is correct for terrain above OR below sea level (bathymetry) without hardcoding
    // a direction; the frustum trim stops it from tripling the cover like a blind ring
    // would. Drop the frustumCull line to fall back to a pure uniform 1-ring dilation.
    std::set<UnwrappedTileID> dilated = dilateCover(out);
    if (dilated.size() != out.size()) {
        out = util::frustumCull(coverParams, dilated);
    }

    // Cap the tile count: keep those nearest the camera, drop the farthest (the horizon tiles a
    // high tilt pulls in). Nearest the camera, not the map centre: at a steep tilt the centre is
    // far ahead, and the tiles right under the camera - the bottom corners of the screen, the
    // biggest on it - would rank as far and be dropped, showing the skirts of the tiles behind
    // them as streaks. Per-mode cap (TerrainLoadBudget::maxMeshTiles): Quality keeps
    // a generous cap so terrain render distance stays long; Balanced/Performance trade distance
    // for frame time. It caps the cover, not just the mesh: the drape-target pool allocates a
    // target per cover tile, so a cap on the mesh alone still allocated one for every tile it
    // dropped.
    // Before the cap drops any tile, the farthest tiles past the DEM's maxzoom go back to their
    // parents (coarsenFarMeshTiles): the deeper mesh (meshMaxZoom) then costs detail in the
    // distance, where a tile covers little of the screen, instead of terrain render distance.
    // Never shallower than the DEM, which the per-tile lookup needs (see above), so the cover is
    // never coarser than it would be without the deeper mesh.
    if (updateParameters) {
        const size_t maxTiles = terrainLoadBudget(updateParameters->terrainLoadMode).maxMeshTiles;
        const auto origin = meshTileCapOrigin(state);
        // The ground under the camera keeps a mesh vertex for every DEM pixel. Merged down to the
        // DEM's zoom, its triangles skip every other height and stand up to a meter off the height
        // getElevation reads, so a camera standing on that height can be inside the drawn ground.
        const uint8_t demMaxZoom = demSource->getMaxZoom();
        out = coarsenFarMeshTiles(std::move(out),
                                  maxTiles,
                                  demMaxZoom,
                                  origin,
                                  meshZoomForEveryDEMPixel(demMaxZoom, terrainCoverTileSize, zoomRange.max));
        // Up to the pitch threshold the cover has one zoom: at the threshold on a phone, 67 tiles
        // of the DEM's own zoom, which cannot merge. Dropping the farthest of them left the far
        // corners of the view to the sky.
        const bool oneZoom = coverParams.tileLodMode != TileLodMode::Adaptive &&
                             state.getPitch() <= coverParams.tileLodPitchThreshold;
        out = nearestMeshTiles(
            std::move(out), meshTileCap(maxTiles, state.getPitch(), state.getFieldOfView(), oneZoom), origin);
    }
    if (meshCoverFilter) {
        std::erase_if(out, [](const UnwrappedTileID& id) { return !meshCoverFilter(id); });
    }
    return out;
}

std::array<float, 3> RenderTerrain::demTileMapping(const CanonicalTileID& tile, const CanonicalTileID& demTile) {
    const auto off = demSubTileOffset(tile, demTile);
    return {{1.0f / (util::EXTENT * off.scale), off.dx / off.scale, off.dy / off.scale}};
}

std::set<UnwrappedTileID> RenderTerrain::dilateCover(const std::set<UnwrappedTileID>& cover) {
    std::set<UnwrappedTileID> dilated = cover;
    // Every tile kept and every ancestor of one: a neighbour in this set lies over a tile kept.
    std::set<UnwrappedTileID> overlapped;
    const auto keep = [&](const UnwrappedTileID& id) {
        for (int z = id.canonical.z; z >= 0; --z) {
            overlapped.emplace(id.wrap, id.canonical.scaledTo(static_cast<uint8_t>(z)));
        }
    };
    for (const auto& id : cover) keep(id);
    // Whether a tile kept lies over this tile (an ancestor of it), or under it.
    const auto coveredAlready = [&](const UnwrappedTileID& tile) {
        if (overlapped.contains(tile)) return true;
        for (int z = tile.canonical.z - 1; z >= 0; --z) {
            if (dilated.contains(UnwrappedTileID(tile.wrap, tile.canonical.scaledTo(static_cast<uint8_t>(z))))) {
                return true;
            }
        }
        return false;
    };

    for (const auto& id : cover) {
        const int32_t numTiles = 1 << id.canonical.z;
        for (int dy = -1; dy <= 1; ++dy) {
            for (int dx = -1; dx <= 1; ++dx) {
                if (dx == 0 && dy == 0) continue;
                const int ny = static_cast<int>(id.canonical.y) + dy;
                if (ny < 0 || ny >= numTiles) continue; // nothing past the poles
                int nx = static_cast<int>(id.canonical.x) + dx;
                int nwrap = id.wrap;
                if (nx < 0) {
                    nx += numTiles;
                    --nwrap;
                } else if (nx >= numTiles) {
                    nx -= numTiles;
                    ++nwrap;
                }
                const UnwrappedTileID neighbour(
                    static_cast<int16_t>(nwrap),
                    CanonicalTileID(id.canonical.z, static_cast<uint32_t>(nx), static_cast<uint32_t>(ny)));
                // The neighbour at this tile's zoom may sit over ground a tile of another zoom
                // already covers (the cover mixes zooms, a finer tile beside a coarser one): meshing
                // it would add a second surface over that ground, sampled from a coarser or finer
                // DEM, and a drape target and its texture to hold it. Only ground the cover
                // leaves out is worth a tile.
                if (coveredAlready(neighbour)) continue;
                dilated.insert(neighbour);
                keep(neighbour);
            }
        }
    }
    return dilated;
}

std::array<double, 2> RenderTerrain::meshTileCapOrigin(const TransformState& state) {
    // The ground under the camera in normalized web-mercator [0,1] (standard projection): the
    // map centre, moved back along the view by the camera's horizontal distance from it.
    const LatLng center = state.getLatLng();
    const double latRad = util::deg2rad(center.latitude());
    const double back = state.getCameraToCenterDistance() * std::sin(state.getPitch()) /
                        Projection::worldSize(state.getScale());
    const double compass = -state.getBearing(); // radians, clockwise from north
    return {center.longitude() / 360.0 + 0.5 - back * std::sin(compass),
            0.5 - std::log(std::tan(M_PI / 4.0 + latRad / 2.0)) / (2.0 * M_PI) + back * std::cos(compass)};
}

std::set<UnwrappedTileID> RenderTerrain::nearestMeshTiles(std::set<UnwrappedTileID> tiles,
                                                          size_t maxTiles,
                                                          const std::array<double, 2>& origin) {
    if (maxTiles == 0 || tiles.size() <= maxTiles) {
        return tiles;
    }

    std::vector<UnwrappedTileID> sorted(tiles.begin(), tiles.end());
    std::partial_sort(sorted.begin(),
                      sorted.begin() + static_cast<std::ptrdiff_t>(maxTiles),
                      sorted.end(),
                      [&](const UnwrappedTileID& a, const UnwrappedTileID& b) { return nearerTo(origin, a, b); });
    return {sorted.begin(), sorted.begin() + static_cast<std::ptrdiff_t>(maxTiles)};
}

uint8_t RenderTerrain::meshZoomForEveryDEMPixel(const uint8_t demMaxZoom,
                                                const uint16_t demTileSize,
                                                const uint8_t meshMaxZoom) {
    // Levels past the DEM until 128 cells * 2^levels reach its pixels: one for 256 px, two for 512
    const auto levels = std::bit_width(static_cast<size_t>(std::max<uint16_t>(demTileSize, 1) - 1) / MESH_SIZE);
    return static_cast<uint8_t>(std::min<int>(meshMaxZoom, demMaxZoom + levels));
}

std::set<UnwrappedTileID> RenderTerrain::coarsenFarMeshTiles(std::set<UnwrappedTileID> tiles,
                                                             size_t maxTiles,
                                                             uint8_t minZoom,
                                                             const std::array<double, 2>& origin,
                                                             uint8_t originMinZoom) {
    if (maxTiles == 0 || tiles.size() <= maxTiles) {
        return tiles;
    }

    // A parent can take its children's place when they are leaves: no tile inside it goes deeper
    // than its children, so the merge never swallows finer tiles nearer the camera and drops at
    // most three tiles. Parents of tiles at minZoom are not candidates. Each parent counts the
    // tiles directly inside it and those deeper, kept up to date as tiles merge, so a round
    // costs the depth of the tiles it touches, not the size of the cover.
    struct Count {
        int children = 0;
        int deeper = 0;
        bool queued = false;
    };
    std::unordered_map<UnwrappedTileID, Count> counts;

    // The zoom the cover asked for in each tile: its own, and for a tile merged from children the
    // deepest of theirs. While the cover holds tiles at or below minZoom, which cannot merge, a
    // parent may take its children's place only within maxCoarseningLevels of that zoom; past it
    // the cap drops the farthest tiles instead. Those are the ones that cannot merge, the far
    // ground a wide view pulls in, where a tile covers least of the screen.
    std::unordered_map<UnwrappedTileID, uint8_t> asked;
    for (const auto& id : tiles) {
        asked.emplace(id, id.canonical.z);
    }
    const bool limited = std::ranges::any_of(tiles,
                                             [&](const UnwrappedTileID& id) { return id.canonical.z <= minZoom; });
    const auto withinLimit = [&](const UnwrappedTileID& parent) {
        if (!limited) {
            return true;
        }
        uint8_t deepest = parent.canonical.z;
        for (const auto& child : parent.children()) {
            if (const auto found = asked.find(child); found != asked.end() && tiles.contains(child)) {
                deepest = std::max(deepest, found->second);
            }
        }
        return deepest <= parent.canonical.z + maxCoarseningLevels;
    };

    // The parents ready to merge, farthest first. Ties go by tile ID, as in nearestMeshTiles.
    struct Candidate {
        double dist2;
        UnwrappedTileID id;
        bool operator<(const Candidate& other) const {
            return dist2 > other.dist2 || (dist2 == other.dist2 && id < other.id);
        }
    };
    std::set<Candidate> ready;

    // A parent that holds the origin and is shallower than originMinZoom never takes its
    // children's place: the tile under the camera keeps its mesh fine enough for the DEM.
    const auto holdsOrigin = [&](const UnwrappedTileID& id) {
        const double across = std::exp2(static_cast<double>(id.canonical.z));
        const double x = (origin[0] - id.wrap) * across - id.canonical.x;
        const double y = origin[1] * across - id.canonical.y;
        return x >= 0.0 && x < 1.0 && y >= 0.0 && y < 1.0;
    };
    const auto refresh = [&](const UnwrappedTileID& id, Count& count) {
        const bool isReady = count.children > 0 && count.deeper == 0 &&
                             (id.canonical.z >= originMinZoom || !holdsOrigin(id)) && withinLimit(id);
        if (isReady == count.queued) {
            return;
        }
        const Candidate candidate{.dist2 = tileCentreDistance2(id, origin), .id = id};
        if (isReady) {
            ready.insert(candidate);
        } else {
            ready.erase(candidate);
        }
        count.queued = isReady;
    };

    // Adds (+1) or removes (-1) a tile in the counts of the parents it lies in; with `update`,
    // also refreshes them.
    const auto account = [&](const UnwrappedTileID& tile, int change, bool update) {
        if (tile.canonical.z <= minZoom) {
            return;
        }
        for (int z = tile.canonical.z - 1; std::cmp_greater_equal(z, minZoom); --z) {
            const UnwrappedTileID parent(tile.wrap, tile.canonical.scaledTo(static_cast<uint8_t>(z)));
            Count& count = counts[parent];
            (z == tile.canonical.z - 1 ? count.children : count.deeper) += change;
            if (update) {
                refresh(parent, count);
            }
        }
    };

    for (const auto& id : tiles) {
        account(id, 1, false);
    }
    for (auto& [id, count] : counts) {
        refresh(id, count);
    }

    // Each round takes tiles away or makes one shallower, so the loop ends by minZoom at the
    // latest.
    while (tiles.size() > maxTiles && !ready.empty()) {
        const UnwrappedTileID farthest = ready.begin()->id;
        uint8_t& farthestAsked = asked.try_emplace(farthest, farthest.canonical.z).first->second;
        for (const auto& child : farthest.children()) {
            if (const auto found = asked.find(child); found != asked.end() && tiles.contains(child)) {
                farthestAsked = std::max(farthestAsked, found->second);
            }
            if (tiles.erase(child) > 0) {
                account(child, -1, true);
            }
        }
        if (tiles.insert(farthest).second) {
            account(farthest, 1, true);
        }
    }
    return tiles;
}

void RenderTerrain::prepareSource(RenderOrchestrator& orchestrator) {
    // Find the DEM source if we haven't already (see header: must happen before
    // the frame's drape-target pool is built, or the first frame renders no terrain)
    if (!demSource && !impl->sourceID.empty()) {
        demSource = orchestrator.getRenderSource(impl->sourceID);
        if (!demSource) {
            Log::Warning(Event::Render, "Terrain could not find DEM source: " + impl->sourceID);
        }
    }
}

void RenderTerrain::beginDEMFrame() {
    ++demUpdateCounter;
    compositesMadeThisFrame = 0;
}

void RenderTerrain::startDEMFrameForTesting(gfx::Context& context, std::vector<DEMPiece> tiles) {
    beginDEMFrame();
    demTilesForTesting = std::move(tiles);
    for (const auto& [id, data] : demTilesForTesting) {
        if (!demTextures.contains(id)) {
            demTextures[id] = {.texture = createDEMTexture(context, *data), .dim = data->dim, .data = data};
        }
    }
}

void RenderTerrain::update(RenderOrchestrator& orchestrator,
                           gfx::ShaderRegistry& shaders,
                           gfx::Context& context,
                           const TexturePool& texturePool,
                           const TransformState& state,
                           const std::shared_ptr<UpdateParameters>& updateParameters,
                           const RenderTree& /*renderTree*/,
                           UniqueChangeRequestVec& changes) {
    prepareSource(orchestrator);

    // Create layer group if we don't have one (including after rebuild)
    if (!layerGroup) {
        if (auto layerGroup_ = context.createLayerGroup(TERRAIN_LAYER_INDEX, /*initialCapacity=*/1, "terrain", false)) {
            layerGroup = std::move(layerGroup_);
            activateLayerGroup(true, changes);
        } else {
            Log::Error(Event::Render, "Failed to create terrain layer group");
            return;
        }
    }

    // Depth-pass twin of the terrain layer group; not activated in the
    // orchestrator, rendered only by renderDepth into the depth target
    if (!depthLayerGroup) {
        depthLayerGroup = context.createLayerGroup(TERRAIN_LAYER_INDEX, /*initialCapacity=*/1, "terrain-depth", false);
    }

    // Create tweaker if we don't have one
    if (!tweaker) {
        tweaker = std::make_unique<TerrainLayerTweaker>(this);
    }

    // The skirts are baked into the shared mesh, so a change of setting has to drop the mesh
    // and every tile drawable holding a buffer built from it.
    if (updateParameters && updateParameters->terrainSkirtLength != meshSkirtLength) {
        meshSkirtLength = updateParameters->terrainSkirtLength;
        mesh.reset();
        if (layerGroup) {
            layerGroup->clearDrawables();
        }
        if (depthLayerGroup) {
            depthLayerGroup->clearDrawables();
            depthDirty = true;
        }
        tilesWithDrawables.clear();
    }

#if MLN_RENDER_BACKEND_OPENGL
    if (updateParameters) {
        const uint32_t wantedLayers = std::max<uint32_t>(
            minDEMArrayLayers,
            2 * static_cast<uint32_t>(terrainLoadBudget(updateParameters->terrainLoadMode).maxMeshTiles));
        // A switch to a mode with a larger cover after the array was made: its storage is immutable,
        // so make it again at the larger size, and rebuild every tile drawable so each mesh tile packs
        // its DEM into a layer and the depth drawables (which hold the array by pointer) are remade.
        if (wantedLayers > maxDEMArrayLayers) {
            maxDEMArrayLayers = wantedLayers;
            if (demTextureArray) {
                if (layerGroup) {
                    layerGroup->clearDrawables();
                }
                if (depthLayerGroup) {
                    depthLayerGroup->clearDrawables();
                    depthDirty = true;
                }
                tilesWithDrawables.clear();
                demTextureArray.reset();
                demArrayLayer.clear();
                demArrayFreeLayers.clear();
                demArrayNextLayer = 0;
                drawableDemLayer.clear();
                depthInstanceSignature = 0;
            }
        }
    }
#endif
    if (updateParameters) {
        hazeColor = updateParameters->terrainHazeColor;
        hazeRange = updateParameters->terrainHazeRange;
    }

    // If we don't have a DEM source, we can't create terrain drawables
    if (!demSource) {
        return;
    }

    // A DEM source with no tile loaded yet is no reason to draw nothing: the mesh tiles below
    // fall back to the flat placeholder until their elevation arrives.

    // Cast to LayerGroup for addDrawable
    auto* lg = static_cast<LayerGroup*>(layerGroup.get());
    if (!lg) {
        return;
    }

    // The mesh (and drape) tile set: an elevation-aware, LOD-based ideal cover
    // taken straight from the view, not from the DEM source's loaded tiles - so a
    // sparse DEM's low-zoom fallback tiles don't drag the drape resolution down
    // (blurry roads) or leave uncovered areas as skirt. DEM/drape textures fall
    // back to ancestors per tile below while exact tiles load. tileCover already
    // limits to the frustum (elevation included), so no extra cull is needed.
    // Use the cover Renderer::Impl already computed for this frame when available: it is
    // the set the drape-target pool was built from (see setFrameMeshCover), and computing
    // it again here would repeat the work.
    // The cover is already capped per load mode (computeMeshCover).
    std::set<UnwrappedTileID> meshTiles = frameMeshCover ? std::move(*frameMeshCover)
                                                         : computeMeshCover(state, updateParameters);
    frameMeshCover.reset();
    // The map's heights are the drawn ground's (updateElevationIndex)
    drawnMeshTiles.assign(meshTiles.begin(), meshTiles.end());

    skirtEdgeMasks.clear();
    if (meshSkirtLength == TerrainSkirtLength::Shared) {
        for (const auto& id : meshTiles) {
            skirtEdgeMasks.emplace(OverscaledTileID(id.canonical.z, id.wrap, id.canonical), skirtEdges(id, meshTiles));
        }
    }

    // A loaded DEM tile worth a texture: a mesh tile itself; an ancestor of one, which the mesh
    // falls back to while its own tile loads; or a descendant, which an elevated layer's tile
    // deeper than the mesh tile samples (getTerrainData).
    const auto relatedToMesh = [&](const UnwrappedTileID& id) {
        return std::any_of(meshTiles.begin(), meshTiles.end(), [&](const UnwrappedTileID& meshTile) {
            return meshTile == id || meshTile.isChildOf(id) || id.isChildOf(meshTile);
        });
    };

    // Make a texture for each loaded DEM tile related to the mesh tile set; a loaded tile
    // unrelated to it gets none. The DEM source's cover is not capped where the mesh is, so it
    // holds such tiles.
    beginDEMFrame();
#if MLN_RENDER_BACKEND_OPENGL
    // This frame's DEM data by tile, for packing a tile into the GL array once a mesh tile binds it
    std::unordered_map<UnwrappedTileID, const DEMData*> frameDEMData;
#endif
    // A texture whose tile the source no longer holds keeps no pointer to its data, so the pointer
    // reads as changed when the tile comes back (finerDEMTexture)
    for (auto& [id, texture] : demTextures) {
        texture.data = nullptr;
    }
    for (const auto& loaded : loadedDEMTiles(demSource)) {
        const DEMData* demData = loaded.data;
#if MLN_RENDER_BACKEND_OPENGL
        frameDEMData.emplace(loaded.id, demData);
#endif
        {
            // All tiles come from the same raster-dem source, so they share one
            // encoding and DEM dimension
            demUnpackVector = demData->getUnpackVector();
            demEncoding = demData->encoding;
            demDim = demData->dim;
            if (auto existing = demTextures.find(loaded.id); existing != demTextures.end()) {
                existing->second.lastUsed = demUpdateCounter;
                existing->second.data = demData;
                // A neighbour that loaded after the texture was made has backfilled the border
                // (RenderRasterDEMSource::onTileChanged), which the tile's edge samples. The
                // image is shared and already changed; the copy on the GPU is not. Send it
                // again, as gl-js does (needsDEMTextureUpload), or the edge keeps the stand-in
                // border and steps against its neighbour.
                if (existing->second.borderRevision != demData->getBorderRevision()) {
                    existing->second.borderRevision = demData->getBorderRevision();
                    existing->second.texture->setImage(demData->getImagePtr());
#if MLN_RENDER_BACKEND_OPENGL
                    // OpenGL uploads at once; Metal does it when the texture is next bound
                    existing->second.texture->upload();
                    // A tile already packed into the array is packed again; one not yet bound is
                    // packed from this frame's data when it is
                    if (demArrayLayer.contains(loaded.id)) {
                        packDEMArrayLayer(context, loaded.id, *demData);
                    }
#endif
                    context.renderingStats().numDEMTexturesRefreshed++;
                }
            } else if (relatedToMesh(loaded.id)) {
                if (auto texture = createDEMTexture(context, *demData)) {
                    context.renderingStats().numDEMTexturesCreated++;
                    // Keep the texture available for elevation sampling by non-draped layers
                    demTextures[loaded.id] = {.texture = texture,
                                              .dim = demData->dim,
                                              .lastUsed = demUpdateCounter,
                                              .borderRevision = demData->getBorderRevision(),
                                              .data = demData};
                }
            }
        }
    }

    // Drop drawables and cached DEM textures for tiles that left the mesh tile
    // set, keeping everything else intact between frames
    std::unordered_set<OverscaledTileID> currentTiles;
    for (const auto& id : meshTiles) {
        currentTiles.emplace(id.canonical.z, id.wrap, id.canonical);
    }
    lg->removeDrawablesIf(
        [&](gfx::Drawable& drawable) { return drawable.getTileID() && !currentTiles.contains(*drawable.getTileID()); });
    auto* depthLg = static_cast<LayerGroup*>(depthLayerGroup.get());
    if (depthLg) {
        if (depthLg->removeDrawablesIf([&](gfx::Drawable& drawable) {
                return drawable.getTileID() && !currentTiles.contains(*drawable.getTileID());
            }) > 0) {
            depthDirty = true;
        }
#if !MLN_RENDER_BACKEND_OPENGL
        // A drawable dropped from one group alone, for any reason, leaves the two groups listing different
        // tiles, and the shared drawable buffer needs the same tiles in the same order (see
        // TerrainLayerTweaker), so start both over. OpenGL is left out: its depth group is one instanced
        // drawable, so its count never matches the terrain group's.
        if (lg->getDrawableCount() != depthLg->getDrawableCount()) {
            lg->clearDrawables();
            depthLg->clearDrawables();
            depthDirty = true;
            tilesWithDrawables.clear();
        }
#endif
    }
    for (auto it = tilesWithDrawables.begin(); it != tilesWithDrawables.end();) {
        if (!currentTiles.contains(it->first)) {
            drawableDemCoords.erase(it->first);
            it = tilesWithDrawables.erase(it);
        } else {
            ++it;
        }
    }
    // Retain cached DEM textures that are related to the current tile set so they
    // can serve as ancestor fallbacks while exact tiles load (as maplibre-gl-js
    // retains terrain tiles in its source cache); drop unrelated ones
    for (auto it = demTextures.begin(); it != demTextures.end();) {
        if (relatedToMesh(it->first)) {
            it = std::next(it);
        } else {
#if MLN_RENDER_BACKEND_OPENGL
            freeDEMArrayLayer(it->first);
#endif
            it = demTextures.erase(it);
        }
    }
    // Put-together DEM textures (finerDEMTexture) that no layer has bound for a while, and the ones
    // bound longest ago beyond the cap
    for (auto it = demComposites.begin(); it != demComposites.end();) {
        constexpr uint64_t idleFrames = 120;
        it = it->second.sampledAt + idleFrames < demUpdateCounter ? demComposites.erase(it) : std::next(it);
    }
    while (demComposites.size() > maxDEMComposites) {
        const auto oldest = std::min_element(
            demComposites.begin(), demComposites.end(), [](const auto& a, const auto& b) {
                return a.second.sampledAt < b.second.sampledAt;
            });
        if (oldest->second.sampledAt + 1 >= demUpdateCounter) {
            break; // bound in the last frame: leaving it would only make it again
        }
        demComposites.erase(oldest);
    }
    // Cap the cache: ancestor/descendant relations accumulate while browsing
    // (zooming makes whole chains "related"), which previously grew past 2GB
    // of DEM textures and overflowed/OOMed. Evict least-recently-used entries
    // that were not used this frame until the cache is back under budget. A texture an
    // elevated layer bound in the previous frame's draw (getTerrainData) is in use as well: an
    // ancestor DEM that only symbols still sample has no loaded DEM tile to remake it from.
    const size_t capOverride = demTextureCapOverride.load();
    const size_t maxDEMTextures = capOverride ? capOverride : defaultMaxDEMTextures;
    if (demTextures.size() > maxDEMTextures) {
        std::vector<std::pair<uint64_t, UnwrappedTileID>> evictable;
        for (const auto& [id, entry] : demTextures) {
            if (entry.lastUsed != demUpdateCounter && entry.sampledAt + 1 < demUpdateCounter) {
                evictable.emplace_back(entry.lastUsed, id);
            }
        }
        std::sort(evictable.begin(), evictable.end());
        for (const auto& [lastUsed, id] : evictable) {
            if (demTextures.size() <= maxDEMTextures) {
                break;
            }
#if MLN_RENDER_BACKEND_OPENGL
            freeDEMArrayLayer(id);
#endif
            demTextures.erase(id);
        }
    }

    // Create terrain drawables for each mesh tile
    for (const auto& unwrapped : meshTiles) {
        const OverscaledTileID tileID(unwrapped.canonical.z, unwrapped.wrap, unwrapped.canonical);

        // The drape pool replaces a tile's target when the tile needs the other size, and a drawable
        // samples the texture it was built with: left alone it would keep drawing the old target,
        // which nothing bakes any more.
        const bool drapeReplaced = [&] {
            const auto built = tilesWithDrawables.find(tileID);
            const auto target = texturePool.getRenderTarget(unwrapped);
            return built != tilesWithDrawables.end() && target &&
                   terrain::drapeTextureReplaced(built->second, target->getTexture().get());
        }();

        // Skip if the tile already has a drawable bound to its own DEM, but mark that DEM used:
        // this early-out is a tier-2 tile's only path, so the LRU could otherwise evict the
        // texture from under the drawable still sampling it.
        if (const auto existing = tilesWithDrawables.find(tileID);
            existing != tilesWithDrawables.end() && existing->second.tier == 2 && !drapeReplaced) {
            if (auto cached = demTextures.find(unwrapped); cached != demTextures.end()) {
                cached->second.lastUsed = demUpdateCounter;
            }
            continue;
        }

        // Resolve the DEM texture: the tile's own decoded DEM if available,
        // otherwise the closest cached ancestor as a fallback so the terrain
        // mesh stays up while the tile loads (as maplibre-gl-js does),
        // otherwise the flat placeholder
        std::shared_ptr<gfx::Texture2D> demTexture;
        // {scale, x offset, y offset, DEM dim}: maps tile-local coords (0..EXTENT)
        // into the bound DEM tile's normalized space, matching getTerrainData so
        // the terrain mesh and the elevated layers sample identically. The DEM
        // dimension rides in .w for the shader's get_elevation() call.
        std::array<float, 4> demCoords{{1.0f / util::EXTENT, 0.0f, 0.0f, static_cast<float>(demDim)}};
        uint8_t demTier = 0;
        // DEM tile whose texture / array-layer this tile uses: its zoom decides whether an
        // existing drawable is rebound, and the GL instanced-depth block reads its array layer.
        const UnwrappedTileID* demTileUsed = nullptr;

        if (auto cached = demTextures.find(unwrapped); cached != demTextures.end()) {
            cached->second.lastUsed = demUpdateCounter;
            demTexture = cached->second.texture;
            demTier = 2;
            demTileUsed = &unwrapped;
        } else {
            // Fall back to the closest cached ancestor DEM
            const UnwrappedTileID* ancestorID = nullptr;
            DEMTextureEntry* ancestorEntry = nullptr;
            int bestZoom = -1;
            for (auto& [candidate, entry] : demTextures) {
                if (candidate != unwrapped && unwrapped.isChildOf(candidate) &&
                    std::cmp_greater(candidate.canonical.z, bestZoom)) {
                    bestZoom = candidate.canonical.z;
                    ancestorID = &candidate;
                    ancestorEntry = &entry;
                    demTexture = entry.texture;
                }
            }
            if (!demTexture) {
                // No DEM at all yet: render the mesh on a coarse surface spanning the ground around
                // it (updateGroundPlaceholders, after this loop), so the draped map still shows (a
                // briefly smooth area is less jarring than a hole in the terrain, or than sky where
                // the ground stands)
                demTexture = groundPlaceholderTexture(context, unwrapped);
                if (!demTexture) {
                    continue;
                }
                demCoords[3] = static_cast<float>(placeholderGrid);
            } else {
                ancestorEntry->lastUsed = demUpdateCounter;
                demTier = 1;
                demTileUsed = ancestorID;
                const auto mapping = demTileMapping(unwrapped.canonical, ancestorID->canonical);
                demCoords = {{mapping[0], mapping[1], mapping[2], static_cast<float>(demDim)}};
            }
        }

        // If a drawable already exists for this tile, keep it until a better DEM can be
        // bound - a higher tier, or a deeper ancestor while the tile's own DEM is missing (a
        // z13 tile first built on a z6 ancestor renders flat until z12 replaces it) - or until the
        // drape pool has replaced the tile's drape target (drapeReplaced) - then replace it
        terrain::DEMBinding binding{
            .tier = demTier,
            .demZoom = static_cast<int8_t>(demTileUsed ? static_cast<int>(demTileUsed->canonical.z) : -1)};
        if (const auto existing = tilesWithDrawables.find(tileID); existing != tilesWithDrawables.end()) {
            if (!drapeReplaced && !terrain::shouldRebind(existing->second, binding)) {
                continue;
            }
            lg->removeDrawablesIf(
                [&](gfx::Drawable& drawable) { return drawable.getTileID() && *drawable.getTileID() == tileID; });
            // The depth drawable ignores the drape but is remade with the terrain drawable, to keep the
            // two groups in the same order (see TerrainLayerTweaker::drawableUniformBuffer).
            if (depthLg) {
                depthLg->removeDrawablesIf(
                    [&](gfx::Drawable& drawable) { return drawable.getTileID() && *drawable.getTileID() == tileID; });
                depthDirty = true;
            }
            tilesWithDrawables.erase(existing);
        }
        drawableDemCoords[tileID] = demCoords;
#if MLN_RENDER_BACKEND_OPENGL
        {
            float layer = -1.0f;
            if (demTileUsed) {
                // Pack the DEM into the array for the instanced depth pass only once a mesh tile
                // binds it: packing every loaded DEM tile let the retained ancestors fill the 64
                // layers, and mesh tiles left without one drop out of the depth pass (no occlusion
                // over them). A texture is bound the frame it is made, while its DEM is loaded.
                if (!demArrayLayer.contains(*demTileUsed)) {
                    if (const auto data = frameDEMData.find(*demTileUsed); data != frameDEMData.end()) {
                        packDEMArrayLayer(context, *demTileUsed, *data->second);
                    }
                }
                if (const auto la = demArrayLayer.find(*demTileUsed); la != demArrayLayer.end()) {
                    layer = static_cast<float>(la->second);
                }
            }
            drawableDemLayer[tileID] = layer;
        }
#endif

        // Create terrain drawable for this tile
        const auto renderTarget = texturePool.getRenderTarget(unwrapped);
        if (!renderTarget) {
            continue;
        }
        auto drawable = createDrawableForTile(context, shaders, tileID, demTexture, renderTarget->getTexture());
        if (drawable) {
            lg->addDrawable(std::move(drawable));
            binding.drapeTexture = renderTarget->getTexture();
            tilesWithDrawables[tileID] = binding;
#if !MLN_RENDER_BACKEND_OPENGL
            // Non-GL backends: one depth drawable per tile (no instancing path there).
            if (depthLg) {
                if (auto depthDrawable = createDrawableForTile(
                        context, shaders, tileID, demTexture, nullptr, /*depthPass=*/true)) {
                    depthLg->addDrawable(std::move(depthDrawable));
                    depthDirty = true;
                }
            }
#endif
        }
    }
    updateGroundPlaceholders();

    // Debug-only, off by default: gate the whole above-ground check (per-frame free-camera +
    // elevation sampling) on the flag so it costs nothing unless explicitly enabled.
    if (updateParameters && updateParameters->debugAboveGroundLog) {
        logAboveGroundMargin(state);
    }

#if MLN_RENDER_BACKEND_OPENGL
    // GL: collect the per-instance (tile, dem_coords, dem_layer) list for the whole mesh tile
    // set and rebuild the single instanced depth drawable only when that set changes (its
    // transforms refresh every frame in updateInstancedDepthUBO). Tiles without a packed DEM
    // array layer (-1) are skipped - they briefly miss depth occlusion, the same tolerance the
    // old ancestor/placeholder fallback had. Every other tile is an instance; the list is drawn
    // in chunks of maxDepthInstances.
    {
        std::vector<DepthInstance> instances;
        instances.reserve(meshTiles.size());
        std::size_t sig = 0;
        for (const auto& unwrapped : meshTiles) {
            const OverscaledTileID tileID(unwrapped.canonical.z, unwrapped.wrap, unwrapped.canonical);
            const auto lc = drawableDemLayer.find(tileID);
            if (lc == drawableDemLayer.end() || lc->second < 0.0f) {
                continue;
            }
            const auto cc = drawableDemCoords.find(tileID);
            const std::array<float, 4> coords =
                cc != drawableDemCoords.end()
                    ? cc->second
                    : std::array<float, 4>{{1.0f / util::EXTENT, 0.0f, 0.0f, static_cast<float>(demDim)}};
            instances.push_back({tileID, coords, lc->second, getDrawableSkirtEdges(tileID)});
            util::hash_combine(sig, std::hash<OverscaledTileID>{}(tileID));
            util::hash_combine(sig, static_cast<int>(lc->second));
        }
        depthInstances = std::move(instances);
        if (sig != depthInstanceSignature) {
            depthInstanceSignature = sig;
            rebuildInstancedDepthDrawable(context, shaders);
            depthDirty = true;
        }
    }
#endif
}

void RenderTerrain::logAboveGroundMargin(const TransformState& state) {
    // Log the camera eye's clearance over the *rendered* terrain surface each frame (throttled),
    // so the flight/interaction tests can report when the sea-level-anchored camera dips below
    // terrain - the FPV underground/white artifact (TERRAIN.md Phase 4). Groundwork for a future
    // terrain-anchored camera: a concrete, measurable "how far under, and where" signal.
    if (!demSource) {
        return;
    }
    const auto fco = state.getFreeCameraOptions();
    const auto loc = fco.getLocation(); // eye Lat/Lng + altitude in metres (engine's own conversion)
    if (!fco.position || !loc) {
        return;
    }
    const double now = util::MonotonicTimer::now().count();
    if (now - lastAboveGroundLog < kAboveGroundLogInterval) {
        return;
    }
    lastAboveGroundLog = now;

    // Sample the rendered (exaggerated) terrain height directly under the eye. The eye's
    // horizontal position is the free-camera mercator x/y (0..1); getElevation walks to the best
    // loaded DEM ancestor, so a deep sample zoom just picks the finest tile available there.
    const auto& p = *fco.position;
    constexpr int sampleZoom = 14;
    const double n = std::pow(2.0, sampleZoom);
    const double fx = p[0] * n;
    const double fy = p[1] * n;
    const auto tx = static_cast<int64_t>(std::floor(fx));
    const auto ty = static_cast<int64_t>(std::floor(fy));
    const UnwrappedTileID sampleTile(static_cast<uint8_t>(sampleZoom), tx, ty);
    const auto localX = static_cast<float>((fx - static_cast<double>(tx)) * util::EXTENT);
    const auto localY = static_cast<float>((fy - static_cast<double>(ty)) * util::EXTENT);

    const double groundM = getElevationWithExaggeration(sampleTile, localX, localY);
    const double marginM = loc->altitude - groundM;
    // Only log when the camera is near or below the terrain - the interesting case, and low
    // noise (normal viewing sits km above). A DEM miss reads as groundM==0 -> large positive
    // margin, so it also stays below this gate and is not mistaken for real clearance.
    if (marginM >= kAboveGroundAlertM) {
        return;
    }
    std::ostringstream os;
    os << std::fixed << std::setprecision(1) << "ABOVE-GROUND marginM=" << marginM << " camAltM=" << loc->altitude
       << " groundM=" << groundM << " under=" << (marginM < 0.0 ? 1 : 0) << std::setprecision(4)
       << " zoom=" << state.getZoom() << " pitch=" << state.getPitch() << " lng=" << loc->location.longitude()
       << " lat=" << loc->location.latitude();
    Log::Info(Event::Render, os.str());
}

bool RenderTerrain::normalizeTileCoordinates(UnwrappedTileID& tileID, float& x, float& y) {
    constexpr float extent = static_cast<float>(util::EXTENT);
    if (x >= 0.0f && x < extent && y >= 0.0f && y < extent) {
        return true;
    }

    const auto offsetX = static_cast<int64_t>(std::floor(x / extent));
    const auto offsetY = static_cast<int64_t>(std::floor(y / extent));

    const int64_t dim = int64_t{1} << tileID.canonical.z;
    const int64_t tileY = static_cast<int64_t>(tileID.canonical.y) + offsetY;
    if (tileY < 0 || tileY >= dim) {
        // Past a pole. The tile grid does not continue, so there is nothing to sample.
        return false;
    }

    // Rounding can leave the shifted coordinate exactly on the far edge, which belongs to
    // the next tile over; keep it inside the tile we just resolved.
    x = util::clamp(x - static_cast<float>(offsetX) * extent, 0.0f, std::nextafter(extent, 0.0f));
    y = util::clamp(y - static_cast<float>(offsetY) * extent, 0.0f, std::nextafter(extent, 0.0f));

    // x wraps around the world rather than ending: hand the constructor a global tile x and
    // let it derive the wrap.
    const int64_t globalX = static_cast<int64_t>(tileID.wrap) * dim + static_cast<int64_t>(tileID.canonical.x) +
                            offsetX;
    tileID = UnwrappedTileID(tileID.canonical.z, globalX, tileY);
    return true;
}

float RenderTerrain::getElevation(const UnwrappedTileID& tileID_, float x, float y) const {
    if (!demSource) {
        return 0.0f;
    }

    UnwrappedTileID tileID = tileID_;
    if (!normalizeTileCoordinates(tileID, x, y)) {
        return 0.0f;
    }

    // Deepest loaded DEM tile (with data) matching the requested tile or an ancestor of it
    const LoadedDEMTile* best = nullptr;
    const auto loaded = loadedDEMTiles(demSource);
    for (const auto& candidate : loaded) {
        if ((candidate.id == tileID || tileID.isChildOf(candidate.id)) &&
            (!best || candidate.id.canonical.z > best->id.canonical.z)) {
            best = &candidate;
        }
    }
    if (!best) {
        return 0.0f;
    }
    // Map the tile-local coordinate into the (possibly ancestor) DEM tile
    return sampleDEM(*best->data, demSubTileOffset(tileID.canonical, best->id.canonical), x, y);
}

float RenderTerrain::getElevationWithExaggeration(const UnwrappedTileID& tileID, float x, float y) const {
    return getElevation(tileID, x, y) * getExaggeration();
}

std::optional<std::function<float(const Point<float>&)>> RenderTerrain::elevationSampler(
    const UnwrappedTileID& tileID) const {
    if (!demSource || !isEnabled()) {
        return std::nullopt;
    }
    const LoadedDEMTile* best = nullptr;
    const auto loaded = loadedDEMTiles(demSource);
    for (const auto& candidate : loaded) {
        if ((candidate.id == tileID || tileID.isChildOf(candidate.id)) &&
            (!best || candidate.id.canonical.z > best->id.canonical.z)) {
            best = &candidate;
        }
    }
    if (!best) {
        // No DEM tile covers the whole tile, as for a tile shallower than the DEM cover when no
        // ancestor has loaded: read the deepest loaded tile under each point from the height copy
        // (one frame old here, and it owns its data)
        const auto index = elevationIndex;
        if (!index) {
            return std::nullopt;
        }
        return [index, tileID](const Point<float>& p) -> float {
            const double tiles = static_cast<double>(1u << tileID.canonical.z);
            const double worldX = static_cast<double>(tileID.canonical.x) + tileID.wrap * tiles + p.x / util::EXTENT;
            const double worldY = static_cast<double>(tileID.canonical.y) + p.y / util::EXTENT;
            const LatLng latLng = Projection::unproject(
                {worldX / tiles * util::tileSize_D, worldY / tiles * util::tileSize_D}, 1.0, LatLng::Unwrapped);
            return static_cast<float>(index->getElevation(latLng).value_or(0.0));
        };
    }
    const DEMData* demData = best->data;
    const auto off = demSubTileOffset(tileID.canonical, best->id.canonical);
    const float exaggeration = getExaggeration();
    return [this, tileID, demData, off, exaggeration](const Point<float>& p) -> float {
        // Line-label anchors and collision circles reach past the tile edge (the symbol buffer).
        // Inside the DEM tile, sample it; past it, find the neighbouring tile's height
        // (getElevation normalises the point into it) rather than clamp to this tile's edge.
        const float xInDem = (off.dx * util::EXTENT + p.x) / off.scale;
        const float yInDem = (off.dy * util::EXTENT + p.y) / off.scale;
        if (xInDem < 0.0f || xInDem >= util::EXTENT || yInDem < 0.0f || yInDem >= util::EXTENT) {
            return getElevationWithExaggeration(tileID, p.x, p.y);
        }
        return sampleDEM(*demData, off, p.x, p.y) * exaggeration;
    };
}

std::optional<LatLng> RenderTerrain::pickLatLng(const TransformState& state, const ScreenCoordinate& pixel) const {
    if (!isEnabled()) {
        return std::nullopt;
    }
    // Sample the map side's height copy, kept current every frame (updateElevationIndex): one hash
    // lookup per zoom level for each of the march's samples, and the same answer the map's pick
    // (Map::latLngForPixelOnTerrain) gives for the same pixel
    const auto& index = elevationIndex;
    if (!index) {
        return std::nullopt;
    }
    return pickTerrainSurface(
        state,
        pixel,
        [&index](const LatLng& latLng) { return index->getElevation(latLng); },
        index->getMaxElevation(),
        index->getMinElevation());
}

bool RenderTerrain::ElevationGridCopy::isCopyOf(const DEMData* dem) const {
    return source == dem && borderRevision == dem->getBorderRevision();
}

bool RenderTerrain::updateElevationIndex() {
    if (!demSource || !isEnabled()) {
        elevationGrids.clear();
        const bool changed = elevationIndex != nullptr;
        elevationIndex.reset();
        return changed;
    }
    const auto loaded = loadedDEMTiles(demSource);
    const float exaggeration = getExaggeration();
    bool changed = !elevationIndex || elevationIndex->getExaggeration() != exaggeration ||
                   loaded.size() != elevationGrids.size() || elevationIndex->getMeshTiles() != drawnMeshTiles;
    if (!changed) {
        for (const auto& tile : loaded) {
            const auto found = elevationGrids.find(tile.id);
            if (found == elevationGrids.end() || !found->second.isCopyOf(tile.data)) {
                changed = true;
                break;
            }
        }
    }
    if (!changed) {
        return false;
    }
    std::unordered_map<UnwrappedTileID, ElevationGridCopy> grids;
    std::vector<TerrainElevationIndex::Tile> tiles;
    tiles.reserve(loaded.size());
    for (const auto& tile : loaded) {
        ElevationGridCopy copy;
        if (const auto found = elevationGrids.find(tile.id);
            found != elevationGrids.end() && found->second.isCopyOf(tile.data)) {
            copy = found->second;
        } else {
            copy = {.source = tile.data,
                    .borderRevision = tile.data->getBorderRevision(),
                    .grid = std::make_shared<const TerrainElevationIndex::Grid>(*tile.data)};
        }
        tiles.push_back({.id = tile.id, .grid = copy.grid});
        grids.emplace(tile.id, std::move(copy));
    }
    elevationGrids = std::move(grids);
    if (tiles.empty()) {
        // Terrain on with no DEM loaded yet: nothing to hand over, and nothing changed if the
        // map already has none
        const bool hadIndex = elevationIndex != nullptr;
        elevationIndex.reset();
        return hadIndex;
    }
    elevationIndex = std::make_shared<const TerrainElevationIndex>(std::move(tiles), exaggeration, drawnMeshTiles);
    return true;
}

std::optional<double> RenderTerrain::getElevationForLatLng(const LatLng& latLng, UnwrappedTileID* from) const {
    if (!demSource || !isEnabled()) {
        return std::nullopt;
    }
    // Deepest loaded DEM tile with data that contains the point
    const LoadedDEMTile* best = nullptr;
    double bestX = 0;
    double bestY = 0;
    const auto loaded = loadedDEMTiles(demSource);
    for (const auto& candidate : loaded) {
        const UnwrappedTileID& id = candidate.id;
        const auto z = static_cast<int32_t>(id.canonical.z);
        if (best && std::cmp_less_equal(z, best->id.canonical.z)) {
            continue;
        }
        // The integer-zoom overload projects into tile units (world size 2^z), not pixels.
        const Point<double> world = Projection::project(latLng, z);
        const double tilesAcross = std::pow(2.0, z);
        const double tx = world.x - (static_cast<double>(id.canonical.x) + static_cast<double>(id.wrap) * tilesAcross);
        const double ty = world.y - static_cast<double>(id.canonical.y);
        if (tx < 0.0 || tx >= 1.0 || ty < 0.0 || ty >= 1.0) {
            continue;
        }
        best = &candidate;
        bestX = tx * util::EXTENT;
        bestY = ty * util::EXTENT;
    }
    if (!best) {
        return std::nullopt;
    }
    if (from) {
        *from = best->id;
    }
    // Sample the tile just found; getElevation would search the DEM tiles for it again
    return static_cast<double>(sampleDEM(*best->data,
                                         {.scale = 1.0f, .dx = 0.0f, .dy = 0.0f},
                                         static_cast<float>(bestX),
                                         static_cast<float>(bestY)) *
                               getExaggeration());
}

std::optional<RenderTerrain::TerrainData> RenderTerrain::getTerrainData(const UnwrappedTileID& tileID,
                                                                        gfx::Context& context) {
    // Find the DEM texture matching the requested tile, or its closest available ancestor
    const UnwrappedTileID* demTileID = nullptr;
    const DEMTextureEntry* entry = nullptr;
    int bestZoom = -1;
    for (const auto& [candidate, candidateEntry] : demTextures) {
        if ((candidate == tileID || tileID.isChildOf(candidate)) && std::cmp_greater(candidate.canonical.z, bestZoom)) {
            bestZoom = candidate.canonical.z;
            demTileID = &candidate;
            entry = &candidateEntry;
        }
    }

    // A DEM tile of the tile's own zoom or deeper under it is the best there is. Short of that, the
    // DEM tiles loaded under the tile give it a finer texture than any ancestor, and the only one
    // where there is no ancestor (a DEM that goes deeper than the tile's source, which is not
    // asked for the tile's own zoom).
    if (!entry || std::cmp_less(bestZoom, tileID.canonical.z)) {
        if (auto* finer = finerDEMTexture(tileID, context, demTileID)) {
            finer->sampledAt = demUpdateCounter;
            const auto mapping = demTileMapping(tileID.canonical, tileID.canonical);
            return TerrainData{
                .demTexture = finer->texture,
                .demCoords = {{mapping[0], mapping[1], mapping[2], 0.0f}},
                .demDim = static_cast<float>(finer->dim),
            };
        }
    }

    if (!entry || !entry->texture) {
        // A tile on or under a mesh tile drawn on its ground placeholder stands on that placeholder,
        // as the mesh does
        for (const auto& [meshTile, placeholder] : groundPlaceholders) {
            if (placeholder.texture && (meshTile == tileID || tileID.isChildOf(meshTile))) {
                const auto mapping = demTileMapping(tileID.canonical, meshTile.canonical);
                return TerrainData{.demTexture = placeholder.texture,
                                   .demCoords = {{mapping[0], mapping[1], mapping[2], 0.0f}},
                                   .demDim = static_cast<float>(placeholderGrid)};
            }
        }
        return std::nullopt;
    }
    // The layer is about to draw with this texture: keep it out of the next update()'s eviction
    entry->sampledAt = demUpdateCounter;

    // Map tile-local coordinates (0..EXTENT) of the requested tile into
    // normalized coordinates (0..1) of the (possibly ancestor) DEM tile
    const auto mapping = demTileMapping(tileID.canonical, demTileID->canonical);

    return TerrainData{
        .demTexture = entry->texture,
        .demCoords = {{mapping[0], mapping[1], mapping[2], 0.0f}},
        .demDim = static_cast<float>(entry->dim),
    };
}

namespace {

// The packed bytes of `metres` under the unpack vector of `encoding`: Terrain-RGB and Terrarium both
// hold a 24-bit integer in R, G and B, which decodes to integer * scale - offset.
std::array<uint8_t, 3> packHeight(double metres, Tileset::RasterEncoding encoding) {
    const bool terrarium = encoding == Tileset::RasterEncoding::Terrarium;
    const double scale = terrarium ? 1.0 / 256.0 : 0.1;
    const double offset = terrarium ? 32768.0 : 10000.0;
    const auto value = static_cast<uint32_t>(std::clamp(std::lround((metres + offset) / scale), 0L, 0xffffffL));
    return {static_cast<uint8_t>(value >> 16),
            static_cast<uint8_t>((value >> 8) & 0xff),
            static_cast<uint8_t>(value & 0xff)};
}

// The 1x1 DEM image of 0 m. dem_texel decodes a texel as R * u0 + G * u1 + B * u2 - u3 with the
// unpack vector of the source's encoding, so a zero texel is -u3 (-10,000 m for Mapbox, -32,768 m
// for Terrarium), not sea level: 0 m packs to 1, 134, 160 for Mapbox and to 128, 0, 0 for Terrarium.
PremultipliedImage flatDEMImage(Tileset::RasterEncoding encoding) {
    PremultipliedImage image(Size{1, 1});
    const auto texel = packHeight(0.0, encoding);
    std::copy(texel.begin(), texel.end(), image.data.get());
    image.data[3] = 255;
    return image;
}

} // namespace

PremultipliedImage RenderTerrain::composeDEM(const UnwrappedTileID& tileID,
                                             int32_t dim,
                                             Tileset::RasterEncoding encoding,
                                             const std::vector<DEMPiece>& pieces,
                                             const DEMPiece* ancestor) {
    const auto side = static_cast<uint32_t>(dim);
    PremultipliedImage image({side, side});
    uint8_t* const texels = image.data.get();
    const auto set = [&](uint32_t x, uint32_t y, const std::array<uint8_t, 3>& rgb) {
        uint8_t* px = texels + (static_cast<size_t>(y) * side + x) * 4;
        px[0] = rgb[0];
        px[1] = rgb[1];
        px[2] = rgb[2];
        px[3] = 255;
    };

    // Texels a finer tile has filled; the rest come from the ancestor or are 0 m
    std::vector<bool> filled(static_cast<size_t>(side) * side, false);

    // Shallowest first, so a deeper tile wins where they overlap
    std::vector<const DEMPiece*> ordered;
    ordered.reserve(pieces.size());
    for (const auto& piece : pieces) {
        ordered.push_back(&piece);
    }
    std::sort(ordered.begin(), ordered.end(), [](const DEMPiece* a, const DEMPiece* b) {
        return a->id.canonical.z < b->id.canonical.z;
    });
    for (const auto* piece : ordered) {
        const int depth = piece->id.canonical.z - tileID.canonical.z;
        if (depth < 1 || depth > 30 || !piece->id.isChildOf(tileID)) {
            continue;
        }
        const int64_t blocks = int64_t{1} << depth;
        if (dim % blocks != 0 || piece->data->dim != dim) {
            continue;
        }
        const auto span = static_cast<int32_t>(dim / blocks);
        const auto x0 = static_cast<int32_t>(
            (static_cast<int64_t>(piece->id.canonical.x) - (static_cast<int64_t>(tileID.canonical.x) << depth)) * span);
        const auto y0 = static_cast<int32_t>(
            (static_cast<int64_t>(piece->id.canonical.y) - (static_cast<int64_t>(tileID.canonical.y) << depth)) * span);
        const auto* in = piece->data->getImage()->data.get();
        const auto stride = static_cast<size_t>(piece->data->stride);
        const auto& unpack = piece->data->getUnpackVector();
        // The height of finer texel (sx, sy), past the 2 texel border, decoded as the shader does
        const auto metres = [&](size_t sx, size_t sy) {
            const uint8_t* px = in + ((sy + 2) * stride + sx + 2) * 4;
            return px[0] * unpack[0] + px[1] * unpack[1] + px[2] * unpack[2] - unpack[3];
        };
        for (int32_t y = 0; y < span; ++y) {
            for (int32_t x = 0; x < span; ++x) {
                // The middle of the block of finer texels the tile's texel covers is the corner its four
                // middle texels share, where the mesh reads their mean: no single finer texel sits there
                const auto sx = static_cast<size_t>(x * blocks + blocks / 2 - 1);
                const auto sy = static_cast<size_t>(y * blocks + blocks / 2 - 1);
                const float mean = (metres(sx, sy) + metres(sx + 1, sy) + metres(sx, sy + 1) + metres(sx + 1, sy + 1)) /
                                   4.0f;
                const auto tx = static_cast<uint32_t>(x0 + x);
                const auto ty = static_cast<uint32_t>(y0 + y);
                set(tx, ty, packHeight(mean, encoding));
                filled[static_cast<size_t>(ty) * side + tx] = true;
            }
        }
    }

    // What no finer tile covers: the ancestor, read smoothly as the mesh draws it, or 0 m
    const bool fromAncestor = ancestor && ancestor->data->dim == dim;
    const auto off = fromAncestor ? demSubTileOffset(tileID.canonical, ancestor->id.canonical) : DEMSubTileOffset{};
    const auto flat = packHeight(0.0, encoding);
    for (uint32_t y = 0; y < side; ++y) {
        for (uint32_t x = 0; x < side; ++x) {
            if (filled[static_cast<size_t>(y) * side + x]) {
                continue;
            }
            if (fromAncestor) {
                // The middle of the texel, in the tile's extent
                const auto ex = (static_cast<float>(x) + 0.5f) / static_cast<float>(side) * util::EXTENT;
                const auto ey = (static_cast<float>(y) + 0.5f) / static_cast<float>(side) * util::EXTENT;
                set(x, y, packHeight(sampleDEM(*ancestor->data, off, ex, ey), encoding));
            } else {
                set(x, y, flat);
            }
        }
    }
    return image;
}

RenderTerrain::DEMComposite* RenderTerrain::finerDEMTexture(const UnwrappedTileID& tileID,
                                                            gfx::Context& context,
                                                            const UnwrappedTileID* ancestorID) {
    // How many zoom levels under the tile are put together. A DEM tile deeper than that covers
    // less than a texel of the tile's texture.
    constexpr int maxDepth = 3;
    const auto underTile = [&](const UnwrappedTileID& id) {
        return std::cmp_greater(id.canonical.z, tileID.canonical.z) &&
               std::cmp_less_equal(id.canonical.z, tileID.canonical.z + maxDepth) && id.isChildOf(tileID);
    };

    // The texture made earlier stands while the DEM data it was made from does
    const auto made = demComposites.find(tileID);
    const auto isSource = [&](const UnwrappedTileID& id, const DEMTextureEntry& entry) {
        return std::any_of(made->second.sources.begin(), made->second.sources.end(), [&](const auto& source) {
            return source.id == id && source.data == entry.data;
        });
    };
    // Only DEM data the texture was not made from changes it. A tile the source has dropped since
    // (no data) leaves the heights it gave in place: made again without it, they would go.
    size_t count = 0;
    bool unchanged = made != demComposites.end();
    for (const auto& [id, entry] : demTextures) {
        if (underTile(id)) {
            ++count;
            unchanged = unchanged && (!entry.data || isSource(id, entry));
        }
    }
    if (count == 0) {
        if (made != demComposites.end()) {
            demComposites.erase(made);
        }
        return nullptr;
    }
    if (ancestorID) {
        const auto& ancestorEntry = demTextures.at(*ancestorID);
        unchanged = unchanged && (!ancestorEntry.data || isSource(*ancestorID, ancestorEntry));
    }
    if (unchanged) {
        // Without a texture, the last try found nothing to put together from this data
        return made->second.texture ? &made->second : nullptr;
    }
    // A few a frame: the texture made earlier, if any, stands until a later frame makes it again
    if (compositesMadeThisFrame >= maxCompositesMadePerFrame) {
        return made != demComposites.end() && made->second.texture ? &made->second : nullptr;
    }
    ++compositesMadeThisFrame;

    DEMComposite entry{.texture = nullptr, .dim = 0, .sources = {}, .sampledAt = demUpdateCounter};
    for (const auto& [id, demEntry] : demTextures) {
        if (underTile(id) || (ancestorID && id == *ancestorID)) {
            entry.sources.push_back({.id = id, .data = demEntry.data});
        }
    }

    // Only a DEM tile the source still holds has data to read: a texture can outlive its tile
    std::vector<DEMPiece> pieces;
    DEMPiece ancestor{.id = tileID, .data = nullptr};
    auto held = loadedDEMTiles(demSource);
    for (const auto& [id, data] : demTilesForTesting) {
        held.push_back({.id = id, .data = data});
    }
    for (const auto& loaded : held) {
        if (underTile(loaded.id)) {
            pieces.push_back({.id = loaded.id, .data = loaded.data});
        } else if (ancestorID && loaded.id == *ancestorID) {
            ancestor = {.id = loaded.id, .data = loaded.data};
        }
    }
    // With no DEM tile held under the tile, or no data to fill the rest of it from where an ancestor's
    // texture stands, the ancestor's texture stays the one to bind
    // Finer tiles that cover the whole tile need no ancestor
    std::bitset<(1 << maxDepth) * (1 << maxDepth)> covered;
    constexpr size_t cells = size_t{1} << maxDepth;
    for (const auto& piece : pieces) {
        const int depth = piece.id.canonical.z - tileID.canonical.z;
        const size_t span = cells >> depth;
        const auto x0 = static_cast<size_t>(piece.id.canonical.x - (tileID.canonical.x << depth)) * span;
        const auto y0 = static_cast<size_t>(piece.id.canonical.y - (tileID.canonical.y << depth)) * span;
        for (size_t y = 0; y < span; ++y) {
            for (size_t x = 0; x < span; ++x) {
                covered.set((y0 + y) * cells + x0 + x);
            }
        }
    }
    if (!pieces.empty() && (!ancestorID || ancestor.data || covered.all())) {
        entry.dim = pieces.front().data->dim;
        entry.texture = createDEMTexture(
            context,
            DEMData(composeDEM(tileID, entry.dim, demEncoding, pieces, ancestor.data ? &ancestor : nullptr),
                    demEncoding));
    }
    DEMComposite& stored = demComposites.insert_or_assign(tileID, std::move(entry)).first->second;
    return stored.texture ? &stored : nullptr;
}

const std::shared_ptr<gfx::Texture2D>& RenderTerrain::getPlaceholderDEMTexture(gfx::Context& context) {
    if (!placeholderDEMTexture) {
        placeholderDEMEncoding = demEncoding;
        placeholderDEMTexture = context.createTexture2D();
        placeholderDEMTexture->setImage(std::make_shared<PremultipliedImage>(flatDEMImage(demEncoding)));
        placeholderDEMTexture->setSamplerConfiguration({.filter = gfx::TextureFilterType::Nearest,
                                                        .wrapU = gfx::TextureWrapType::Clamp,
                                                        .wrapV = gfx::TextureWrapType::Clamp});
    } else if (placeholderDEMEncoding != demEncoding) {
        // The unpack vector changed under drawables still bound to the placeholder (the first tile
        // of a Terrarium source loaded while the rest of the mesh waits). Their texture is the one
        // that changes, in place, as for a DEM tile whose border was backfilled.
        placeholderDEMEncoding = demEncoding;
        placeholderDEMTexture->setImage(std::make_shared<PremultipliedImage>(flatDEMImage(demEncoding)));
#if MLN_RENDER_BACKEND_OPENGL
        // OpenGL uploads at once; the other backends do it when the texture is next bound
        placeholderDEMTexture->upload();
#endif
    }
    return placeholderDEMTexture;
}

namespace {

// The ground at five points along each edge of a tile, corners included, [x][y] from the north-west
// corner in quarters of the tile; the middle points are unused
using EdgeHeights = std::array<std::array<float, 5>, 5>;

// The placeholder DEM image of a tile: placeholderGrid pixels a side behind the 2-texel border
// get_elevation reads, so texel t holds the height at (t - 1.5) / placeholderGrid across the tile.
// The heights are the Coons patch of the edges, each linear between its five points and carried on
// past its ends for the texels outside the tile, which get_elevation mixes in at the edges: it meets
// every edge, and is flat when they are.
PremultipliedImage placeholderImage(const EdgeHeights& edges, int grid, Tileset::RasterEncoding encoding) {
    const auto along = [](const std::array<float, 5>& points, double t) {
        const double s = t * 4.0;
        const int k = std::min(static_cast<int>(s), 3);
        return points[k] + (points[k + 1] - points[k]) * (s - k);
    };
    std::array<float, 5> north;
    std::array<float, 5> south;
    std::array<float, 5> west;
    std::array<float, 5> east;
    for (size_t k = 0; k < 5; ++k) {
        north[k] = edges[k][0];
        south[k] = edges[k][4];
        west[k] = edges[0][k];
        east[k] = edges[4][k];
    }
    const auto size = static_cast<uint32_t>(grid + 4);
    PremultipliedImage image(Size{size, size});
    for (uint32_t ty = 0; ty < size; ++ty) {
        const double v = (ty - 1.5) / grid;
        for (uint32_t tx = 0; tx < size; ++tx) {
            const double u = (tx - 1.5) / grid;
            const double height = (1 - v) * along(north, u) + v * along(south, u) + (1 - u) * along(west, v) +
                                  u * along(east, v) -
                                  ((1 - u) * (1 - v) * edges[0][0] + u * (1 - v) * edges[4][0] +
                                   (1 - u) * v * edges[0][4] + u * v * edges[4][4]);
            const auto texel = packHeight(height, encoding);
            uint8_t* px = image.data.get() + (ty * size + tx) * 4;
            std::copy(texel.begin(), texel.end(), px);
            px[3] = 255;
        }
    }
    return image;
}

// The world point (0 to 1 across the world) just outside a tile's edge at [x][y] of EdgeHeights
Point<double> justOutside(const UnwrappedTileID& tileID, int x, int y) {
    constexpr double outside = 1.0 / 512.0; // of the tile's width
    const double tiles = std::exp2(tileID.canonical.z);
    const auto at = [&](int k) {
        return k == 0 ? -outside : k == 4 ? 1.0 + outside : k / 4.0;
    };
    return {(tileID.canonical.x + tileID.wrap * tiles + at(x)) / tiles, (tileID.canonical.y + at(y)) / tiles};
}

bool onTheEdge(int x, int y) {
    return x == 0 || x == 4 || y == 0 || y == 4;
}

bool tileContains(const UnwrappedTileID& tileID, const Point<double>& world) {
    const double tiles = std::exp2(tileID.canonical.z);
    return std::floor(world.x * tiles) == tileID.canonical.x + tileID.wrap * tiles &&
           std::floor(world.y * tiles) == tileID.canonical.y;
}

} // namespace

const std::shared_ptr<gfx::Texture2D>& RenderTerrain::groundPlaceholderTexture(gfx::Context& context,
                                                                               const UnwrappedTileID& tileID) {
    auto& placeholder = groundPlaceholders[tileID];
    if (!placeholder.texture) {
        auto image = std::make_shared<PremultipliedImage>(placeholderImage({}, placeholderGrid, demEncoding));
        placeholder.image.assign(image->data.get(), image->data.get() + image->bytes());
        placeholder.texture = context.createTexture2D();
        placeholder.texture->setImage(std::move(image));
        placeholder.texture->setSamplerConfiguration({.filter = gfx::TextureFilterType::Nearest,
                                                      .wrapU = gfx::TextureWrapType::Clamp,
                                                      .wrapV = gfx::TextureWrapType::Clamp});
    }
    return placeholder.texture;
}

void RenderTerrain::updateGroundPlaceholders() {
    std::erase_if(groundPlaceholders, [&](const auto& placeholder) {
        const auto& id = placeholder.first;
        const auto drawn = tilesWithDrawables.find(OverscaledTileID(id.canonical.z, id.wrap, id.canonical));
        return drawn == tilesWithDrawables.end() || drawn->second.tier != 0;
    });
    if (groundPlaceholders.empty()) {
        return;
    }

    // This frame's loaded DEM, read at a point from the deepest tile that covers it
    std::unordered_map<UnwrappedTileID, const DEMData*> loaded;
    int maxZoom = -1;
    for (const auto& tile : loadedDEMTiles(demSource)) {
        loaded.emplace(tile.id, tile.data);
        maxZoom = std::max(maxZoom, static_cast<int>(tile.id.canonical.z));
    }
    const auto groundAt = [&](const Point<double>& world) -> std::optional<float> {
        for (int z = maxZoom; z >= 0; --z) {
            const double tiles = std::exp2(z);
            const double x = std::floor(world.x * tiles);
            const double y = std::floor(world.y * tiles);
            if (y < 0.0 || y >= tiles) {
                return std::nullopt;
            }
            const auto found = loaded.find(
                UnwrappedTileID(static_cast<uint8_t>(z), static_cast<int64_t>(x), static_cast<int64_t>(y)));
            if (found != loaded.end()) {
                return sampleDEM(*found->second,
                                 {.scale = 1.0f, .dx = 0.0f, .dy = 0.0f},
                                 static_cast<float>((world.x * tiles - x) * util::EXTENT),
                                 static_cast<float>((world.y * tiles - y) * util::EXTENT));
            }
        }
        return std::nullopt;
    };

    // The loaded ground just outside each tile's edges, and its mean
    struct Waiting {
        UnwrappedTileID id;
        GroundPlaceholder* placeholder;
        std::array<std::array<std::optional<float>, 5>, 5> ground{};
        std::optional<double> mean;
    };
    std::vector<Waiting> waiting;
    waiting.reserve(groundPlaceholders.size());
    for (auto& [id, placeholder] : groundPlaceholders) {
        Waiting& tile = waiting.emplace_back(
            Waiting{.id = id, .placeholder = &placeholder, .ground = {}, .mean = std::nullopt});
        double sum = 0.0;
        int count = 0;
        for (int x = 0; x <= 4; ++x) {
            for (int y = 0; y <= 4; ++y) {
                if (!onTheEdge(x, y)) {
                    continue;
                }
                tile.ground[x][y] = groundAt(justOutside(id, x, y));
                if (tile.ground[x][y]) {
                    sum += *tile.ground[x][y];
                    ++count;
                }
            }
        }
        if (count > 0) {
            tile.mean = sum / count;
        }
    }
    // A tile with none around takes the mean of the waiting tiles around it that have one, a ring of
    // tiles at a time, so a stretch of waiting tiles stands at the height of the ground at its edge
    for (bool spread = true; spread;) {
        spread = false;
        std::vector<std::pair<Waiting*, double>> ring;
        for (auto& tile : waiting) {
            if (tile.mean) {
                continue;
            }
            double sum = 0.0;
            int count = 0;
            for (int x = 0; x <= 4; ++x) {
                for (int y = 0; y <= 4; ++y) {
                    if (!onTheEdge(x, y)) {
                        continue;
                    }
                    const auto point = justOutside(tile.id, x, y);
                    for (const auto& other : waiting) {
                        if (other.mean && tileContains(other.id, point)) {
                            sum += *other.mean;
                            ++count;
                            break;
                        }
                    }
                }
            }
            if (count > 0) {
                ring.emplace_back(&tile, sum / count);
            }
        }
        for (const auto& [tile, mean] : ring) {
            tile->mean = mean;
            spread = true;
        }
    }

    // Each edge point with no loaded ground stands at the tile's mean
    for (auto& tile : waiting) {
        const auto mean = static_cast<float>(tile.mean ? *tile.mean : nearbyDEMHeight(tile.id));
        EdgeHeights edges{};
        for (int x = 0; x <= 4; ++x) {
            for (int y = 0; y <= 4; ++y) {
                edges[x][y] = tile.ground[x][y].value_or(mean);
            }
        }
        // Packed under the unpack vector in force, so a new encoding (see getPlaceholderDEMTexture)
        // changes the texels too
        auto image = std::make_shared<PremultipliedImage>(placeholderImage(edges, placeholderGrid, demEncoding));
        auto& placeholder = *tile.placeholder;
        if (!std::equal(placeholder.image.begin(),
                        placeholder.image.end(),
                        image->data.get(),
                        image->data.get() + image->bytes())) {
            placeholder.image.assign(image->data.get(), image->data.get() + image->bytes());
            placeholder.texture->setImage(std::move(image));
#if MLN_RENDER_BACKEND_OPENGL
            // OpenGL uploads at once; the other backends do it when the texture is next bound
            placeholder.texture->upload();
#endif
        }
    }
}

double RenderTerrain::nearbyDEMHeight(const UnwrappedTileID& tileID) const {
    if (demSource && demSource->baseImpl->type == style::SourceType::RasterDEM) {
        constexpr int nearbyLevels = 3;
        if (const auto range = static_cast<const RenderRasterDEMSource*>(demSource)->getNearbyElevationRange(
                tileID.canonical, nearbyLevels)) {
            return (static_cast<double>(range->min) + range->max) / 2.0;
        }
    }
    return 0.0;
}

void RenderTerrain::renderDepth(RenderOrchestrator& orchestrator,
                                const RenderTree& renderTree,
                                PaintParameters& parameters) {
    if (!depthLayerGroup || depthLayerGroup->empty()) {
        return;
    }
    prepareDepthTarget(parameters);
    if (!depthRenderTarget) {
        return;
    }
    // The packed-depth output is a function of the camera projection and the terrain mesh set
    // only. When neither changed since the last depth render, the existing depth texture is
    // still correct - skip the whole pass. This is what makes a static scene cheap; the depth
    // is redrawn only on camera movement or a mesh/tile change. (From 604f293; without this
    // gate the pass ran every frame, which is the state that flickered.)
    const mat4& proj = parameters.transformParams.projMatrix;
    const bool cameraMoved = !lastDepthProjMatrix || *lastDepthProjMatrix != proj;
    if (!depthDirty && !cameraMoved) {
        return;
    }

#if MLN_RENDER_BACKEND_OPENGL
    // Instanced depth pass: refresh the per-instance UBO array (camera-dependent transforms)
    // and bind the packed DEM array to the unit the shader's u_dem_array sampler expects. The
    // instanced drawable carries no gfx textures, so nothing else touches this unit during the
    // depth render. (Bind integration is the main on-device shakeout item - Texture2DArray is
    // GL-only and outside the gfx texture abstraction.)
    updateInstancedDepthUBO(parameters);
    // The DEM array is bound by the instanced drawable itself (DrawableGL::setArrayTexture ->
    // bindTextures), so no manual bind here.
#endif
    depthRenderTarget->render(orchestrator, renderTree, parameters);
    parameters.context.renderingStats().numDepthPasses++;
    lastDepthProjMatrix = proj;
    depthDirty = false;
}

void RenderTerrain::prepareDepthTarget(PaintParameters& parameters) {
    // Called at the start of the render (before the upload phase) as well as from
    // renderDepth, so the depth target already exists when the symbol tweaker binds
    // getDepthTexture() for this frame. Creating it lazily in renderDepth alone left
    // the symbols bound to the far-plane placeholder for that frame - permanently so
    // in single-frame renders like the render tests, where terrain occlusion then
    // never engaged.
    const Size size = parameters.backend.getDefaultRenderable().getSize();
    if (size.isEmpty()) {
        // Early frames can run before the surface has a real size; a degenerate
        // render target here would hand the symbol tweaker a broken texture
        return;
    }
    bool fresh = false;
    if (!depthRenderTarget || !depthRenderTarget->getTexture() || depthRenderTarget->getTexture()->getSize() != size) {
        depthRenderTarget = parameters.context.createRenderTarget(
            size, gfx::TextureChannelDataType::UnsignedByte, /*stencil=*/false);
        depthLayerGroupAttached = nullptr;
        if (!depthRenderTarget) {
            return;
        }
        fresh = true;
        // Far plane everywhere the terrain does not cover (unpack_depth(1,1,1,1) ~ 1.0)
        depthRenderTarget->setClearColor(Color::white());
        // The packed digits must not be filtered: blending neighbouring texels'
        // channels decodes to garbage (offscreen textures default to Linear)
        depthRenderTarget->getTexture()->setSamplerConfiguration({.filter = gfx::TextureFilterType::Nearest,
                                                                  .wrapU = gfx::TextureWrapType::Clamp,
                                                                  .wrapV = gfx::TextureWrapType::Clamp});
    }
    // Attach the depth layer group once per target; it may not have existed yet when the
    // target was first created on an early frame. Attaching on every call marked the pass
    // dirty on every frame, so the skip in renderDepth never fired.
    if (depthLayerGroup && (fresh || depthLayerGroupAttached != depthLayerGroup.get())) {
        depthRenderTarget->addLayerGroup(depthLayerGroup, /*replace=*/true);
        depthLayerGroupAttached = depthLayerGroup.get();
        depthDirty = true; // fresh target must be drawn
    }
}

const std::shared_ptr<gfx::Texture2D>& RenderTerrain::getDepthTexture(gfx::Context& context) {
    if (depthRenderTarget && depthRenderTarget->getTexture()) {
        return depthRenderTarget->getTexture();
    }
    if (!placeholderDepthTexture) {
        // Far-plane packed depth: symbols compare as visible until the pass runs
        auto image = std::make_shared<PremultipliedImage>(Size{1, 1});
        std::memset(image->data.get(), 0xFF, image->bytes());
        placeholderDepthTexture = context.createTexture2D();
        placeholderDepthTexture->setImage(image);
        placeholderDepthTexture->setSamplerConfiguration({.filter = gfx::TextureFilterType::Nearest,
                                                          .wrapU = gfx::TextureWrapType::Clamp,
                                                          .wrapV = gfx::TextureWrapType::Clamp});
    }
    return placeholderDepthTexture;
}

gfx::Texture2D* RenderTerrain::getDrawnDepthTexture(gfx::Context& context, const Size& size) {
    // renderDepth draws the depth target before the main pass whenever the terrain has depth drawables
    if (!depthLayerGroup || depthLayerGroup->empty()) {
        return nullptr;
    }
    const auto& texture = getDepthTexture(context);
    return texture && texture->getSize() == size ? texture.get() : nullptr;
}

RenderTerrain::Haze RenderTerrain::getHaze(const TransformState& state) const {
    // Distance haze (Map::setTerrainHaze), as maplibre-gl-js's terrain fog with fog-ground-blend 0.5, its
    // near plane at n, the camera-to-center distance, and its far plane where the haze is to be full,
    // `range` times n. (gl-js puts its fog near plane at the sea-level point under the center; the center
    // itself keeps the reach the same multiple of n over high ground.) gl-js's fog depth at view depth d,
    // far / (far - n) * (1 - n / d), is clear up to 0.5 and full at 1; the shaders take the haze as
    // clamp(a - b / d, 0, 1) squared, with a = (far + n) / (far - n) and b = 2 far n / (far - n). As in
    // gl-js it fades in between pitches of 60 and 70 degrees. Off, a and b are 0 and the color is clear.
    const double hazeNear = state.getCameraToCenterDistance();
    const double hazeFar = hazeNear * hazeRange;
    const double hazeFade = std::clamp((state.getPitch() - util::deg2rad(60.0)) / util::deg2rad(10.0), 0.0, 1.0);
    if (hazeFar <= hazeNear || hazeFade <= 0.0) {
        return {};
    }
    const double hazeSpan = hazeFar - hazeNear;
    return {.color = hazeColor * static_cast<float>(hazeFade),
            .ramp = {{static_cast<float>((hazeFar + hazeNear) / hazeSpan),
                      static_cast<float>(2.0 * hazeFar * hazeNear / hazeSpan)}}};
}

float RenderTerrain::getExaggeration() const {
    return impl->exaggeration;
}

const std::string& RenderTerrain::getSourceID() const {
    return impl->sourceID;
}

bool RenderTerrain::isEnabled() const {
    return !impl->sourceID.empty();
}

const RenderTerrain::TerrainMesh& RenderTerrain::getMesh(gfx::Context& context) {
    if (!mesh) {
        generateMesh(context);
    }
    return *mesh;
}

const RenderTerrain::TerrainMesh& RenderTerrain::getDepthMesh(gfx::Context& context) {
    // The instanced depth pass reuses the full terrain mesh; the source PR's coarser
    // depth-only mesh (getDepthMesh/buildMesh) is a separable optimization not pulled here.
    return getMesh(context);
}

void RenderTerrain::generateMesh(gfx::Context& /*context*/) {
    // A regular grid mesh (reused for every tile, displaced by the DEM in the
    // vertex shader) plus a skirt: each tile edge is duplicated into a curtain
    // that the shader drops by u_ele_delta, hiding the cracks between neighbouring
    // tiles at different zoom levels. Ported from maplibre-gl-js Terrain
    // getTerrainMesh()/_buildSkirts(). TerrainSkirtLength::None builds the bare grid.
    const size_t gridSize = MESH_SIZE;
    const size_t vps = gridSize + 1; // vertices per side
    const float step = static_cast<float>(util::EXTENT) / static_cast<float>(gridSize);

    std::vector<int16_t> vertices;
    std::vector<uint16_t> indices;

    // Each vertex is 4 shorts: x, y, skirt flag (0 = surface, 1 = skirt),
    // unused. uv is derived from x,y in the shader, so the 3rd/4th shorts are free
    // to carry the skirt flag (the native analog of gl-js Pos3d.z).
    const auto addVert = [&](float x, float y, int16_t skirt) {
        vertices.push_back(static_cast<int16_t>(x));
        vertices.push_back(static_cast<int16_t>(y));
        vertices.push_back(skirt);
        vertices.push_back(0);
    };

    // Surface grid
    for (size_t y = 0; y < vps; ++y) {
        for (size_t x = 0; x < vps; ++x) {
            addVert(x * step, y * step, 0);
        }
    }
    for (size_t y = 0; y < gridSize; ++y) {
        for (size_t x = 0; x < gridSize; ++x) {
            const uint16_t topLeft = static_cast<uint16_t>(y * vps + x);
            const uint16_t topRight = static_cast<uint16_t>(topLeft + 1);
            const uint16_t bottomLeft = static_cast<uint16_t>((y + 1) * vps + x);
            const uint16_t bottomRight = static_cast<uint16_t>(bottomLeft + 1);
            indices.push_back(topLeft);
            indices.push_back(bottomLeft);
            indices.push_back(topRight);
            indices.push_back(topRight);
            indices.push_back(bottomLeft);
            indices.push_back(bottomRight);
        }
    }

    // Skirts are baked into the shared mesh; TerrainSkirtLength::None leaves the bare grid.
    if (meshSkirtLength != TerrainSkirtLength::None) {
        // Top/bottom skirt rows (reference the grid's top/bottom edge rows)
        const auto extent = static_cast<float>(util::EXTENT);
        const uint16_t offsetTop = static_cast<uint16_t>(vertices.size() / 4);
        const uint16_t offsetTopEdge = 0;
        const uint16_t offsetBottom = static_cast<uint16_t>(offsetTop + vps);
        const uint16_t offsetBottomEdge = static_cast<uint16_t>(vps * gridSize);
        for (size_t x = 0; x < vps; ++x) {
            addVert(x * step, 0.0f, 1);
        }
        for (size_t x = 0; x < vps; ++x) {
            addVert(x * step, extent, 1);
        }
        for (size_t x = 0; x < gridSize; ++x) {
            indices.insert(indices.end(),
                           {static_cast<uint16_t>(offsetBottomEdge + x),
                            static_cast<uint16_t>(offsetBottom + x),
                            static_cast<uint16_t>(offsetBottom + x + 1),
                            static_cast<uint16_t>(offsetBottomEdge + x),
                            static_cast<uint16_t>(offsetBottom + x + 1),
                            static_cast<uint16_t>(offsetBottomEdge + x + 1),
                            static_cast<uint16_t>(offsetTopEdge + x),
                            static_cast<uint16_t>(offsetTop + x + 1),
                            static_cast<uint16_t>(offsetTop + x),
                            static_cast<uint16_t>(offsetTopEdge + x),
                            static_cast<uint16_t>(offsetTopEdge + x + 1),
                            static_cast<uint16_t>(offsetTop + x + 1)});
        }

        // Left/right skirt frames (self-contained strips of paired surface/skirt verts)
        const uint16_t offsetLeft = static_cast<uint16_t>(vertices.size() / 4);
        const uint16_t offsetRight = static_cast<uint16_t>(offsetLeft + vps * 2);
        for (int edge = 0; edge <= 1; ++edge) {
            for (size_t y = 0; y < vps; ++y) {
                for (int16_t z = 0; z <= 1; ++z) {
                    addVert(static_cast<float>(edge) * extent, y * step, z);
                }
            }
        }
        for (size_t y = 0; y < gridSize * 2; y += 2) {
            indices.insert(indices.end(),
                           {static_cast<uint16_t>(offsetLeft + y),
                            static_cast<uint16_t>(offsetLeft + y + 1),
                            static_cast<uint16_t>(offsetLeft + y + 3),
                            static_cast<uint16_t>(offsetLeft + y),
                            static_cast<uint16_t>(offsetLeft + y + 3),
                            static_cast<uint16_t>(offsetLeft + y + 2),
                            static_cast<uint16_t>(offsetRight + y),
                            static_cast<uint16_t>(offsetRight + y + 3),
                            static_cast<uint16_t>(offsetRight + y + 1),
                            static_cast<uint16_t>(offsetRight + y),
                            static_cast<uint16_t>(offsetRight + y + 2),
                            static_cast<uint16_t>(offsetRight + y + 3)});
        }
    }

    mesh = TerrainMesh{.vertexBuffer = nullptr, // created when building the drawable
                       .indexBuffer = nullptr,  // created when building the drawable
                       .vertexCount = vertices.size() / 4,
                       .indexCount = indices.size(),
                       .vertices = std::move(vertices),
                       .indices = std::make_shared<gfx::IndexVectorBase>(std::move(indices))};
    // The topology never changes. Drop its CPU copy after the first GPU upload.
    // The uploaded buffer belongs to that renderer's context: this mesh must be dropped
    // with the context, not reused after context replacement. RenderOrchestrator owns
    // RenderTerrain within Renderer::Impl; context replacement recreates the renderer.
    mesh->indices->release();
}

std::shared_ptr<gfx::Texture2D> RenderTerrain::createDEMTexture(gfx::Context& context, const DEMData& demData) {
    // Get the DEM image data
    const auto& imagePtr = demData.getImagePtr();
    if (!imagePtr || imagePtr->size.isEmpty()) {
        Log::Warning(Event::Render, "DEM data has no image");
        return nullptr;
    }

    // Create a new texture
    auto texture = context.createTexture2D();
    if (!texture) {
        Log::Error(Event::Render, "Failed to create DEM texture");
        return nullptr;
    }

    // Set the image data
    texture->setImage(imagePtr);

    // Nearest filtering: the packed Terrain-RGB/Terrarium DEM cannot be hardware
    // interpolated (blending the encoded bytes does not blend the decoded
    // elevations), so shaders decode each texel and interpolate in meters via
    // get_elevation(). This matches maplibre-gl-js, which binds the DEM NEAREST.
    texture->setSamplerConfiguration({.filter = gfx::TextureFilterType::Nearest,
                                      .wrapU = gfx::TextureWrapType::Clamp,
                                      .wrapV = gfx::TextureWrapType::Clamp});

    return texture;
}

std::unique_ptr<gfx::Drawable> RenderTerrain::createDrawableForTile(gfx::Context& context,
                                                                    gfx::ShaderRegistry& shaders,
                                                                    const OverscaledTileID& tileID,
                                                                    std::shared_ptr<gfx::Texture2D> demTexture,
                                                                    std::shared_ptr<gfx::Texture2D> mapTexture,
                                                                    bool depthPass) {
    // Ensure mesh is generated
    const auto& terrainMesh = getMesh(context);

    if (terrainMesh.vertices.empty() || terrainMesh.indexCount == 0) {
        Log::Error(Event::Render, "Terrain mesh is empty, cannot create drawable");
        return nullptr;
    }

    // Get terrain shader
    auto terrainShader = context.getGenericShader(shaders, depthPass ? "TerrainDepthShader" : "TerrainShader");
    if (!terrainShader) {
        // The depth shader is registered on Metal, Vulkan and WebGPU, and the group size check in
        // update() relies on that: a tile without its depth drawable would make the check start both
        // groups over every frame. Were it missing all the same, symbols would sample the far-plane
        // placeholder and stay visible.
        if (!depthPass) {
            Log::Error(Event::Render, "Terrain shader not found");
        }
        return nullptr;
    }

    // Create drawable builder
    auto builder = context.createDrawableBuilder(depthPass ? "terrain-depth-tile" : "terrain-tile");
    if (!builder) {
        Log::Error(Event::Render, "Failed to create drawable builder for terrain tile");
        return nullptr;
    }

    // The drape pass uses the Translucent render pass because it renders in
    // forward order (high index = front), unlike Opaque which renders reversed.
    builder->setShader(terrainShader);
    builder->setRenderPass(RenderPass::Translucent);
    if (depthPass) {
        // The depth pass renders packed depth with real depth testing so the
        // nearest surface wins, into the terrain depth target (renderDepth)
        builder->setDepthType(gfx::DepthMaskType::ReadWrite);
        builder->setColorMode(gfx::ColorMode::unblended());
        builder->setEnableDepth(true);
        builder->setIs3D(true);
    } else {
        // The terrain surface is 3D geometry, so it tests and writes depth: nearer
        // terrain occludes farther terrain, and - crucially - occludes the skirt
        // curtains hanging below each tile edge, so the skirts only show through
        // the cracks they exist to fill rather than drawing over the surface.
        //
        // Symbols (and other layers that occlude against terrain via the depth
        // texture) must not main-depth-test against this surface, or they would be
        // culled by the terrain they sit on - the symbol tweaker disables their
        // depth test while terrain is enabled.
        // Match maplibre-gl-js / Mapbox: the terrain surface is opaque 3D geometry
        // drawn with a depth test+write (LEQUAL, ReadWrite), not the earlier
        // depth-off / "2D for now" hack. On tiled GPUs (this device is PowerVR) opaque
        // depth-tested geometry is eligible for hidden-surface removal, so occluded
        // fragments skip the drape sample instead of always running it.
        builder->setDepthType(gfx::DepthMaskType::ReadWrite);
        builder->setColorMode(gfx::ColorMode::unblended());
        builder->setEnableDepth(true);
        builder->setIs3D(true);
    }

    // Set vertex data - copy vertices to raw buffer
    std::vector<uint8_t> vertexData(terrainMesh.vertices.size() * sizeof(int16_t));
    std::memcpy(vertexData.data(), terrainMesh.vertices.data(), vertexData.size());
    builder->setRawVertices(std::move(vertexData), terrainMesh.vertexCount, gfx::AttributeDataType::Short4);

    // Set index data and segments
    // Create a single segment covering the entire terrain mesh
    SegmentVector segments;
    segments.emplace_back(0,                       // vertex offset
                          0,                       // index offset
                          terrainMesh.vertexCount, // vertex count
                          terrainMesh.indexCount); // index count

    builder->setSegments(gfx::Triangles(), terrainMesh.indices, segments.data(), segments.size());

    // Set the DEM texture
    if (demTexture) {
        builder->setTexture(demTexture, 0); // Texture index 0 for DEM
    }

    // The depth pass samples only the DEM and writes packed depth, so it has no
    // map texture by design; only the draped pass binds the drape render target
    if (!depthPass) {
        if (mapTexture) {
            builder->setTexture(mapTexture, 1); // Texture index 1 for map
        } else {
            Log::Warning(Event::Render, "No drape texture for terrain tile " + util::toString(tileID));
        }
    }

    // Flush to create the drawable
    builder->flush(context);

    // Get the drawable
    auto drawables = builder->clearDrawables();
    if (drawables.empty()) {
        Log::Error(Event::Render, "Failed to create terrain drawable for tile");
        return nullptr;
    }

    // Set tile ID on the drawable
    auto& drawable = drawables[0];
    drawable->setTileID(tileID);

    return std::move(drawable);
}

void RenderTerrain::activateLayerGroup(bool activate, UniqueChangeRequestVec& changes) {
    if (layerGroup) {
        if (activate) {
            changes.emplace_back(std::make_unique<AddLayerGroupRequest>(layerGroup));
        } else {
            changes.emplace_back(std::make_unique<RemoveLayerGroupRequest>(layerGroup));
        }
    }
}

void RenderTerrain::deactivate(UniqueChangeRequestVec& changes) {
    // depthLayerGroup / depthRenderTarget are owned by this RenderTerrain and
    // released with it; only the mesh layerGroup is registered separately with
    // the orchestrator, so that is all we need to unregister here.
    activateLayerGroup(false, changes);
}

#if MLN_RENDER_BACKEND_OPENGL
void RenderTerrain::packDEMArrayLayer(gfx::Context& context, const UnwrappedTileID& id, const DEMData& demData) {
    const auto& imagePtr = demData.getImagePtr();
    if (!imagePtr || imagePtr->size.isEmpty()) {
        return;
    }
    if (!demTextureArray) {
        demTextureArray = std::make_unique<gl::Texture2DArray>(static_cast<gl::Context&>(context));
    }
    // All DEM tiles from one source share a size, so this allocates once and no-ops after.
    demTextureArray->allocate(imagePtr->size, maxDEMArrayLayers);
    if (!demTextureArray->valid()) {
        return;
    }

    uint32_t layer = 0;
    if (const auto it = demArrayLayer.find(id); it != demArrayLayer.end()) {
        layer = it->second; // re-upload into the tile's existing slot
    } else if (!demArrayFreeLayers.empty()) {
        layer = demArrayFreeLayers.back();
        demArrayFreeLayers.pop_back();
        demArrayLayer[id] = layer;
    } else if (demArrayNextLayer < maxDEMArrayLayers) {
        layer = demArrayNextLayer++;
        demArrayLayer[id] = layer;
    } else {
        return; // array full - tile keeps its per-tile texture, just not instanced
    }
    demTextureArray->uploadLayer(layer, imagePtr->data.get());
}

void RenderTerrain::freeDEMArrayLayer(const UnwrappedTileID& id) {
    if (const auto it = demArrayLayer.find(id); it != demArrayLayer.end()) {
        demArrayFreeLayers.push_back(it->second);
        demArrayLayer.erase(it);
    }
}

// Build the instanced depth drawables covering the current depthInstances: the shared depth
// mesh drawn N times, with a_instance = [0..N-1] selecting each tile's slot in the
// TerrainDepthInstanceUBO array (filled per frame in updateInstancedDepthUBO). The uniform block
// holds maxDepthInstances, so a larger set is split into chunks, one drawable per chunk, named
// by chunk index. No tile id is set, so the terrain tweaker skips them; no gfx textures, since
// the DEM array is bound manually in renderDepth. Called only when the tile set changes.
void RenderTerrain::rebuildInstancedDepthDrawable(gfx::Context& context, gfx::ShaderRegistry& shaders) {
    auto* depthLg = static_cast<LayerGroup*>(depthLayerGroup.get());
    if (!depthLg) {
        return;
    }
    depthLg->clearDrawables();
    const std::size_t total = depthInstances.size();
    if (total == 0 || !demTextureArray || !demTextureArray->valid()) {
        return;
    }

    const auto& depthMeshRef = getDepthMesh(context);
    if (depthMeshRef.vertices.empty() || depthMeshRef.indexCount == 0) {
        return;
    }
    auto shader = context.getGenericShader(shaders, "TerrainDepthShader");
    if (!shader) {
        return;
    }

    for (std::size_t first = 0, chunk = 0; first < total; first += maxDepthInstances, ++chunk) {
        const std::size_t n = std::min<std::size_t>(maxDepthInstances, total - first);
        auto builder = context.createDrawableBuilder(std::string(depthDrawableNamePrefix) + std::to_string(chunk));
        if (!builder) {
            return;
        }
        builder->setShader(shader);
        builder->setRenderPass(RenderPass::Translucent);
        builder->setDepthType(gfx::DepthMaskType::ReadWrite);
        builder->setColorMode(gfx::ColorMode::unblended());
        builder->setEnableDepth(true);
        builder->setIs3D(true);

        std::vector<uint8_t> vtx(depthMeshRef.vertices.size() * sizeof(int16_t));
        std::memcpy(vtx.data(), depthMeshRef.vertices.data(), vtx.size());
        builder->setRawVertices(std::move(vtx), depthMeshRef.vertexCount, gfx::AttributeDataType::Short4);

        SegmentVector segs;
        segs.emplace_back(0, 0, depthMeshRef.vertexCount, depthMeshRef.indexCount);
        builder->setSegments(gfx::Triangles(), depthMeshRef.indices, segs.data(), segs.size());

        // Per-instance index attribute (divisor 1). Its element count is the instance count the
        // GL backend draws (drawInstanced uses instanceAttrs->getMinCount()).
        auto instAttrs = context.createVertexAttributeArray();
        if (const auto& a = instAttrs->set(shaders::idTerrainInstanceVertexAttribute)) {
            for (std::size_t i = 0; i < n; ++i) {
                a->set(i, static_cast<float>(i));
            }
        }
        builder->setInstanceAttributes(std::move(instAttrs));

        builder->flush(context);
        auto drawables = builder->clearDrawables();
        if (!drawables.empty()) {
            // Bind the packed DEM array as u_dem_array (slot idTerrainDEMArrayTexture); DrawableGL
            // binds it in bindTextures() with the program active, using the shader sampler location.
            static_cast<gl::DrawableGL&>(*drawables[0])
                .setArrayTexture(demTextureArray.get(), shaders::idTerrainDEMArrayTexture);
            depthLg->addDrawable(std::move(drawables[0]));
        }
    }
}

// Refresh the per-instance UBO array every frame (the transform depends on the camera) and
// bind it + the shared props UBO directly on the instanced drawable, so the terrain tweaker's
// layer-level TerrainDrawableUBO consolidation does not clobber it. Bound at idTerrainDrawableUBO
// as the array the shader indexes by a_instance.
void RenderTerrain::updateInstancedDepthUBO(PaintParameters& parameters) {
    auto* depthLg = static_cast<LayerGroup*>(depthLayerGroup.get());
    const std::size_t total = depthInstances.size();

    if (!depthLg || total == 0) {
        return;
    }
    auto& context = parameters.context;

    // The shader declares the block as a fixed array u_inst[TERRAIN_MAX_INSTANCES]
    // (== maxDepthInstances), so GLES requires the bound buffer/range to be at least
    // that full static size (sizeof(UBO) * maxDepthInstances). Allocate the whole block
    // per chunk and fill only its used entries; the rest stay zero-initialized. Sizing the
    // buffer to the count instead triggers "Bound buffer is too small" and the draw is dropped.
    const std::size_t chunks = (total + maxDepthInstances - 1) / maxDepthInstances;
    const std::size_t bytes = sizeof(shaders::TerrainDepthInstanceUBO) * maxDepthInstances;
    depthInstanceUBOs.resize(chunks);
    for (std::size_t chunk = 0; chunk < chunks; ++chunk) {
        std::vector<shaders::TerrainDepthInstanceUBO> arr(maxDepthInstances);
        const std::size_t first = chunk * maxDepthInstances;
        const std::size_t n = std::min<std::size_t>(maxDepthInstances, total - first);
        for (std::size_t i = 0; i < n; ++i) {
            const auto& inst = depthInstances[first + i];
            mat4 m = parameters.matrixForTile(inst.tileID.toUnwrapped());
#if !MLN_RENDER_BACKEND_OPENGL
            matrix::remapClipZToUnitRange(m);
#endif
            arr[i].matrix = util::cast<float>(m);
            arr[i].dem_coords = inst.demCoords;
            arr[i].dem_layer = inst.demLayer;
            arr[i].skirt_edges = inst.skirtEdges;
            arr[i].pad2 = arr[i].pad3 = 0.0f;
        }
        auto& ubo = depthInstanceUBOs[chunk];
        if (!ubo || ubo->getSize() < bytes) {
            ubo = context.createUniformBuffer(arr.data(), bytes, false, true);
        } else {
            ubo->update(arr.data(), bytes);
        }
    }

    // Shared evaluated props (unpack / exaggeration / skirt offset), same as the tweaker.
    const auto zoom = std::max(parameters.state.getZoom(), 0.0);
    const float elevationOffset = static_cast<float>(util::M2PI * util::EARTH_RADIUS_M / std::pow(2.0, zoom) / 5.0);
    const shaders::TerrainEvaluatedPropsUBO propsUBO = {.unpack = getDEMUnpackVector(),
                                                        .exaggeration = getExaggeration(),
                                                        .elevation_offset = elevationOffset,
                                                        .pad1 = 0.0f,
                                                        .pad2 = 0.0f,
                                                        .haze_color = {0.0f, 0.0f, 0.0f, 0.0f},
                                                        .haze_ramp = {0.0f, 0.0f},
                                                        .pad3 = 0.0f,
                                                        .pad4 = 0.0f};

    depthLg->visitDrawables([&](gfx::Drawable& drawable) {
        // The drawable's name ends in its chunk index (see rebuildInstancedDepthDrawable).
        const auto& name = drawable.getName();
        if (!name.starts_with(depthDrawableNamePrefix)) {
            return;
        }
        const std::size_t chunk = std::strtoul(name.c_str() + depthDrawableNamePrefix.size(), nullptr, 10);
        if (chunk >= depthInstanceUBOs.size()) {
            return;
        }
        auto& u = drawable.mutableUniformBuffers();
        u.set(shaders::idTerrainDrawableUBO, depthInstanceUBOs[chunk]);
        u.createOrUpdate(shaders::idTerrainEvaluatedPropsUBO, &propsUBO, context);
    });
}
#endif

} // namespace mln
