#include <mln/util/tile_cover.hpp>
#include <mln/util/geo.hpp>
#include <mln/map/transform.hpp>
#include <mln/math/angles.hpp>
#include <mln/util/projection.hpp>
#include <mln/util/mat4.hpp>
#include <mln/util/interpolate.hpp>

#include <array>
#include <cmath>
#include <set>
#include <string>

#include <algorithm>
#include <map>
#include <cstdlib> /* srand, rand */
#include <ctime>   /* time */
#include <gtest/gtest.h>

using namespace mln;

const Range<uint8_t> zoomRange(0, 14);

TEST(TileCover, Empty) {
    EXPECT_EQ((std::vector<UnwrappedTileID>{}), util::tileCover(LatLngBounds::empty(), 0));
}

TEST(TileCover, Arctic) {
    EXPECT_EQ((std::vector<UnwrappedTileID>{}), util::tileCover(LatLngBounds::hull({86, -180}, {90, 180}), 0));
}

TEST(TileCover, Antarctic) {
    EXPECT_EQ((std::vector<UnwrappedTileID>{}), util::tileCover(LatLngBounds::hull({-86, -180}, {-90, 180}), 0));
}

TEST(TileCover, WorldZ0) {
    EXPECT_EQ((std::vector<UnwrappedTileID>{
                  {0, 0, 0},
              }),
              util::tileCover(LatLngBounds::world(), 0));
}

TEST(TileCover, Pitch) {
    Transform transform;
    transform.resize({512, 512});
    // slightly offset center so that tile order is better defined

    transform.jumpTo(CameraOptions()
                         .withCenter(LatLng{
                             0.1,
                             -0.1,
                         })
                         .withZoom(2.0)
                         .withBearing(5.0)
                         .withPitch(40.0));

    EXPECT_EQ((std::vector<OverscaledTileID>{{2, 1, 1}, {2, 2, 1}, {2, 1, 2}, {2, 2, 2}}),
              util::tileCover({transform.getState()}, 2, zoomRange));

    util::TileCoverParameters params{transform.getState()};
    params.tileLodMode = TileLodMode::Distance;
    EXPECT_EQ((std::vector<OverscaledTileID>{{2, 1, 2}, {2, 2, 2}, {2, 1, 1}, {2, 2, 1}}),
              util::tileCover(params, 2, zoomRange));
}

TEST(TileCover, PitchIssue15442) {
    Transform transform;
    transform.resize({412, 691});

    transform.jumpTo(CameraOptions()
                         .withCenter(LatLng{
                             59.116898740996106,
                             91.565660781803615,
                         })
                         .withZoom(2.0551126748417214)
                         .withBearing(util::rad2deg(0.74963938256567264))
                         .withPitch(util::rad2deg(1.0471975511965976)));

    EXPECT_EQ((std::vector<OverscaledTileID>{
                  {2, 3, 1}, {2, 2, 1}, {2, 3, 0}, {2, 2, 0}, {2, 1, {2, 0, 0}}, {2, 1, {2, 1, 0}}}),
              util::tileCover({transform.getState()}, 2, zoomRange));

    util::TileCoverParameters params{transform.getState()};
    params.tileLodMode = TileLodMode::Distance;
    EXPECT_EQ((std::vector<OverscaledTileID>{
                  {2, 2, 1}, {2, 3, 1}, {2, 2, 0}, {2, 3, 0}, {2, 1, {2, 0, 0}}, {2, 1, {2, 1, 0}}}),
              util::tileCover(params, 2, zoomRange));
}

TEST(TileCover, HighPitch) {
    Transform transform;
    transform.resize({512, 512});
    // slightly offset center so that tile order is better defined

    transform.jumpTo(CameraOptions()
                         .withCenter(LatLng{
                             0.1,
                             -0.1,
                         })
                         .withZoom(2.0)
                         .withBearing(5.0)
                         .withPitch(60.0));

    util::TileCoverParameters params{transform.getState()};
    params.tileLodPitchThreshold = 0.0;
    params.tileLodMinRadius = 1.0;
    EXPECT_EQ(
        (std::vector<OverscaledTileID>{{2, 1, 1}, {2, 2, 1}, {2, 1, 2}, {2, 2, 2}, {2, 1, 0}, {2, 2, 0}, {2, 3, 0}}),
        util::tileCover(params, 2, zoomRange));
    params.tileLodMode = TileLodMode::Distance;
    EXPECT_EQ((std::vector<OverscaledTileID>{{2, 1, 1},
                                             {2, 2, 1},
                                             {3, 3, 4},
                                             {3, 3, 5},
                                             {2, 1, 0},
                                             {2, 2, 0},
                                             {3, 4, 4},
                                             {2, 3, 0},
                                             {3, 4, 5},
                                             {3, 5, 4}}),
              util::tileCover(params, 2, zoomRange));
}

TEST(TileCover, PitchOverAllowedByContentInsets) {
    Transform transform;
    transform.resize({512, 512});

    transform.jumpTo(CameraOptions()
                         .withCenter(LatLng{0.1, -0.1})
                         .withPadding(EdgeInsets{376, 0, 0, 0})
                         .withZoom(8.0)
                         .withBearing(45.0)
                         .withPitch(60.0));
    // Top padding of 376 leads to capped pitch. See Transform::getMaxPitchForEdgeInsets.
    EXPECT_LE(transform.getPitch() + 0.001, util::deg2rad(60));

    EXPECT_EQ((std::vector<OverscaledTileID>{{3, 4, 3}, {3, 3, 3}, {3, 4, 4}, {3, 3, 4}}),
              util::tileCover({transform.getState()}, 3, zoomRange));

    util::TileCoverParameters params{transform.getState()};
    params.tileLodMode = TileLodMode::Distance;
    EXPECT_EQ((std::vector<OverscaledTileID>{{3, 3, 4}, {3, 3, 3}, {3, 4, 4}, {3, 4, 3}}),
              util::tileCover(params, 3, zoomRange));
}

TEST(TileCover, PitchWithLargerResultSet) {
    Transform transform;
    transform.resize({1024, 768});

    // The values used here triggered the regression with left and right edge
    // selection in tile_cover.cpp scanSpans.
    transform.jumpTo(CameraOptions()
                         .withCenter(LatLng{0.1, -0.1})
                         .withPadding(EdgeInsets{400, 0, 0, 0})
                         .withZoom(5)
                         .withBearing(-142.2630000003529176)
                         .withPitch(60.0));

    auto cover = util::tileCover({.transformState = transform.getState()}, 5, zoomRange);
    // Returned vector has above 100 elements, we check first 16 as there is a
    // plan to return lower LOD for distant tiles.
    EXPECT_EQ((std::vector<OverscaledTileID>{{5, 15, 16},
                                             {5, 15, 17},
                                             {5, 14, 16},
                                             {5, 16, 16},
                                             {5, 15, 15},
                                             {5, 14, 17},
                                             {5, 16, 17},
                                             {5, 14, 15},
                                             {5, 16, 15},
                                             {5, 15, 18},
                                             {5, 13, 16},
                                             {5, 14, 18},
                                             {5, 16, 18},
                                             {5, 13, 17},
                                             {5, 13, 18},
                                             {5, 15, 19}}),
              (std::vector<OverscaledTileID>{cover.begin(), cover.begin() + 16}));
}

