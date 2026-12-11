#pragma once

#include <mln/map/transform_state.hpp>
#include <mln/tile/tile_id.hpp>
#include <mln/style/types.hpp>
#include <mln/util/geometry.hpp>
#include <mln/util/range.hpp>

#include <array>
#include <vector>
#include <memory>
#include <numbers>
#include <optional>
#include <set>

namespace mln {

class LatLngBounds;

namespace util {

// Helper class to stream tile-cover results per row
class TileCover {
public:
    TileCover(const LatLngBounds&, uint8_t z);
    // When project == true, projects the geometry points to tile coordinates
    TileCover(const Geometry<double>&, uint8_t z, bool project = true);
    ~TileCover();

    std::optional<UnwrappedTileID> next();
    bool hasNext();

private:
    class Impl;
    std::unique_ptr<Impl> impl;
};

/// Supplies the elevation range of a tile, so that the tile cover can test terrain
/// against the view frustum instead of the flat ground plane. Terrain rising towards
/// the camera occupies screen space that its flat footprint does not, so without this
/// a tile whose relief is in view is judged off-screen and never requested - which
/// leaves the terrain mesh with nothing to drape. Implemented over the DEM source's
/// loaded tiles; see maplibre-gl-js CoveringTilesOptions::terrain, which this mirrors.
class TileElevationProvider {
public:
    virtual ~TileElevationProvider() = default;

    /// The lowest and highest elevation within the tile, in meters, or nullopt when
    /// no DEM covering the tile is loaded (the caller then falls back to flat).
    virtual std::optional<Range<double>> getTileElevationRange(const CanonicalTileID&) const = 0;
};

struct TileCoverParameters {
    TransformState transformState;
    double tileLodMinRadius = 3;
    double tileLodScale = 1;
    double tileLodPitchThreshold = (60.0 / 180.0) * std::numbers::pi;
    TileLodMode tileLodMode = TileLodMode::Default;
    /// Round the per-tile zoom rather than flooring it, as `coveringZoomLevel` does for the
    /// nominal zoom. GL JS carries the same distinction as `roundZoom`, set by raster and
    /// video sources. Only `TileLodMode::Adaptive` chooses a zoom per tile, so only it reads
    /// this.
    bool roundZoom = false;
    /// Cover no more than this many tiles: the ones whose centers lie nearest `tileLimitOrigin`,
    /// which come back in that order. The cover is walked nearest first and stops at the limit,
    /// so its cost follows the limit and not the size of the view: a source whose minzoom is
    /// deeper than the far field's zoom would otherwise enumerate (and sort) every tile out to the
    /// horizon at a steep pitch, a couple of hundred thousand of them, to keep a few hundred.
    /// 0 means no limit.
    size_t tileLimit = 0;
    /// Where `tileLimit` measures from (normalized web-mercator).
    std::array<double, 2> tileLimitOrigin{{0.0, 0.0}};
    /// Optional; when null the cover is computed against the flat ground plane, as
    /// it was before terrain support.
    const TileElevationProvider* elevationProvider = nullptr;
    /// Normalized web-mercator point the default (non-adaptive) level of detail measures its
    /// distance from, in place of the map centre: tiles within `tileLodMinRadius` of it get the
    /// finest zoom, and the zoom drops with distance from it. Unset (the default) measures from
    /// the map centre. Only read once the pitch passes `tileLodPitchThreshold`.
    std::optional<std::array<double, 2>> tileLodOrigin = std::nullopt;
    /// Leave out the ground whose level of detail is more than this many zooms below the zoom
    /// range's minimum, where the cover otherwise goes down to that minimum: a source that starts
    /// at zoom 10 is not shown on a map at zoom 7, and ground that far away is at zoom 7. Unset
    /// (the default) covers all the ground in view. Only read where the cover varies its zoom:
    /// past `tileLodPitchThreshold`, or at any pitch with `TileLodMode::Adaptive`.
    std::optional<uint8_t> minZoomReach = std::nullopt;
    /// The zoom the source's tiles are asked for at the map center, before rounding and before the
    /// zoom range's clamp: the view's zoom plus log2(512 / the source's tile size). GL JS's
    /// `requestedCenterZoom`. The zoom the cover is given cannot stand in for it: a rounded zoom
    /// reads one too fine from half way between zooms, and a tile size that is not a power of two
    /// does not land on a whole zoom. Only `TileLodMode::Adaptive` reads it.
    std::optional<double> requestedCenterZoom = std::nullopt;
};

int32_t coveringZoomLevel(double z, style::SourceType type, uint16_t tileSize) noexcept;

std::vector<OverscaledTileID> tileCover(const TileCoverParameters& state,
                                        uint8_t z,
                                        const Range<uint8_t> zoomRange,
                                        const std::optional<uint8_t>& overscaledZ = std::nullopt);

/// Keep only the tiles whose (elevation-aware) bounds intersect the view frustum.
/// The terrain mesh is built by subdividing the DEM source's render tiles, which
/// include large low-zoom ancestors when the DEM is sparse; most of such a tile's
/// area is off-screen, and meshing it creates drape targets no on-screen source
/// covers - so they render empty. Culling the mesh set to the frustum drops that
/// off-screen area. Uses params.elevationProvider the same way tileCover does.
std::set<UnwrappedTileID> frustumCull(const TileCoverParameters& state, const std::set<UnwrappedTileID>& tiles);

/// Keep the `maxTiles` tiles whose centres lie nearest `origin` (normalized web-mercator; pass
/// the ground under the camera to keep those nearest the camera), nearest first; all of them
/// when there are no more than that or `maxTiles` is 0. The kept tiles are in this order, not
/// the order tileCover returned them in. Ties go by tile ID, so the same view keeps the same
/// tiles from one call to the next.
void keepNearestTiles(std::vector<OverscaledTileID>& tiles, size_t maxTiles, const std::array<double, 2>& origin);
std::vector<UnwrappedTileID> tileCover(const LatLngBounds&, uint8_t z);
std::vector<UnwrappedTileID> tileCover(const Geometry<double>&, uint8_t z);

// Compute only the count of tiles needed for tileCover
uint64_t tileCount(const LatLngBounds&, uint8_t z) noexcept;
uint64_t tileCount(const Geometry<double>&, uint8_t z);

} // namespace util
} // namespace mln
