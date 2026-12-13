#include <mln/renderer/terrain_elevation_index.hpp>

#include <mln/geometry/dem_data.hpp>
#include <mln/math/clamp.hpp>
#include <mln/map/transform_state.hpp>
#include <mln/util/projection.hpp>

#include <algorithm>
#include <cmath>
#include <limits>

namespace mln {

TerrainElevationIndex::Grid::Grid(const DEMData& dem)
    : dim(dem.dim) {
    const int32_t side = dim + 2;
    heights.resize(static_cast<size_t>(side) * side);
    bool anyGround = false;
    for (int32_t y = -1; y <= dim; ++y) {
        for (int32_t x = -1; x <= dim; ++x) {
            const float h = dem.getElevation(x, y);
            heights[static_cast<size_t>(y + 1) * side + static_cast<size_t>(x + 1)] = h;
            maxHeight = std::max(maxHeight, h);
            if (h >= lowestGroundMeters) {
                minHeight = anyGround ? std::min(minHeight, h) : h;
                anyGround = true;
            }
        }
    }
}

TerrainElevationIndex::TerrainElevationIndex(std::vector<Tile> tiles_,
                                             float exaggeration_,
                                             std::vector<UnwrappedTileID> meshTiles_)
    : tiles(std::move(tiles_)),
      meshTiles(std::move(meshTiles_)),
      exaggeration(exaggeration_) {
    for (const auto& tile : tiles) {
        const uint8_t z = tile.id.canonical.z;
        auto level = std::find_if(levels.begin(), levels.end(), [z](const Level& l) { return l.z == z; });
        if (level == levels.end()) {
            levels.push_back(Level{.z = z, .tiles = {}});
            level = std::prev(levels.end());
        }
        const int64_t across = int64_t{1} << z;
        const int64_t x = static_cast<int64_t>(tile.id.wrap) * across + tile.id.canonical.x;
        level->tiles.emplace(key(x, tile.id.canonical.y), &tile);
        maxElevation = std::max(maxElevation, static_cast<double>(tile.grid->maxHeight) * exaggeration);
        minElevation = std::min(minElevation, static_cast<double>(tile.grid->minHeight) * exaggeration);
    }
    std::sort(levels.begin(), levels.end(), [](const Level& a, const Level& b) { return a.z > b.z; });
    for (const auto& id : meshTiles) {
        const uint8_t z = id.canonical.z;
        auto level = std::find_if(meshLevels.begin(), meshLevels.end(), [z](const MeshLevel& l) { return l.z == z; });
        if (level == meshLevels.end()) {
            meshLevels.push_back(MeshLevel{.z = z, .tiles = {}});
            level = std::prev(meshLevels.end());
        }
        const int64_t across = int64_t{1} << z;
        level->tiles.insert(key(static_cast<int64_t>(id.wrap) * across + id.canonical.x, id.canonical.y));
    }
    std::sort(meshLevels.begin(), meshLevels.end(), [](const MeshLevel& a, const MeshLevel& b) { return a.z > b.z; });
    // The DEM tile each mesh tile is drawn on: the deepest under its center, no deeper than it. The
    // center is the north-west corner of the child tile south-east of it.
    for (const auto& id : meshTiles) {
        const int64_t across = int64_t{1} << id.canonical.z;
        const LatLng center(UnwrappedTileID(static_cast<uint8_t>(id.canonical.z + 1),
                                            2 * (static_cast<int64_t>(id.wrap) * across + id.canonical.x) + 1,
                                            2 * static_cast<int64_t>(id.canonical.y) + 1));
        Point<double> inTile;
        if (const Tile* dem = findTile(center, id.canonical.z, inTile)) {
            const double lowest = static_cast<double>(dem->grid->minHeight) * exaggeration;
            lowestDrawnElevation = std::min(lowestDrawnElevation.value_or(lowest), lowest);
        }
    }
}

namespace {

// Bilinear interpolation of the DEM texels at (u, v) in the tile (0 to 1 across it), as
// RenderTerrain::getElevation and the shaders' get_elevation: pixel i holds the height of its cell,
// centred at (i + 0.5) / dim, so a point maps to pixel coordinate uv * dim - 0.5, which reaches into
// the border within half a pixel of the tile's edge. Unexaggerated metres.
double sampleGrid(const TerrainElevationIndex::Grid& grid, double u, double v) {
    const auto dim = static_cast<double>(grid.dim);
    const double px = util::clamp(u * dim - 0.5, -0.5, dim - 0.5);
    const double py = util::clamp(v * dim - 0.5, -0.5, dim - 0.5);
    const auto x0 = static_cast<int32_t>(std::floor(px));
    const auto y0 = static_cast<int32_t>(std::floor(py));
    const double tx = px - x0;
    const double ty = py - y0;
    const double tl = grid.get(x0, y0);
    const double tr = grid.get(x0 + 1, y0);
    const double bl = grid.get(x0, y0 + 1);
    const double br = grid.get(x0 + 1, y0 + 1);
    const double top = tl + (tr - tl) * tx;
    const double bottom = bl + (br - bl) * tx;
    return top + (bottom - top) * ty;
}

} // namespace

const TerrainElevationIndex::Tile* TerrainElevationIndex::findTile(const LatLng& latLng,
                                                                   uint8_t maxZoom,
                                                                   Point<double>& inTile) const {
    for (const auto& level : levels) {
        if (level.z > maxZoom) {
            continue;
        }
        // The integer-zoom overload projects into tile units (world size 2^z), not pixels.
        const Point<double> world = Projection::project(latLng, level.z);
        const double fx = std::floor(world.x);
        const double fy = std::floor(world.y);
        const auto found = level.tiles.find(key(static_cast<int64_t>(fx), static_cast<int64_t>(fy)));
        if (found != level.tiles.end()) {
            inTile = {world.x - fx, world.y - fy};
            return found->second;
        }
    }
    return nullptr;
}

std::optional<double> TerrainElevationIndex::getMeshElevation(const LatLng& latLng) const {
    for (const auto& level : meshLevels) {
        const Point<double> world = Projection::project(latLng, level.z);
        const double tileX = std::floor(world.x);
        const double tileY = std::floor(world.y);
        if (!level.tiles.contains(key(static_cast<int64_t>(tileX), static_cast<int64_t>(tileY)))) {
            continue;
        }
        // A mesh tile is drawn on its own DEM tile or, past the DEM's zoom or while its own loads, on
        // the closest ancestor's (RenderTerrain::update). Without either it is drawn flat.
        Point<double> inDEM;
        const Tile* dem = findTile(latLng, level.z, inDEM);
        if (!dem) {
            return std::nullopt;
        }
        // The cell of the mesh the location is in, and where in it. Each cell is split into two
        // triangles on its diagonal from the top-right to the bottom-left corner.
        constexpr double cells = meshCells;
        const double gx = (world.x - tileX) * cells;
        const double gy = (world.y - tileY) * cells;
        const double fx = gx - std::min(std::floor(gx), cells - 1);
        const double fy = gy - std::min(std::floor(gy), cells - 1);
        // The DEM's height at a corner of the cell, as the mesh vertex there has it
        const double cellInDEM = std::exp2(static_cast<double>(dem->id.canonical.z) - level.z) / cells;
        const auto corner = [&](double x, double y) {
            return sampleGrid(*dem->grid, inDEM.x + (x - fx) * cellInDEM, inDEM.y + (y - fy) * cellInDEM);
        };
        const double tr = corner(1, 0);
        const double bl = corner(0, 1);
        if (fx + fy <= 1.0) {
            const double tl = corner(0, 0);
            return tl + (tr - tl) * fx + (bl - tl) * fy;
        }
        const double br = corner(1, 1);
        return br + (bl - br) * (1.0 - fx) + (tr - br) * (1.0 - fy);
    }
    return std::nullopt;
}

std::optional<double> TerrainElevationIndex::getElevation(const LatLng& latLng) const {
    if (const auto drawn = getMeshElevation(latLng)) {
        return *drawn * exaggeration;
    }
    Point<double> inTile;
    const Tile* tile = findTile(latLng, std::numeric_limits<uint8_t>::max(), inTile);
    if (!tile) {
        return std::nullopt;
    }
    return sampleGrid(*tile->grid, inTile.x, inTile.y) * exaggeration;
}

std::optional<LatLng> pickTerrainSurface(const TransformState& state,
                                         const ScreenCoordinate& pixel,
                                         const std::function<std::optional<double>(const LatLng&)>& elevationAt,
                                         double maxElevation,
                                         double minElevation) {
    // TransformState unprojects y-up screen points; queries and the platform views hand us y-down
    ScreenCoordinate flipped = pixel;
    flipped.y = state.getSize().height - pixel.y;
    // The lowest the surface can be: sea level, or the lowest terrain where it goes below it
    const double bottom = std::min(0.0, minElevation);
    const auto camera = state.getFreeCameraOptions().getLocation();
    if (!camera || camera->altitude <= bottom) {
        return std::nullopt;
    }
    // Terrain height (exaggerated metres, the projection's z unit) where the ray crosses the
    // horizontal plane at `planeHeight`
    const auto surfaceHeightAt = [&](double planeHeight, LatLng& out) {
        out = state.screenCoordinateToLatLng(flipped, planeHeight);
        return elevationAt(out).value_or(0.0);
    };
    constexpr int steps = 64;
    // Nothing is higher than the highest terrain, so start just above it, unless the camera is
    // lower. A camera below sea level (close over a depression) starts just under itself.
    const double belowCamera = camera->altitude > 0.0 ? camera->altitude * 0.999
                                                      : camera->altitude - 0.001 * (camera->altitude - bottom);
    const double top = std::min(belowCamera, maxElevation + 1.0);
    if (top <= bottom) {
        return std::nullopt; // no terrain under the camera's height
    }
    double above = top; // last plane height known to be above the surface
    LatLng probe;
    if (surfaceHeightAt(above, probe) >= above) {
        return std::nullopt; // camera inside the terrain
    }
    // Marches the plane from `from` down to `to` and bisects the first crossing
    const auto march = [&](double from, double to) -> std::optional<LatLng> {
        for (int i = 1; i <= steps; ++i) {
            const double h = to + (from - to) * (1.0 - static_cast<double>(i) / steps);
            if (surfaceHeightAt(h, probe) < h) {
                above = h;
                continue;
            }
            // Crossed between `above` and `h`: bisect onto the surface
            double below = h;
            for (int j = 0; j < 8; ++j) {
                const double mid = 0.5 * (above + below);
                if (surfaceHeightAt(mid, probe) < mid) {
                    above = mid;
                } else {
                    below = mid;
                }
            }
            return state.screenCoordinateToLatLng(flipped, 0.5 * (above + below), LatLng::Wrapped);
        }
        return std::nullopt;
    };
    if (top > 0.0) {
        if (const auto surface = march(top, 0.0)) {
            return surface;
        }
    }
    if (bottom < 0.0) {
        // The ray reached sea level over ground below it: go on down to the lowest terrain
        return march(std::min(top, 0.0), bottom);
    }
    return std::nullopt;
}

} // namespace mln