namespace {

// What a tile limit has to return: the `limit` tiles of a whole cover whose centers lie nearest
// `origin` (web-mercator, world copies one apart), nearest first, ties in tile ID order.
std::vector<OverscaledTileID> nearestTiles(std::vector<OverscaledTileID> tiles,
                                           size_t limit,
                                           const std::array<double, 2>& origin) {
    const auto distance = [&](const OverscaledTileID& id) {
        const double scale = static_cast<double>(1u << id.canonical.z);
        const double dx = (static_cast<double>(id.canonical.x) + 0.5) / scale + id.wrap - origin[0];
        const double dy = (static_cast<double>(id.canonical.y) + 0.5) / scale - origin[1];
        return dx * dx + dy * dy;
    };
    std::sort(tiles.begin(), tiles.end(), [&](const OverscaledTileID& a, const OverscaledTileID& b) {
        const double da = distance(a);
        const double db = distance(b);
        return da != db ? da < db : a < b;
    });
    if (tiles.size() > limit) tiles.erase(tiles.begin() + static_cast<std::ptrdiff_t>(limit), tiles.end());
    return tiles;
}

// Answers no height, and counts how many times it is asked: one question per node the cover reads.
struct CountingElevation : util::TileElevationProvider {
    std::optional<Range<double>> getTileElevationRange(const CanonicalTileID&) const override {
        ++asked;
        return std::nullopt;
    }
    mutable size_t asked = 0;
};

} // namespace

// A source whose minzoom is as deep as the view's zoom is covered at that zoom out to the horizon:
// at a steep pitch, a couple of hundred thousand tiles, of which a caller may want a few hundred.
// With a tile limit the cover is walked nearest first and stops once it has them, so it reads the
// nodes near the origin and no more, and what it returns is the nearest tiles of the whole cover.
TEST(TileCover, TileLimitReturnsTheNearestTilesWithoutWalkingTheWholeView) {
    Transform transform;
    transform.resize({390, 844});
    transform.setMaxPitch(85.0);
    transform.jumpTo(
        CameraOptions().withCenter(LatLng{38.692, -120.095}).withZoom(12.0).withBearing(30.0).withPitch(80.0));

    constexpr uint8_t z = 14; // the source's minzoom, deeper than the view's zoom
    constexpr size_t limit = 40;
    const Range<uint8_t> deep{z, z};
    const CountingElevation counter;
    util::TileCoverParameters params{.transformState = transform.getState(), .elevationProvider = &counter};

    const auto whole = util::tileCover(params, z, deep);
    ASSERT_GT(whole.size(), 1000 * limit)
        << "a steep view covers well over a hundred thousand tiles at the source's minzoom";
    const size_t askedForWhole = counter.asked;
    counter.asked = 0;

    // A point a little off the camera's own, so the order is not the cover's order.
    const Point<double> projected = Projection::project(LatLng{38.70, -120.10}, 0);
    const std::array<double, 2> origin{{projected.x, projected.y}};
    const auto expected = nearestTiles(whole, limit, origin);
    ASSERT_EQ(expected.size(), limit);

    params.tileLimit = limit;
    params.tileLimitOrigin = origin;
    const auto limited = util::tileCover(params, z, deep);
    EXPECT_EQ(expected, limited);

    // Nodes read: well under the whole view's, and a small multiple of the tiles kept.
    EXPECT_LT(counter.asked, askedForWhole / 10);
    EXPECT_LT(counter.asked, 60 * limit);
}

// The limit counts tiles of every zoom the cover mixes, in both level-of-detail modes, and a view
// with fewer tiles than the limit comes back whole, in the order the origin gives.
TEST(TileCover, TileLimitAcrossZoomsAndAboveTheCoverSize) {
    Transform transform;
    transform.resize({512, 512});
    transform.setMaxPitch(85.0);
    transform.jumpTo(CameraOptions().withCenter(LatLng{0.1, -0.1}).withZoom(8.0).withBearing(5.0).withPitch(80.0));
    constexpr uint8_t z = 8;
    const std::array<double, 2> origin{{0.5, 0.5}};

    for (const auto mode : {TileLodMode::Default, TileLodMode::Distance}) {
        util::TileCoverParameters params{transform.getState()};
        params.tileLodMode = mode;
        const auto whole = util::tileCover(params, z, zoomRange);
        ASSERT_GT(whole.size(), 8u);
        std::set<uint8_t> zooms;
        for (const auto& id : whole) zooms.insert(id.canonical.z);
        ASSERT_GT(zooms.size(), 1u) << "the cover mixes zooms";

        for (const size_t limit : {size_t{1}, size_t{5}, whole.size() - 1, whole.size(), whole.size() + 10}) {
            util::TileCoverParameters limited = params;
            limited.tileLimit = limit;
            limited.tileLimitOrigin = origin;
            const auto got = util::tileCover(limited, z, zoomRange);
            EXPECT_EQ(nearestTiles(whole, limit, origin), got) << "limit " << limit;
        }
    }
}

TEST(TileCover, WorldZ1) {
    EXPECT_EQ((std::vector<UnwrappedTileID>{
                  {1, 0, 0},
                  {1, 0, 1},
                  {1, 1, 0},
                  {1, 1, 1},
              }),
              util::tileCover(LatLngBounds::world(), 1));
}

TEST(TileCover, SingletonZ0) {
    EXPECT_EQ((std::vector<UnwrappedTileID>{}), util::tileCover(LatLngBounds::singleton({0, 0}), 0));
}

TEST(TileCover, SingletonZ1) {
    EXPECT_EQ((std::vector<UnwrappedTileID>{}), util::tileCover(LatLngBounds::singleton({0, 0}), 1));
}

TEST(TileCover, CoordinatesAreUnwrapped) {
    Transform transform;
    transform.resize({512, 512});
    transform.jumpTo(CameraOptions()
                         .withCenter(LatLng{
                             0.1,
                             -180.1,
                         })
                         .withZoom(1.0));

    EXPECT_EQ(
        (std::vector<OverscaledTileID>{{1, 0, {1, 1, 0}}, {1, 1, {1, 0, 0}}, {1, 0, {1, 1, 1}}, {1, 1, {1, 0, 1}}}),
        util::tileCover({transform.getState()}, 1, zoomRange));

    util::TileCoverParameters params{transform.getState()};
    params.tileLodMode = TileLodMode::Distance;
    EXPECT_EQ(
        (std::vector<OverscaledTileID>{{1, 0, {1, 1, 0}}, {1, 1, {1, 0, 0}}, {1, 0, {1, 1, 1}}, {1, 1, {1, 0, 1}}}),
        util::tileCover(params, 1, zoomRange));
}

