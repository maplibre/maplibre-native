#pragma once

#include <mln/map/transform_state.hpp>
#include <mln/tile/tile_id.hpp>
#include <mln/util/chrono.hpp>

#include <array>
#include <cstddef>
#include <memory>
#include <optional>
#include <vector>

namespace mln {

/// Proof of concept: fetching, ahead of the view, the tiles the camera's own motion is about to
/// bring into it. A tile fetched ahead is not decoded or held: its response goes to the file
/// source's cache, and the view's tile reads it from there when the camera arrives.
///
/// Read once from the MLN_TILE_WARMING environment variable, a comma-separated list such as
/// "lookahead=1.0,inflight=4,maxpitch=75,handover=2,vector=0"; unset or "off" leaves it disabled.
/// A test sets the fields directly.
struct TileWarmingOptions {
    bool enabled = false;
    /// How far ahead of the camera, in seconds of its present motion, tiles are asked for.
    double lookAheadSeconds = 0.0;
    /// The most requests ahead of the view on their way at once, over every source. Fewer are
    /// made while the view's own tiles are loading: see TilePyramid::updateWarming.
    std::size_t maxInFlight = 12;
    /// Above this pitch nothing is asked for ahead.
    double maxPitchDegrees = 90.0;
    /// A tile that comes into view while its request ahead is still on its way waits for that
    /// request this long before it asks again for itself. 0 = it asks for itself at once.
    double handOverSeconds = 2.0;
    /// Vector sources too; off, only raster and elevation sources.
    bool vectorSources = false;
    /// 0 for lookAheadSeconds = as long as a request ahead has lately taken, and a little more.
    static constexpr double shortestLookAhead = 0.6;
    static constexpr double longestLookAhead = 2.5;
    /// While the camera moves, a tile that has just come into view and will be out of it again
    /// by the time the camera is where it is heading is not asked for.
    bool holdBackLeaving = false;
};

TileWarmingOptions& tileWarmingOptions();

/// For measurements: how long the tiles of the view were missing under terrain, summed over
/// tiles, for raster sources [0], the terrain's elevation source [1] and every other source [2].
struct TileWarmingStats {
    bool enabled = false;
    std::array<double, 3> missingTileSeconds{{0.0, 0.0, 0.0}};
    /// The same over only the twelve tiles nearest the camera
    std::array<double, 3> missingNearTileSeconds{{0.0, 0.0, 0.0}};
    /// Requests ahead of the view: made, answered, let go because the camera turned away or
    /// jumped, let go because a tile of the view had waited on one long enough, and tiles
    /// fetched ahead that the view then came to.
    std::size_t aheadMade = 0;
    std::size_t aheadAnswered = 0;
    std::size_t aheadLetGo = 0;
    std::size_t aheadWaitedOut = 0;
    std::size_t aheadUsed = 0;
};

TileWarmingStats& tileWarmingStats();

/// What the sources share
struct TileWarmingShared {
    /// Requests ahead of the view on their way, over every source
    std::size_t inFlight = 0;
    /// How long a request ahead has lately taken
    double roundTripSeconds = 0.5;
    /// Tiles of the view that are waiting for their data, over every source
    std::size_t viewPending = 0;
};

/// For measurements in an app: with the MLN_TILE_WARMING_LOG environment variable set to a file
/// path, TileWarmingStats are kept and a line of them is added to that file once a second.
void logTileWarmingStats(const TileWarmingShared&);

/// One frame's worth of TileWarmingOptions for the sources.
struct TileWarmingFrame {
    /// Where the camera is expected to be; empty when it is still, or the pitch is over the limit.
    std::optional<TransformState> state;
    /// RenderTerrain::meshTileCapOrigin of `state`.
    std::array<double, 2> origin{{0.0, 0.0}};
    /// For the terrain's DEM source: the mesh cover of `state` (TileParameters::meshTiles).
    std::shared_ptr<const std::vector<UnwrappedTileID>> meshTiles;
    std::shared_ptr<TileWarmingShared> shared;
    /// The camera jumped: what was asked for ahead of where it was is let go.
    bool jumped = false;
    TimePoint now;
};

/// Where the camera will be a moment from now if it keeps moving as it has over the last few
/// frames: its centre, zoom, bearing and pitch, each carried forward at its smoothed rate.
class CameraPredictor {
public:
    /// Empty while the camera is still, right after a jump, and after a gap between frames.
    std::optional<TransformState> predict(const TransformState&, TimePoint now, double seconds);
    /// The last call found the camera somewhere its motion had not been taking it.
    bool jumped() const { return jump; }

private:
    struct Sample {
        TimePoint time;
        double latitude = 0;
        double longitude = 0;
        double zoom = 0;
        double bearing = 0;
        double pitch = 0;
    };
    std::optional<Sample> last;
    bool jump = false;
    // Per second
    double latitudeRate = 0;
    double longitudeRate = 0;
    double zoomRate = 0;
    double bearingRate = 0;
    double pitchRate = 0;
};

} // namespace mln
