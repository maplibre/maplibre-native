#pragma once

#include <mln/tile/tile_id.hpp>
#include <mln/util/geo.hpp>
#include <mln/util/geometry.hpp>

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace mln {

class DEMData;
class TransformState;

/// A read-only copy of the terrain heights the renderer has loaded, for the map side.
///
/// Only the render side holds the DEM, and on platforms where the map and the renderer run on
/// different threads (Android) asking it for a height means waiting on the render thread. The
/// renderer instead hands the map one of these whenever its set of DEM tiles changes, and
/// the map answers height questions from it straight away. It owns its data: the renderer's
/// DEMData lives in a bucket that is destroyed when its tile is evicted.
class TerrainElevationIndex {
public:
    /// One DEM tile's heights in metres (DEMData::getElevation), `dim + 2` square including the
    /// border texel on every side, which bilinear sampling between pixel centres reads within half
    /// a pixel of the tile's edge. `get` takes DEM pixel coordinates, -1 to `dim`.
    struct Grid {
        explicit Grid(const DEMData&);

        int32_t dim;
        std::vector<float> heights;
        /// Highest of `heights`, unexaggerated
        float maxHeight = 0.0f;
        /// Lowest of `heights`, unexaggerated
        float minHeight = 0.0f;

        float get(int32_t x, int32_t y) const {
            return heights[static_cast<size_t>(y + 1) * (dim + 2) + static_cast<size_t>(x + 1)];
        }
    };

    struct Tile {
        UnwrappedTileID id;
        std::shared_ptr<const Grid> grid;
    };

    /// Cells a side of the terrain mesh drawn for every mesh tile (RenderTerrain::MESH_SIZE)
    static constexpr int32_t meshCells = 128;

    /// `meshTiles`: the tiles the terrain mesh is drawn for, whose ground getElevation answers.
    TerrainElevationIndex(std::vector<Tile> tiles, float exaggeration, std::vector<UnwrappedTileID> meshTiles = {});
    // The zoom levels point into `tiles`
    TerrainElevationIndex(const TerrainElevationIndex&) = delete;
    TerrainElevationIndex& operator=(const TerrainElevationIndex&) = delete;

    /// Exaggerated terrain height in metres at `latLng`: the height of the ground the terrain mesh
    /// draws there, where a mesh tile covers it. The mesh has a vertex at the corners of its cells,
    /// with the height of the DEM there, and is linear between them, so it can stand meters off the
    /// DEM between its vertices, and a camera set on the DEM's height can be under the drawn ground.
    /// Elsewhere, sampled from the deepest DEM tile that covers it, as
    /// RenderTerrain::getElevationForLatLng. Nullopt where no DEM tile is loaded.
    std::optional<double> getElevation(const LatLng& latLng) const;

    /// Exaggerated height on the terrain mesh. Empty where the mesh or its DEM is absent.
    std::optional<double> getMeshElevation(const LatLng& latLng) const;

    /// Whether a foreground ridge fully hides the projected anchor, using the terrain circle depth bias.
    bool isAnchorOccluded(const TransformState&, const LatLng& anchor, double anchorHeight) const;

    float getExaggeration() const { return exaggeration; }
    /// Exaggerated height in metres of the highest point in any of the tiles; where the terrain
    /// pick can start its march (pickTerrainSurface).
    double getMaxElevation() const { return maxElevation; }
    /// Exaggerated height in metres of the lowest point of the DEM tiles the terrain mesh draws from
    /// (each mesh tile's own, or the ancestor it reads); nullopt without a mesh tile on one. Below sea
    /// level, the far plane has to reach down to it (TransformState::setLowestGround).
    std::optional<double> getLowestDrawnElevation() const { return lowestDrawnElevation; }
    const std::vector<Tile>& getTiles() const { return tiles; }
    const std::vector<UnwrappedTileID>& getMeshTiles() const { return meshTiles; }

private:
    struct Level {
        uint8_t z;
        /// Keyed by (unwrapped x, y) packed into 64 bits
        std::unordered_map<uint64_t, const Tile*> tiles;
    };
    struct MeshLevel {
        uint8_t z;
        std::unordered_set<uint64_t> tiles;
    };

    /// The deepest tile no deeper than `maxZoom` that covers `latLng`, and the location in its
    /// tile units (0 to 1 across it)
    const Tile* findTile(const LatLng& latLng, uint8_t maxZoom, Point<double>& inTile) const;

    static uint64_t key(int64_t x, int64_t y) {
        return (static_cast<uint64_t>(static_cast<uint32_t>(x)) << 32) | static_cast<uint32_t>(y);
    }

    std::vector<Tile> tiles;
    /// Deepest zoom first, so the first hit is the finest data
    std::vector<Level> levels;
    std::vector<UnwrappedTileID> meshTiles;
    std::vector<MeshLevel> meshLevels;
    float exaggeration;
    double maxElevation = 0.0;
    std::optional<double> lowestDrawnElevation;
};

/// Coordinate of the terrain surface under a screen pixel (y-down view pixels, as rendered-feature
/// queries use), given the terrain height at a coordinate. The pixel's view ray is marched down from
/// just above `maxElevation` (or from just below the camera, if that is lower) to sea level, sampling
/// the height at each candidate plane, and the first crossing (the nearest surface, so a ridge in
/// front wins) is bisected; a coordinate without a height counts as sea level. Starting at the
/// highest terrain spreads the march's steps over the heights the surface can be at, so a thin ridge
/// is not stepped over at a grazing angle. Inverse of Map::pixelForLatLng(latLng, elevation).
/// nullopt without a camera altitude, when the camera is inside the terrain, or when the ray never
/// meets the surface above sea level. Shared by RenderTerrain::pickLatLng and the map side's
/// TerrainElevationIndex.
std::optional<LatLng> pickTerrainSurface(const TransformState& state,
                                         const ScreenCoordinate& pixel,
                                         const std::function<std::optional<double>(const LatLng&)>& elevationAt,
                                         double maxElevation);

} // namespace mln