TEST(TileCover, DifferentOverscaledZ) {
    Transform transform;
    transform.resize({512, 512});
    // slightly offset center so that tile order is better defined

    transform.jumpTo(CameraOptions()
                         .withCenter(LatLng{
                             0.1,
                             -0.1,
                         })
                         .withZoom(2.0));

    EXPECT_EQ(
        (std::vector<OverscaledTileID>{{3, 0, {2, 1, 1}}, {3, 0, {2, 2, 1}}, {3, 0, {2, 1, 2}}, {3, 0, {2, 2, 2}}}),
        util::tileCover({transform.getState()}, 2, zoomRange, 3));

    util::TileCoverParameters params{transform.getState()};
    params.tileLodMode = TileLodMode::Distance;
    EXPECT_EQ(
        (std::vector<OverscaledTileID>{{3, 0, {2, 1, 1}}, {3, 0, {2, 2, 1}}, {3, 0, {2, 1, 2}}, {3, 0, {2, 2, 2}}}),
        util::tileCover(params, 2, zoomRange, 3));
}

TEST(TileCover, DifferentOverscaledZWithPitch) {
    Transform transform;
    transform.resize({512, 512});
    transform.jumpTo(CameraOptions()
                         .withCenter(LatLng{
                             30.0,
                             -10.0,
                         })
                         .withZoom(3.5)
                         .withPitch(61));

    EXPECT_EQ((std::vector<OverscaledTileID>{{5, 0, {3, 3, 3}},
                                             {5, 0, {3, 4, 3}},
                                             {5, 0, {3, 3, 2}},
                                             {5, 0, {3, 4, 2}},
                                             {5, 0, {3, 3, 1}},
                                             {5, 0, {3, 4, 1}},
                                             {5, 0, {3, 2, 1}}}),
              util::tileCover({transform.getState()}, 3, zoomRange, 5));

    util::TileCoverParameters params{transform.getState()};
    params.tileLodMode = TileLodMode::Distance;
    EXPECT_EQ((std::vector<OverscaledTileID>{{5, 0, {3, 3, 3}},
                                             {5, 0, {3, 4, 3}},
                                             {5, 0, {3, 3, 2}},
                                             {5, 0, {3, 4, 2}},
                                             {5, 0, {3, 3, 1}},
                                             {5, 0, {3, 4, 1}},
                                             {5, 0, {3, 2, 1}}}),
              util::tileCover(params, 3, zoomRange, 5));
}

TEST(TileCover, DifferentOverscaledZWrapped) {
    Transform transform;
    transform.resize({512, 512});
    transform.jumpTo(CameraOptions()
                         .withCenter(LatLng{
                             0.1,
                             -180.1,
                         })
                         .withZoom(1.0));

    EXPECT_EQ(
        (std::vector<OverscaledTileID>{{2, 0, {1, 1, 0}}, {2, 1, {1, 0, 0}}, {2, 0, {1, 1, 1}}, {2, 1, {1, 0, 1}}}),
        util::tileCover({transform.getState()}, 1, zoomRange, 2));

    util::TileCoverParameters params{transform.getState()};
    params.tileLodMode = TileLodMode::Distance;
    EXPECT_EQ(
        (std::vector<OverscaledTileID>{{2, 0, {1, 1, 0}}, {2, 1, {1, 0, 0}}, {2, 0, {1, 1, 1}}, {2, 1, {1, 0, 1}}}),
        util::tileCover(params, 1, zoomRange, 2));
}

TEST(TileCover, FlippedY) {
    Transform transform;
    transform.resize({512, 512});
    transform.setViewportMode(ViewportMode::FlippedY);
    transform.jumpTo(CameraOptions()
                         .withCenter(LatLng{
                             0.2,
                             -0.1,
                         })
                         .withZoom(1.0));

    EXPECT_EQ((std::vector<OverscaledTileID>{{1, 0, 0}, {1, 1, 0}, {1, 0, 1}, {1, 1, 1}}),
              util::tileCover({transform.getState()}, 1, zoomRange));

    util::TileCoverParameters params{transform.getState()};
    params.tileLodMode = TileLodMode::Distance;
    EXPECT_EQ((std::vector<OverscaledTileID>{{1, 0, 0}, {1, 1, 0}, {1, 0, 1}, {1, 1, 1}}),
              util::tileCover(params, 1, zoomRange));
}

TEST(TileCover, FlippedYPitch) {
    Transform transform;
    transform.resize({512, 512});
    transform.setViewportMode(ViewportMode::FlippedY);
    transform.jumpTo(CameraOptions()
                         .withCenter(LatLng{
                             0.1,
                             -0.1,
                         })
                         .withZoom(2.0)
                         .withBearing(5.0)
                         .withPitch(40.0));

    EXPECT_EQ((std::vector<OverscaledTileID>{{2, 1, 1}, {2, 2, 1}, {2, 1, 2}, {2, 2, 2}}),
              util::tileCover({transform.getState()}, 2, zoomRange));

    util::TileCoverParameters params{transform.getState()};
    params.tileLodMode = TileLodMode::Distance;
    EXPECT_EQ((std::vector<OverscaledTileID>{{2, 1, 2}, {2, 2, 2}, {2, 1, 1}, {2, 2, 1}}),
              util::tileCover(params, 2, zoomRange));
}

TEST(TileCover, FlippedYHelsinki) {
    Transform transform;
    transform.resize({512, 512});
    transform.setViewportMode(ViewportMode::FlippedY);
    transform.jumpTo(CameraOptions()
                         .withCenter(LatLng{
                             60.167231,
                             24.942063,
                         })
                         .withZoom(11.447425));

    EXPECT_EQ((std::vector<OverscaledTileID>{{11, 1165, 592}, {11, 1166, 592}, {11, 1165, 593}, {11, 1166, 593}}),
              util::tileCover({transform.getState()}, 11, zoomRange));

    util::TileCoverParameters params{transform.getState()};
    params.tileLodMode = TileLodMode::Distance;
    EXPECT_EQ((std::vector<OverscaledTileID>{{11, 1165, 592}, {11, 1166, 592}, {11, 1165, 593}, {11, 1166, 593}}),
              util::tileCover(params, 11, zoomRange));
}

TEST(TileCoverStream, Arctic) {
    auto bounds = LatLngBounds::hull({84, -180}, {70, 180});
    auto zoom = 3;
    util::TileCover tc(bounds, zoom);
    auto results = util::tileCover(bounds, zoom);
    std::vector<UnwrappedTileID> t;
    while (tc.hasNext()) {
        t.push_back(*tc.next());
    };
    EXPECT_EQ(t.size(), results.size());
}

