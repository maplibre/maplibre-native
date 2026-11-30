#include <mln/renderer/tile_warming.hpp>

#include <mln/util/constants.hpp>
#include <mln/util/geo.hpp>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <numbers>
#include <sstream>
#include <string>

namespace mln {

namespace {

TileWarmingOptions optionsFromEnvironment() {
    TileWarmingOptions options;
    const char* value = std::getenv("MLN_TILE_WARMING");
    if (!value || !*value || std::string(value) == "off" || std::string(value) == "0") {
        return options;
    }
    options.enabled = true;
    std::stringstream list(value);
    std::string item;
    while (std::getline(list, item, ',')) {
        const auto equals = item.find('=');
        if (equals == std::string::npos) continue;
        const std::string key = item.substr(0, equals);
        const double number = std::atof(item.c_str() + equals + 1);
        if (key == "lookahead") options.lookAheadSeconds = number;
        if (key == "inflight") options.maxInFlight = static_cast<std::size_t>(std::max(0.0, number));
        if (key == "maxpitch") options.maxPitchDegrees = number;
        if (key == "handover") options.handOverSeconds = number;
        if (key == "vector") options.vectorSources = number != 0;
        if (key == "holdback") options.holdBackLeaving = number != 0;
    }
    return options;
}

// Rates settle over about this long, so one uneven frame does not swing the prediction.
constexpr double smoothingSeconds = 0.15;
// Frames further apart than this are not one motion.
constexpr double longestFrameSeconds = 0.5;

double wrapAngle(double radians) {
    while (radians > std::numbers::pi) radians -= 2.0 * std::numbers::pi;
    while (radians < -std::numbers::pi) radians += 2.0 * std::numbers::pi;
    return radians;
}

// Pixels the view's centre moves for this change of position, at the view's scale
double pixels(const TransformState& state, double latitude, double dLatitude, double dLongitude) {
    const double worldSize = util::tileSize_D * state.getScale();
    const double dx = dLongitude / 360.0 * worldSize;
    // d(mercator y)/d(latitude) = 1 / cos(latitude), per radian
    const double cosLatitude = std::max(0.05, std::cos(latitude * std::numbers::pi / 180.0));
    const double dy = dLatitude / 360.0 * worldSize / cosLatitude;
    return std::hypot(dx, dy);
}

} // namespace

TileWarmingStats& tileWarmingStats() {
    static TileWarmingStats stats;
    return stats;
}

TileWarmingOptions& tileWarmingOptions() {
    static TileWarmingOptions options = optionsFromEnvironment();
    return options;
}

std::optional<TransformState> CameraPredictor::predict(const TransformState& state,
                                                       const TimePoint now,
                                                       const double seconds) {
    const LatLng centre = state.getLatLng();
    const Sample sample{.time = now,
                        .latitude = centre.latitude(),
                        .longitude = centre.longitude(),
                        .zoom = state.getZoom(),
                        .bearing = state.getBearing(),
                        .pitch = state.getPitch()};
    const bool hadMotion = last.has_value();
    jump = false;
    const auto forget = [&] {
        jump = hadMotion;
        last = sample;
        latitudeRate = longitudeRate = zoomRate = bearingRate = pitchRate = 0;
        return std::nullopt;
    };
    if (!last) return forget();

    const double dt = std::chrono::duration<double>(now - last->time).count();
    if (dt <= 0.0) return std::nullopt;
    if (dt > longestFrameSeconds) return forget();

    const double dLatitude = sample.latitude - last->latitude;
    const double dLongitude = sample.longitude - last->longitude;
    const double dZoom = sample.zoom - last->zoom;
    const double dBearing = wrapAngle(sample.bearing - last->bearing);
    const double dPitch = sample.pitch - last->pitch;

    // A jump is not a motion to carry forward.
    const Size size = state.getSize();
    const double viewPixels = std::max(size.width, size.height);
    if (pixels(state, sample.latitude, dLatitude, dLongitude) > viewPixels || std::abs(dZoom) > 1.0 ||
        std::abs(dBearing) > std::numbers::pi / 4.0) {
        return forget();
    }

    const double weight = 1.0 - std::exp(-dt / smoothingSeconds);
    const auto smooth = [&](double& rate, double step) {
        rate += weight * (step / dt - rate);
    };
    smooth(latitudeRate, dLatitude);
    smooth(longitudeRate, dLongitude);
    smooth(zoomRate, dZoom);
    smooth(bearingRate, dBearing);
    smooth(pitchRate, dPitch);
    last = sample;

    double aheadLatitude = latitudeRate * seconds;
    double aheadLongitude = longitudeRate * seconds;
    const double aheadZoom = std::clamp(zoomRate * seconds, -1.0, 1.0);
    const double aheadBearing = std::clamp(bearingRate * seconds, -std::numbers::pi / 4.0, std::numbers::pi / 4.0);
    const double aheadPitch = std::clamp(pitchRate * seconds, -std::numbers::pi / 12.0, std::numbers::pi / 12.0);

    // No further than one view away: past that the tiles in between are passed over, not seen.
    double aheadPixels = pixels(state, sample.latitude, aheadLatitude, aheadLongitude);
    if (aheadPixels > viewPixels) {
        aheadLatitude *= viewPixels / aheadPixels;
        aheadLongitude *= viewPixels / aheadPixels;
        aheadPixels = viewPixels;
    }

    // Still: nothing new is about to come into view.
    constexpr double stillPixels = 24.0;
    constexpr double stillAngle = 1.5 * std::numbers::pi / 180.0;
    if (aheadPixels < stillPixels && std::abs(aheadZoom) < 0.05 && std::abs(aheadBearing) < stillAngle &&
        std::abs(aheadPitch) < stillAngle) {
        return std::nullopt;
    }

    TransformState ahead = state;
    ahead.setLatLngZoom(LatLng{std::clamp(sample.latitude + aheadLatitude, -util::LATITUDE_MAX, util::LATITUDE_MAX),
                               sample.longitude + aheadLongitude},
                        std::clamp(sample.zoom + aheadZoom, state.getMinZoom(), state.getMaxZoom()));
    ahead.setBearing(sample.bearing + aheadBearing);
    ahead.setPitch(std::clamp(sample.pitch + aheadPitch, state.getMinPitch(), state.getMaxPitch()));
    return ahead;
}

} // namespace mln