TEST(TileCoverStream, WorldZ1) {
    auto zoom = 1;
    util::TileCover tc(LatLngBounds::world(), zoom);
    std::vector<UnwrappedTileID> t;
    while (tc.hasNext()) {
        t.push_back(*tc.next());
    };
    EXPECT_EQ((std::vector<UnwrappedTileID>{
                  {1, 0, 0},
                  {1, 1, 0},
                  {1, 0, 1},
                  {1, 1, 1},
              }),
              t);
}

static const LatLngBounds sanFrancisco = LatLngBounds::hull({37.6609, -122.5744}, {37.8271, -122.3204});

TEST(TileCover, SanFranciscoZ0) {
    EXPECT_EQ((std::vector<UnwrappedTileID>{
                  {0, 0, 0},
              }),
              util::tileCover(sanFrancisco, 0));
}

TEST(TileCover, SanFranciscoZ10) {
    EXPECT_EQ((std::vector<UnwrappedTileID>{
                  {10, 163, 395},
                  {10, 163, 396},
                  {10, 164, 395},
                  {10, 164, 396},
              }),
              util::tileCover(sanFrancisco, 10));
}

static const LatLngBounds sanFranciscoWrapped = LatLngBounds::hull({37.6609, 238.5744}, {37.8271, 238.3204});

TEST(TileCover, SanFranciscoZ0Wrapped) {
    EXPECT_EQ((std::vector<UnwrappedTileID>{{0, 1, 0}}), util::tileCover(sanFranciscoWrapped, 0));
}

TEST(TileCover, GeomPoint) {
    auto point = Point<double>{-122.5744, 37.6609};

    EXPECT_EQ((std::vector<UnwrappedTileID>{{2, 0, 1}}), util::tileCover(point, 2));
}

TEST(TileCover, GeomMultiPoint) {
    auto points = MultiPoint<double>{{-122.5, 37.76}, {-122.4, 37.76}};

    EXPECT_EQ((std::vector<UnwrappedTileID>{{20, 167480, 405351}, {20, 167772, 405351}}), util::tileCover(points, 20));
}

TEST(TileCover, GeomLineZ10) {
    auto lineCover = util::tileCover(
        LineString<double>{{-121.49368286132812, 38.57903714667459}, {-122.4422836303711, 37.773157169570695}}, 10);
    EXPECT_EQ((std::vector<UnwrappedTileID>{{10, 166, 392},
                                            {10, 165, 393},
                                            {10, 166, 393},
                                            {10, 164, 394},
                                            {10, 165, 394},
                                            {10, 163, 395},
                                            {10, 164, 395}}),
              lineCover);
}

TEST(TileCover, GeomLineRegression11870) {
    auto lineCover = util::tileCover(
        LineString<double>{
            {-121.5063900000001, 40.470099999999945},
            {-121.5065300000001, 40.470369999999946},
            {-121.5065900000001, 40.470519999999944},
        },
        14);
    EXPECT_EQ((std::vector<UnwrappedTileID>{{14, 2662, 6174}}), lineCover);
}

TEST(TileCover, WrappedGeomLineZ10) {
    auto lineCover = util::tileCover(
        LineString<double>{{-179.93342914581299, 38.892101707724315}, {-180.02394485473633, 38.89203490311832}}, 10);
    EXPECT_EQ((std::vector<UnwrappedTileID>{{10, -1, 391}, {10, 0, 391}}), lineCover);

    lineCover = util::tileCover(
        LineString<double>{{179.93342914581299, 38.892101707724315}, {180.02394485473633, 38.89203490311832}}, 10);
    EXPECT_EQ((std::vector<UnwrappedTileID>{{10, 1023, 391}, {10, 1024, 391}}), lineCover);
}

TEST(TileCover, GeomMultiLineString) {
    auto geom = MultiLineString<double>{{{-122.5, 37.76}, {-122.4, 37.76}}, {{-122.5, 37.72}, {-122.4, 37.72}}};

    EXPECT_EQ((std::vector<UnwrappedTileID>{{14, 2616, 6333},
                                            {14, 2617, 6333},
                                            {14, 2618, 6333},
                                            {14, 2619, 6333},
                                            {14, 2620, 6333},
                                            {14, 2621, 6333},
                                            {14, 2616, 6335},
                                            {14, 2617, 6335},
                                            {14, 2618, 6335},
                                            {14, 2619, 6335},
                                            {14, 2620, 6335},
                                            {14, 2621, 6335}}),
              util::tileCover(geom, 14));
}

TEST(TileCover, GeomPolygon) {
    auto polygon = Polygon<double>{{
                                       {5.09765625, 53.067626642387374},
                                       {2.373046875, 43.389081939117496},
                                       {-4.74609375, 48.45835188280866},
                                       {-1.494140625, 37.09023980307208},
                                       {22.587890625, 36.24427318493909},
                                       {31.640625, 46.13417004624326},
                                       {17.841796875, 54.7246201949245},
                                       {5.09765625, 53.067626642387374},
                                   },
                                   {{19.6875, 49.66762782262194},
                                    {22.8515625, 43.51668853502906},
                                    {13.623046875, 45.089035564831036},
                                    {16.34765625, 39.095962936305476},
                                    {5.185546875, 41.244772343082076},
                                    {8.701171874999998, 50.233151832472245},
                                    {19.6875, 49.66762782262194}}};

    auto results = util::tileCover(polygon, 8);

    EXPECT_NE(std::ranges::find(results, UnwrappedTileID{8, 134, 87}), results.end());
    EXPECT_NE(std::ranges::find(results, UnwrappedTileID{8, 139, 87}), results.end());
    // Should have a hole
    EXPECT_EQ(std::ranges::find(results, UnwrappedTileID{8, 136, 87}), results.end());
}

TEST(TileCover, GeomMultiPolygon) {
    auto multiPolygon = MultiPolygon<double>{{{
                                                 {5.09765625, 53.067626642387374},
                                                 {2.373046875, 43.389081939117496},
                                                 {-4.74609375, 48.45835188280866},
                                                 {-1.494140625, 37.09023980307208},
                                                 {22.587890625, 36.24427318493909},
                                                 {31.640625, 46.13417004624326},
                                                 {17.841796875, 54.7246201949245},
                                                 {5.09765625, 53.067626642387374},
                                             }},
                                             {{{59.150390625, 45.460130637921004},
                                               {65.126953125, 41.11246878918088},
                                               {69.169921875, 47.45780853075031},
                                               {63.896484375, 50.064191736659104},
                                               {59.150390625, 45.460130637921004}}}};
    auto results = util::tileCover(multiPolygon, 8);

    EXPECT_EQ(424u, results.size());
    EXPECT_NE(std::ranges::find(results, UnwrappedTileID{8, 139, 87}), results.end());
    EXPECT_NE(std::ranges::find(results, UnwrappedTileID{8, 136, 87}), results.end());
    EXPECT_NE(std::ranges::find(results, UnwrappedTileID{8, 174, 94}), results.end());
}

TEST(TileCover, GeomSanFranciscoPoly) {
    auto sanFranciscoGeom = Polygon<double>{
        {{-122.5143814086914, 37.779127216982424},  {-122.50811576843262, 37.72721239056709},
         {-122.50313758850099, 37.70820178063929},  {-122.3938751220703, 37.707454835665274},
         {-122.37567901611328, 37.70663997801684},  {-122.36297607421874, 37.71343018466285},
         {-122.354736328125, 37.727280276860036},   {-122.36469268798828, 37.73868429065797},
         {-122.38014221191408, 37.75442980295571},  {-122.38391876220702, 37.78753873820529},
         {-122.35919952392578, 37.8065289741725},   {-122.35679626464844, 37.820632846207864},
         {-122.3712158203125, 37.835276322922695},  {-122.3818588256836, 37.82958198283902},
         {-122.37190246582031, 37.80788523279169},  {-122.38735198974608, 37.791337175930686},
         {-122.40966796874999, 37.812767557570204}, {-122.46425628662108, 37.807071480609274},
         {-122.46803283691405, 37.810326435534755}, {-122.47901916503906, 37.81168262440736},
         {-122.48966217041016, 37.78916666399649},  {-122.50579833984375, 37.78781006166096},
         {-122.5143814086914, 37.779127216982424}}};

    EXPECT_EQ(
        (std::vector<UnwrappedTileID>{
            {12, 654, 1582}, {12, 655, 1582}, {12, 654, 1583}, {12, 655, 1583}, {12, 654, 1584}, {12, 655, 1584}}),
        util::tileCover(sanFranciscoGeom, 12));
}

TEST(TileCover, GeomInvalid) {
    auto point = Point<double>{-122.5744, 97.6609};
    EXPECT_THROW(util::tileCover(point, 2), std::domain_error);

    auto badLine = LineString<double>{{1.0, 35.0}};
    EXPECT_EQ((std::vector<UnwrappedTileID>{}), util::tileCover(badLine, 16));

    auto badPoly = Polygon<double>{{{1.0, 35.0}}};
    EXPECT_EQ((std::vector<UnwrappedTileID>{}), util::tileCover(badPoly, 16));

    // Should handle open polygons.
    badPoly = Polygon<double>{{{1.0, 34.2}, {1.0, 34.4}, {0.5, 34.3}}};
    EXPECT_EQ((std::vector<UnwrappedTileID>{{10, 513, 407}, {10, 514, 407}, {10, 513, 408}, {10, 514, 408}}),
              util::tileCover(badPoly, 10));
}

TEST(TileCount, World) {
    EXPECT_EQ(1u, util::tileCount(LatLngBounds::world(), 0));
    EXPECT_EQ(4u, util::tileCount(LatLngBounds::world(), 1));
}

TEST(TileCount, SanFranciscoZ10) {
    EXPECT_EQ(4u, util::tileCount(sanFrancisco, 10));
}

TEST(TileCount, SanFranciscoWrappedZ10) {
    EXPECT_EQ(4u, util::tileCount(sanFranciscoWrapped, 10));
}

TEST(TileCount, SanFranciscoZ22) {
    EXPECT_EQ(7254450u, util::tileCount(sanFrancisco, 22));
}

TEST(TileCount, BoundsCrossingAntimeridian) {
    auto crossingBounds = LatLngBounds::hull({-20.9615, -214.309}, {19.477, -155.830});

    EXPECT_EQ(1u, util::tileCount(crossingBounds, 0));
    EXPECT_EQ(4u, util::tileCount(crossingBounds, 3));
    EXPECT_EQ(8u, util::tileCount(crossingBounds, 4));
}

TEST(TileCover, CoveringZoomLevelRoundsForRasterSources) {
    EXPECT_EQ(4, util::coveringZoomLevel(4.6, style::SourceType::Vector, util::tileSize_I));
    EXPECT_EQ(4, util::coveringZoomLevel(4.6, style::SourceType::GeoJSON, util::tileSize_I));
    EXPECT_EQ(5, util::coveringZoomLevel(4.6, style::SourceType::Raster, util::tileSize_I));
    EXPECT_EQ(5, util::coveringZoomLevel(4.6, style::SourceType::RasterDEM, util::tileSize_I));
    EXPECT_EQ(5, util::coveringZoomLevel(4.6, style::SourceType::Video, util::tileSize_I));
    EXPECT_EQ(4, util::coveringZoomLevel(4.4, style::SourceType::RasterDEM, util::tileSize_I));
    EXPECT_EQ(6, util::coveringZoomLevel(4.6, style::SourceType::RasterDEM, 256));
}

namespace {

// Answers by tile and records which tiles the cover asked about, and how often.
class RecordingElevation final : public util::TileElevationProvider {
public:
    std::optional<Range<double>> getTileElevationRange(const CanonicalTileID& id) const override {
        ++asked[id];
        const double base = id.z * 100.0 + static_cast<double>(id.x % 7);
        return Range<double>{base, base + 50.0};
    }

    mutable std::map<CanonicalTileID, int> asked;
};

} // namespace

// A cover asks for the terrain's height under the nodes it visits, for every source, every frame,
// and what it costs depends on the elevation source. A node is asked about once, not once for the
// frustum test and again for the precise test of a leaf; and a node the frustum contains is not
// asked about for the precise test at all, as the answer is known.
TEST(TileCover, ElevationIsAskedOncePerNodeAndNotForNodesTheFrustumContains) {
    Transform transform;
    transform.resize({512, 512});
    transform.jumpTo(CameraOptions().withCenter(LatLng{50.7, 15.0}).withZoom(12.0).withPitch(0.0));

    const RecordingElevation provider;
    const auto tiles = util::tileCover({.transformState = transform.getState(), .elevationProvider = &provider},
                                       14,
                                       Range<uint8_t>{0, 14},
                                       std::optional<uint8_t>{14});
    ASSERT_FALSE(tiles.empty());

    // The seven world copies share the zoom 0 tile; below it each node is one tile.
    for (const auto& [id, count] : provider.asked) {
        if (id.z == 0) continue;
        EXPECT_EQ(count, 1) << "z" << int(id.z) << "/" << id.x << "/" << id.y << " was asked about " << count
                            << " times";
    }
    size_t leavesAsked = 0;
    for (const auto& tile : tiles) {
        leavesAsked += provider.asked.count(tile.canonical);
    }
    EXPECT_LT(leavesAsked, tiles.size()) << "tiles inside the frustum are asked about too";
}

TEST(TileCover, DISABLED_FuzzPoly) {
    while (true) {
        std::srand(static_cast<uint32_t>(time(nullptr)));
        std::size_t len = std::rand() % 10000 + 3;
        Polygon<double> polygon;

        std::size_t num_rings = 1;
        num_rings += std::rand() % 5;
        while (num_rings > 0) {
            LinearRing<double> ring;
            for (std::size_t i = 0; i < len; ++i) {
                double x = std::rand() % 180;
                double y = std::rand() % 90;

                ring.push_back({x, y});
            }
            polygon.emplace_back(ring);
            --num_rings;
        }

        std::clog << ".";
        util::TileCover tc(polygon, 5);
        while (tc.next()) {
        };
    }
}

TEST(TileCover, DISABLED_FuzzLine) {
    while (true) {
        std::srand(static_cast<uint32_t>(time(nullptr)));
        std::size_t len = std::rand() % 10000 + 3;
        MultiLineString<double> mls;

        std::size_t num_lines = 1;
        num_lines += std::rand() % 5;
        while (num_lines > 0) {
            LineString<double> line;
            for (std::size_t i = 0; i < len; ++i) {
                double x = std::rand() % 180;
                double y = std::rand() % 90;

                line.push_back({x, y});
            }
            mls.emplace_back(line);
            --num_lines;
        }

        std::clog << ".";
        util::TileCover tc(mls, 5);
        while (tc.next()) {
        };
    }
}

namespace {

// Every tile is a plateau `height` metres high, as the terrain DEM provider reports it.
struct PlateauElevation : util::TileElevationProvider {
    explicit PlateauElevation(double height_)
        : height(height_) {}
    std::optional<Range<double>> getTileElevationRange(const CanonicalTileID&) const override {
        return Range<double>{height, height};
    }
    double height;
};

// Where the view ray through a screen point meets the plane `height` metres above sea level, with
// the point given as TransformState's flipped (y-up) view coordinates. Unprojects the near and far
// clip points through the inverse projection (world pixels, heights in metres - see
// Camera::getWorldToCamera) and interpolates to the plane; the screen <-> clip mapping is
// TransformState::getPixelMatrix's.
LatLng groundAtHeight(const TransformState& state, const ScreenCoordinate& flipped, double height) {
    const double ndcX = 2.0 * flipped.x / state.getSize().width - 1.0;
    const double ndcY = 1.0 - 2.0 * flipped.y / state.getSize().height;
    vec4 coord0;
    vec4 coord1;
    matrix::transformMat4(coord0, vec4{{ndcX, ndcY, -1.0, 1.0}}, state.getInvProjectionMatrix());
    matrix::transformMat4(coord1, vec4{{ndcX, ndcY, 1.0, 1.0}}, state.getInvProjectionMatrix());
    const Point<double> p0 = Point<double>(coord0[0], coord0[1]) / coord0[3];
    const Point<double> p1 = Point<double>(coord1[0], coord1[1]) / coord1[3];
    const double z0 = coord0[2] / coord0[3];
    const double z1 = coord1[2] / coord1[3];
    const double t = (height - z0) / (z1 - z0);
    return Projection::unproject(util::interpolate(p0, p1, t), state.getScale());
}

// Ground points under the bottom third of the view (y-down view pixels) that no cover tile contains.
int uncoveredBottomPoints(const TransformState& state, const std::vector<UnwrappedTileID>& cover, double height) {
    int uncovered = 0;
    for (double fy : {0.70, 0.80, 0.90}) {
        for (double fx : {0.15, 0.50, 0.85}) {
            const ScreenCoordinate flipped{fx * state.getSize().width, (1.0 - fy) * state.getSize().height};
            const LatLng ground = groundAtHeight(state, flipped, height);
            bool covered = false;
            for (const auto& id : cover) {
                const auto world = Projection::project(ground, id.canonical.z);
                const double across = std::pow(2.0, id.canonical.z);
                const double tx = world.x - (id.canonical.x + id.wrap * across);
                const double ty = world.y - id.canonical.y;
                covered = covered || (tx >= 0 && tx < 1 && ty >= 0 && ty < 1);
            }
            uncovered += covered ? 0 : 1;
        }
    }
    return uncovered;
}

} // namespace

// A camera placed by sea-level altitude over high ground starts inside the ground: all the terrain
// around the center is higher than the eye, so none of it is in view and the elevated cover is
// empty. An empty cover requests nothing, the elevation tiles that would lift the camera included,
// so the map stayed blank until the view was moved. The cover falls back to the flat footprint,
// which is what the first frame, before any elevation is known, covers.
TEST(TileCover, CameraInsideTheGroundStillCoversTheFootprint) {
    Transform transform;
    transform.resize({512, 512});
    transform.jumpTo(CameraOptions().withCenter(LatLng{50.7, 15.0}).withZoom(12.0).withPitch(58.0));
    const TransformState& state = transform.getState();

    const double metersPerPixel = Projection::getMetersPerPixelAtLatitude(50.7, 12.0);
    const double cameraHeight = state.getCameraToCenterDistance() * metersPerPixel * std::cos(state.getPitch());

    const auto flat = util::tileCover({.transformState = state}, 12, Range<uint8_t>{0, 12}, std::optional<uint8_t>{12});
    ASSERT_FALSE(flat.empty());

    const PlateauElevation aboveTheCamera(cameraHeight * 2.0);
    const auto inside = util::tileCover({.transformState = state, .elevationProvider = &aboveTheCamera},
                                        12,
                                        Range<uint8_t>{0, 12},
                                        std::optional<uint8_t>{12});
    EXPECT_EQ(inside, flat) << "the footprint is covered while the camera is inside the ground";

    // Ground below the camera is not affected: it still takes the elevated cover.
    const PlateauElevation belowTheCamera(cameraHeight * 0.5);
    EXPECT_FALSE(util::tileCover({.transformState = state, .elevationProvider = &belowTheCamera},
                                 12,
                                 Range<uint8_t>{0, 12},
                                 std::optional<uint8_t>{12})
                     .empty());
}

// Steeply pitched over high ground with the centre anchored on it (as terrain gestures leave it),
// the elevation-aware cover must still contain the ground at the bottom of the view; on an iPhone
// it did not, and the near field drew the map background with skirts hanging into it.
TEST(TileCover, ElevatedCentreCoversTheGroundAtTheBottomOfTheView) {
    const double plateau = 2000.0;
    PlateauElevation elevation(plateau);
    for (const double zoom : {12.5, 13.0, 13.25, 13.5, 14.0}) {
        for (const double centerAltitude : {0.0, plateau}) {
            Transform transform;
            transform.resize({393, 852});
            transform.jumpTo(CameraOptions()
                                 .withCenter(LatLng{-37.146, 146.447})
                                 .withZoom(zoom)
                                 .withBearing(20.0)
                                 .withPitch(68.0)
                                 .withCenterAltitude(centerAltitude));
            util::TileCoverParameters params{transform.getState()};
            params.elevationProvider = &elevation;
            const auto z = static_cast<uint8_t>(util::coveringZoomLevel(zoom + 1.0, style::SourceType::RasterDEM, 512));
            std::vector<UnwrappedTileID> cover;
            for (const auto& id : util::tileCover(params, std::min<uint8_t>(z, 16), Range<uint8_t>{0, 16}, z)) {
                cover.push_back(id.toUnwrapped());
            }
            EXPECT_EQ(0, uncoveredBottomPoints(transform.getState(), cover, plateau))
                << "zoom " << zoom << " centre altitude " << centerAltitude << " cover " << cover.size() << " tiles";
        }
    }
}

// A source that starts at zoom 10 was covered at zoom 10 over all the ground in view, to the
// horizon at a steep pitch. With a reach, the cover ends where the ground's own zoom is more than
// the reach below zoom 10, and is the same everywhere else.
TEST(TileCover, MinZoomReachLeavesOutGroundFarBelowTheMinZoom) {
    Transform transform;
    transform.resize({393, 852});
    transform.setMaxPitch(85.0);
    transform.jumpTo(CameraOptions().withCenter(LatLng{38.52, -120.09}).withZoom(14.5).withPitch(80.0));
    util::TileCoverParameters params{transform.getState()};

    const auto ground = util::tileCover(params, 14, Range<uint8_t>{0, 14}, std::optional<uint8_t>{14});
    const auto toMinZoom = util::tileCover(params, 14, Range<uint8_t>{10, 14}, std::optional<uint8_t>{14});
    const auto groundZoomOf = [&](const OverscaledTileID& tile) {
        for (const auto& id : ground) {
            if (id.wrap == tile.wrap && (id.canonical == tile.canonical || tile.canonical.isChildOf(id.canonical))) {
                return static_cast<int>(id.canonical.z);
            }
        }
        return -1;
    };

    for (const uint8_t reach : {0, 1, 2}) {
        std::vector<OverscaledTileID> expected;
        for (const auto& id : toMinZoom) {
            if (groundZoomOf(id) + reach >= 10) expected.push_back(id);
        }
        ASSERT_FALSE(expected.empty());
        ASSERT_LT(expected.size(), toMinZoom.size()) << "the view has ground below zoom " << 10 - reach;

        params.minZoomReach = reach;
        auto cover = util::tileCover(params, 14, Range<uint8_t>{10, 14}, std::optional<uint8_t>{14});
        std::sort(cover.begin(), cover.end());
        std::sort(expected.begin(), expected.end());
        EXPECT_EQ(cover, expected) << "reach " << static_cast<int>(reach);
    }
}

TEST(TileCover, MinZoomReachLeavesTheCoverAloneUnderThePitchThreshold) {
    Transform transform;
    transform.resize({393, 852});
    transform.jumpTo(CameraOptions().withCenter(LatLng{38.52, -120.09}).withZoom(14.5).withPitch(55.0));
    util::TileCoverParameters params{transform.getState()};
    const auto cover = util::tileCover(params, 14, Range<uint8_t>{10, 14}, std::optional<uint8_t>{14});
    params.minZoomReach = 0;
    EXPECT_EQ(util::tileCover(params, 14, Range<uint8_t>{10, 14}, std::optional<uint8_t>{14}), cover);
}

TEST(TileCover, KeepNearestTilesKeepsThoseNearestTheOrigin) {
    // z3 row 4: columns 0..7 run west to east; the origin sits on column 2.
    std::vector<OverscaledTileID> tiles;
    for (uint32_t x = 0; x < 8; ++x) tiles.emplace_back(3, x, 4);
    const std::array<double, 2> origin{{(2 + 0.5) / 8.0, (4 + 0.5) / 8.0}};

    util::keepNearestTiles(tiles, 3, origin);

    ASSERT_EQ(tiles.size(), 3u);
    EXPECT_EQ(tiles[0], OverscaledTileID(3, 2, 4));
    // Columns 1 and 3 tie on distance; the lower ID comes first.
    EXPECT_EQ(tiles[1], OverscaledTileID(3, 1, 4));
    EXPECT_EQ(tiles[2], OverscaledTileID(3, 3, 4));
}

TEST(TileCover, KeepNearestTilesLeavesSmallAndUnlimitedCoversAlone) {
    std::vector<OverscaledTileID> tiles{{3, 0, 4}, {3, 7, 4}};
    const std::array<double, 2> origin{{0.5, 0.5}};

    util::keepNearestTiles(tiles, 2, origin);
    ASSERT_EQ(tiles.size(), 2u);
    EXPECT_EQ(tiles[0], OverscaledTileID(3, 0, 4));

    util::keepNearestTiles(tiles, 0, origin);
    EXPECT_EQ(tiles.size(), 2u);
}

TEST(TileCover, KeepNearestTilesMeasuresAcrossZoomsAndWraps) {
    // A z1 tile centred at x=0.75 and a wrapped z2 copy of the origin's own tile: the wrapped
    // copy is a world away, so the z1 tile wins despite its coarser zoom.
    std::vector<OverscaledTileID> tiles{OverscaledTileID(2, 1, {2, 0, 0}), OverscaledTileID(1, 0, {1, 1, 0})};
    const std::array<double, 2> origin{{0.125, 0.125}};

    util::keepNearestTiles(tiles, 1, origin);

    ASSERT_EQ(tiles.size(), 1u);
    EXPECT_EQ(tiles[0], OverscaledTileID(1, 0, {1, 1, 0}));
}

namespace {

// A provider with a DEM loaded whose tiles are all at sea level: the cover reads a height for every
// node, finds it flat, and has to come out as it does with no provider at all.
struct FlatElevation : util::TileElevationProvider {
    std::optional<Range<double>> getTileElevationRange(const CanonicalTileID&) const override {
        return Range<double>{0.0, 0.0};
    }
};

} // namespace

// Without an elevation provider the cover skips the elevation work, and in any mode other than
// adaptive it skips the adaptive zoom function. Neither may change what is covered: the cover
// has to match the one computed through a provider that finds every tile flat or has no DEM yet.
TEST(TileCover, CoverWithoutElevationMatchesFlatProvidersAcrossPitchedViews) {
    struct View {
        LatLng center;
        double zoom;
        double bearing;
        double pitch;
    };
    const std::array<View, 6> views{{
        {{0.1, -0.1}, 8.0, 5.0, 0.0},
        {{0.1, -0.1}, 8.0, 5.0, 40.0},
        {{38.692, -120.095}, 12.0, 30.0, 62.0},
        {{38.692, -120.095}, 11.0, 200.0, 75.0},
        {{-33.9, 151.2}, 9.5, 310.0, 80.0},
        {{60.0, 10.0}, 5.0, 0.0, 85.0},
    }};
    const CountingElevation noDem;
    const FlatElevation flat;

    for (const auto& view : views) {
        Transform transform;
        transform.resize({512, 512});
        transform.setMaxPitch(85.0);
        transform.jumpTo(CameraOptions()
                             .withCenter(view.center)
                             .withZoom(view.zoom)
                             .withBearing(view.bearing)
                             .withPitch(view.pitch));
        const auto z = static_cast<uint8_t>(std::floor(view.zoom));

        for (const auto mode : {TileLodMode::Default, TileLodMode::Distance, TileLodMode::Adaptive}) {
            for (const size_t limit : {size_t{0}, size_t{60}}) {
                // The options that reach the level of detail, or the tile ids, on top of the plain cover.
                for (int variant = 0; variant < 4; variant++) {
                    util::TileCoverParameters params{.transformState = transform.getState(), .tileLodMode = mode};
                    params.tileLimit = limit;
                    params.tileLimitOrigin = {{0.5, 0.5}};
                    std::optional<uint8_t> overscaledZ;
                    if (variant == 1) {
                        params.roundZoom = true;
                        overscaledZ = static_cast<uint8_t>(z + 1);
                    } else if (variant == 2) {
                        params.tileLodOrigin = std::array<double, 2>{{0.52, 0.48}};
                    } else if (variant == 3) {
                        params.minZoomReach = 2;
                    }
                    const std::string where = "pitch " + std::to_string(view.pitch) + " mode " +
                                              std::to_string(static_cast<int>(mode)) + " limit " +
                                              std::to_string(limit) + " variant " + std::to_string(variant);

                    const auto bare = util::tileCover(params, z, zoomRange, overscaledZ);
                    ASSERT_FALSE(bare.empty()) << where;

                    params.elevationProvider = &noDem;
                    EXPECT_EQ(bare, util::tileCover(params, z, zoomRange, overscaledZ)) << "no DEM, " << where;

                    params.elevationProvider = &flat;
                    EXPECT_EQ(bare, util::tileCover(params, z, zoomRange, overscaledZ)) << "flat DEM, " << where;
                }
            }
        }
    }
}

// Pins the adaptive cover, which no other test in this file reads. The cover without a provider
// is compared against providers elsewhere, so a change that moves the adaptive cover the same way
// for all of them would pass that test; this one fails on it.
TEST(TileCover, AdaptiveCoverPerZoomIsPinned) {
    struct Case {
        LatLng center;
        double zoom;
        double bearing;
        double pitch;
        bool roundZoom;
        std::string perZoom; // "zoom=count" for every zoom the cover uses
    };
    const std::array<Case, 6> cases{{
        {{38.692, -120.095}, 12.0, 30.0, 62.0, false, "9=1 10=1 11=3 13=5"},
        {{38.692, -120.095}, 12.0, 30.0, 62.0, true, "10=2 11=1 12=3 13=5"},
        {{38.692, -120.095}, 11.0, 200.0, 75.0, false, "3=1 4=1 5=3 6=1 7=1 8=1 9=2 10=4 11=3 12=2"},
        {{38.692, -120.095}, 11.0, 200.0, 75.0, true, "3=1 4=1 5=3 6=1 7=1 8=1 9=2 10=4 11=2 12=5"},
        {{-33.9, 151.2}, 9.5, 310.0, 80.0, false, "1=1 2=1 3=1 4=1 5=3 7=1 8=3 9=3 10=3 11=2"},
        {{-33.9, 151.2}, 9.5, 310.0, 80.0, true, "1=1 2=1 3=1 4=1 5=3 7=1 8=3 9=3 10=3 11=1 12=1"},
    }};
    for (const auto& c : cases) {
        Transform transform;
        transform.resize({512, 512});
        transform.setMaxPitch(85.0);
        transform.jumpTo(
            CameraOptions().withCenter(c.center).withZoom(c.zoom).withBearing(c.bearing).withPitch(c.pitch));
        util::TileCoverParameters params{.transformState = transform.getState(), .tileLodMode = TileLodMode::Adaptive};
        params.roundZoom = c.roundZoom;
        std::map<int, int> counts;
        for (const auto& tile : util::tileCover(params, static_cast<uint8_t>(std::floor(c.zoom)), zoomRange)) {
            counts[tile.canonical.z]++;
        }
        std::string got;
        for (const auto& [zoom, count] : counts)
            got += (got.empty() ? "" : " ") + std::to_string(zoom) + "=" + std::to_string(count);
        EXPECT_EQ(c.perZoom, got) << "pitch " << c.pitch << " roundZoom " << c.roundZoom;
    }
}

// GL JS measures the adaptive rule's camera distances from the map center at its own height. Native
// measured them from where the view's centre ray meets sea level, which over high ground lies well
// beyond the center, so the camera seemed farther away and the cover went a zoom finer than GL JS's
// (render test terrain/field-of-view-number: zoom 18 where GL JS draws 17). The same view over a
// plateau, with the center on it, has to give the same cover at any plateau height.
TEST(TileCover, AdaptiveCoverDoesNotDependOnTheCenterHeight) {
    struct View {
        LatLng center;
        double zoom;
        double bearing;
        double pitch;
    };
    // The far edge is left out: the far plane is placed from sea level, so how far a raised
    // ground reaches does depend on its height. These views end before it.
    const std::array<View, 2> views{{
        {{31.556437, 35.372566}, 16.25, 81.6, 60.0},
        {{31.59598, 35.33178}, 12.5, 20.0, 55.0},
    }};
    const auto coverAt = [](const View& view, double height) {
        Transform transform;
        transform.resize({512, 512});
        transform.setMaxPitch(85.0);
        transform.jumpTo(CameraOptions()
                             .withCenter(view.center)
                             .withZoom(view.zoom)
                             .withBearing(view.bearing)
                             .withPitch(view.pitch)
                             .withCenterAltitude(height));
        const PlateauElevation plateau(height);
        util::TileCoverParameters params{.transformState = transform.getState(),
                                         .tileLodMode = TileLodMode::Adaptive,
                                         .roundZoom = true,
                                         .elevationProvider = &plateau};
        // A raster source with 256 px tiles, as in the render tests.
        const auto z = static_cast<uint8_t>(util::coveringZoomLevel(view.zoom, style::SourceType::Raster, 256));
        std::vector<UnwrappedTileID> cover;
        for (const auto& id : util::tileCover(params, z, Range<uint8_t>{0, 22}, z)) {
            cover.push_back(id.toUnwrapped());
        }
        std::sort(cover.begin(), cover.end());
        return cover;
    };
    for (const auto& view : views) {
        const auto low = coverAt(view, 1.0);
        ASSERT_FALSE(low.empty());
        for (const double height : {900.0, 3000.0}) {
            EXPECT_EQ(low, coverAt(view, height))
                << "zoom " << view.zoom << " pitch " << view.pitch << " plateau " << height << " m";
        }
    }
}
