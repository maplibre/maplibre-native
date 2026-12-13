#include <mln/test/util.hpp>
#include <mln/test/stub_file_source.hpp>
#include <mln/test/map_adapter.hpp>

#include <mln/geometry/dem_data.hpp>
#include <mln/gfx/headless_frontend.hpp>
#include <mln/map/bound_options.hpp>
#include <mln/map/camera.hpp>
#include <mln/map/map_options.hpp>
#include <mln/map/transform.hpp>
#include <mln/renderer/terrain_elevation_index.hpp>
#include <mln/style/style.hpp>
#include <mln/style/image.hpp>
#include <mln/renderer/renderer.hpp>
#include <mln/style/terrain.hpp>
#include <mln/util/image.hpp>
#include <mln/util/io.hpp>
#include <mln/util/projection.hpp>
#include <mln/util/run_loop.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>
#include <numbers>
#include <optional>
#include <set>
#include <string>
#include <utility>

using namespace mln;

namespace {

constexpr uint32_t demTileSize = 64;

// Terrain-RGB ("mapbox" encoding): -10000 + (R * 65536 + G * 256 + B) * 0.1
PremultipliedImage makeDEMImage(double metres) {
    const auto encoded = static_cast<uint32_t>(std::lround((metres + 10000.0) * 10.0));
    PremultipliedImage image({demTileSize, demTileSize});
    for (uint32_t i = 0; i < demTileSize * demTileSize; ++i) {
        uint8_t* px = image.data.get() + i * 4;
        px[0] = static_cast<uint8_t>((encoded >> 16) & 0xFF);
        px[1] = static_cast<uint8_t>((encoded >> 8) & 0xFF);
        px[2] = static_cast<uint8_t>(encoded & 0xFF);
        px[3] = 255;
    }
    return image;
}

std::shared_ptr<const TerrainElevationIndex::Grid> makeGrid(double metres) {
    const DEMData dem(makeDEMImage(metres), Tileset::RasterEncoding::Mapbox);
    return std::make_shared<const TerrainElevationIndex::Grid>(dem);
}

// A 1000 m plateau, as the terrain camera tests use
constexpr double plateauMeters = 1000.0;

const char* terrainStyle = R"STYLE({
  "version": 8,
  "sources": {
    "dem": {
      "type": "raster-dem",
      "tiles": ["http://example.com/{z}-{x}-{y}.png"],
      "encoding": "mapbox",
      "maxzoom": 2,
      "tileSize": 64
    }
  },
  "terrain": {"source": "dem", "exaggeration": 1.0},
  "layers": []
})STYLE";

const LatLng innsbruck{47.2692, 11.4041};

struct TerrainProjectionTest {
    util::RunLoop loop;
    std::shared_ptr<StubFileSource> fileSource = std::make_shared<StubFileSource>(ResourceOptions::Default(),
                                                                                  ClientOptions());
    std::string tile = encodePNG(makeDEMImage(plateauMeters));
    HeadlessFrontend frontend{{256, 256}, 1};
    MapAdapter map;

    TerrainProjectionTest()
        : map(frontend,
              MapObserver::nullObserver(),
              fileSource,
              MapOptions().withMapMode(MapMode::Static).withSize(frontend.getSize())) {
        fileSource->tileResponse = [this](const Resource&) {
            Response res;
            res.data = std::make_shared<std::string>(tile);
            return res;
        };
        map.setCenterClampedToGround(false);
        map.getStyle().loadJSON(terrainStyle);
        map.jumpTo(CameraOptions().withCenter(innsbruck).withZoom(2.0).withPitch(60.0));
    }

    void render(int frames) {
        for (int i = 0; i < frames; ++i) {
            loop.runOnce();
            frontend.render(map);
        }
    }
};

} // namespace

// The copy samples like the renderer: metres, scaled by the exaggeration.
TEST(TerrainElevationIndex, SamplesTheTileUnderTheLocation) {
    const UnwrappedTileID id(2, 2, 1); // covers Innsbruck at z2
    TerrainElevationIndex index({{id, makeGrid(1234.0)}}, 1.5f);

    const auto elevation = index.getElevation(innsbruck);
    ASSERT_TRUE(elevation);
    EXPECT_NEAR(*elevation, 1234.0 * 1.5, 0.01);

    // A location no tile covers has no height, rather than sea level.
    EXPECT_FALSE(index.getElevation(LatLng{-33.87, 151.21}));
}

// Terrain-RGB holds tenths of a metre, and the terrain shaders draw the ground at them. Cut to
// whole metres, the copy answered up to a metre under the drawn ground, so a camera stood on the
// height it gave was inside the ground.
TEST(TerrainElevationIndex, AHeightKeepsItsTenthsOfAMetre) {
    const UnwrappedTileID id(2, 2, 1); // covers Innsbruck at z2
    TerrainElevationIndex index({{id, makeGrid(2618.7)}}, 1.0f);

    const auto elevation = index.getElevation(innsbruck);
    ASSERT_TRUE(elevation);
    EXPECT_NEAR(*elevation, 2618.7, 0.01);
    EXPECT_NEAR(index.getMaxElevation(), 2618.7, 0.01);
}

// A DEM pixel holds the height of its whole cell, and hillshade and color-relief draw it over that
// cell, so the height at a pixel's centre is the pixel's value, as RenderTerrain reads it. Read as
// the height at the cell's top-left corner, the copy stood half a pixel north-west of the renderer's
// ground. The corner pixels' centres sit next to the tile's border.
TEST(TerrainElevationIndex, APixelsHeightIsAtItsCentre) {
    // A different whole number of metres for every pixel: 10 m a column, 100 m a row
    const auto rampHeight = [](uint32_t x, uint32_t y) {
        return 1000.0 + 10.0 * x + 100.0 * y;
    };
    PremultipliedImage image({demTileSize, demTileSize});
    for (uint32_t y = 0; y < demTileSize; ++y) {
        for (uint32_t x = 0; x < demTileSize; ++x) {
            const auto encoded = static_cast<uint32_t>(std::lround((rampHeight(x, y) + 10000.0) * 10.0));
            uint8_t* px = image.data.get() + (y * demTileSize + x) * 4;
            px[0] = static_cast<uint8_t>((encoded >> 16) & 0xFF);
            px[1] = static_cast<uint8_t>((encoded >> 8) & 0xFF);
            px[2] = static_cast<uint8_t>(encoded & 0xFF);
            px[3] = 255;
        }
    }
    const DEMData dem(image, Tileset::RasterEncoding::Mapbox);
    const UnwrappedTileID id(2, 2, 1);
    TerrainElevationIndex index({{id, std::make_shared<const TerrainElevationIndex::Grid>(dem)}}, 1.0f);

    for (const auto& [x, y] : {std::pair<uint32_t, uint32_t>{20, 40}, {0, 0}, {63, 63}}) {
        // The centre of pixel (x, y) of tile 2/2/1, in z2 tile units
        const Point<double> centre{2.0 + (x + 0.5) / demTileSize, 1.0 + (y + 0.5) / demTileSize};
        const auto elevation = index.getElevation(Projection::unproject(centre * util::tileSize_D, 4.0));
        ASSERT_TRUE(elevation) << "pixel " << x << ", " << y;
        EXPECT_NEAR(*elevation, rampHeight(x, y), 0.01) << "pixel " << x << ", " << y;
    }
}

// Two neighbours that have backfilled each other's border read the same height on their shared
// edge: halfway between the pixels on either side of it, as the GPU reads it. Clamped to the
// tile's own last pixel, each side read its own edge pixel and the two disagreed.
TEST(TerrainElevationIndex, NeighboursAgreeOnTheirSharedEdge) {
    // 10 m a column and 100 m a row, from a different base height per tile
    const auto rampImage = [](double base) {
        PremultipliedImage image({demTileSize, demTileSize});
        for (uint32_t y = 0; y < demTileSize; ++y) {
            for (uint32_t x = 0; x < demTileSize; ++x) {
                const auto encoded = static_cast<uint32_t>(std::lround((base + 10.0 * x + 100.0 * y + 10000.0) * 10.0));
                uint8_t* px = image.data.get() + (y * demTileSize + x) * 4;
                px[0] = static_cast<uint8_t>((encoded >> 16) & 0xFF);
                px[1] = static_cast<uint8_t>((encoded >> 8) & 0xFF);
                px[2] = static_cast<uint8_t>(encoded & 0xFF);
                px[3] = 255;
            }
        }
        return image;
    };
    DEMData west(rampImage(1000.0), Tileset::RasterEncoding::Mapbox);
    DEMData east(rampImage(3000.0), Tileset::RasterEncoding::Mapbox);
    west.backfillBorder(east, 1, 0);
    east.backfillBorder(west, -1, 0);
    TerrainElevationIndex index({{UnwrappedTileID(2, 1, 1), std::make_shared<const TerrainElevationIndex::Grid>(west)},
                                 {UnwrappedTileID(2, 2, 1), std::make_shared<const TerrainElevationIndex::Grid>(east)}},
                                1.0f);

    // Row 40's centre, on the shared edge x = 2 in z2 tile units and a hair to either side of it.
    // West's last pixel there is 1000 + 630 + 4000 = 5630 m, east's first 3000 + 4000 = 7000 m.
    const double y = 1.0 + 40.5 / demTileSize;
    for (const double x : {2.0 - 1e-9, 2.0, 2.0 + 1e-9}) {
        const auto elevation = index.getElevation(Projection::unproject(Point<double>{x, y} * util::tileSize_D, 4.0));
        ASSERT_TRUE(elevation) << "x " << x;
        EXPECT_NEAR(*elevation, (5630.0 + 7000.0) / 2.0, 0.01) << "x " << x;
    }
}

// Where a deeper tile is loaded it wins over its ancestors, as in RenderTerrain.
TEST(TerrainElevationIndex, DeepestTileWins) {
    const auto world = Projection::project(innsbruck, 4);
    const UnwrappedTileID child(4, static_cast<uint32_t>(world.x), static_cast<uint32_t>(world.y));
    TerrainElevationIndex index({{UnwrappedTileID(2, 2, 1), makeGrid(500.0)}, {child, makeGrid(900.0)}}, 1.0f);

    EXPECT_NEAR(*index.getElevation(innsbruck), 900.0, 0.01);
    // Beside the child, only the ancestor covers it.
    const LatLng neighbourCorner(CanonicalTileID(4, child.canonical.x + 1, child.canonical.y));
    const LatLng besideChild{neighbourCorner.latitude() - 0.5, neighbourCorner.longitude() + 0.5};
    ASSERT_TRUE(index.getElevation(besideChild));
    EXPECT_NEAR(*index.getElevation(besideChild), 500.0, 0.01);
}

// A wrapped copy of the world is found from a longitude past the antimeridian.
TEST(TerrainElevationIndex, WrappedTiles) {
    // Innsbruck is z1 tile (1, 0); one world east it is unwrapped x 3
    TerrainElevationIndex index({{UnwrappedTileID(1, 3, 0), makeGrid(700.0)}}, 1.0f);
    const auto elevation = index.getElevation(LatLng{47.2692, 11.4041 + 360.0, LatLng::Unwrapped});
    ASSERT_TRUE(elevation);
    EXPECT_NEAR(*elevation, 700.0, 0.01);
    // The unwrapped copy is not the original world.
    EXPECT_FALSE(index.getElevation(innsbruck));
}

// The map gets the renderer's heights once tiles load, without asking the render side, and loses
// them when terrain goes.
TEST(TerrainElevationIndex, MapAnswersFromTheRenderersHeights) {
    TerrainProjectionTest test;
    EXPECT_FALSE(test.map.getTerrainElevation(innsbruck));

    test.render(4);
    const auto elevation = test.map.getTerrainElevation(innsbruck);
    ASSERT_TRUE(elevation);
    EXPECT_NEAR(*elevation, plateauMeters, 1.0);

    test.map.getStyle().setTerrain(nullptr);
    test.render(1);
    EXPECT_FALSE(test.map.getTerrainElevation(innsbruck));
}

// Projection onto the terrain lands on the plateau, and a screen point picked off it maps back to
// the same place.
TEST(TerrainElevationIndex, ProjectionRoundTripsOnTheSurface) {
    TerrainProjectionTest test;
    test.map.jumpTo(CameraOptions().withZoom(10.0));
    test.render(4);
    ASSERT_TRUE(test.map.getTerrainElevation(innsbruck));

    const LatLng target{47.28, 11.42};
    const ScreenCoordinate onSurface = test.map.pixelForLatLngOnTerrain(target);
    const ScreenCoordinate atHeight = test.map.pixelForLatLng(target, plateauMeters);
    EXPECT_NEAR(onSurface.x, atHeight.x, 0.5);
    EXPECT_NEAR(onSurface.y, atHeight.y, 0.5);
    // Pitched, the plateau sits visibly off the sea-level position.
    const ScreenCoordinate atSeaLevel = test.map.pixelForLatLng(target);
    EXPECT_GT(std::abs(onSurface.y - atSeaLevel.y), 5.0);

    const LatLng picked = test.map.latLngForPixelOnTerrain(onSurface);
    EXPECT_NEAR(picked.latitude(), target.latitude(), 1e-4);
    EXPECT_NEAR(picked.longitude(), target.longitude(), 1e-4);

    // The batch versions answer the same way.
    const auto pixels = test.map.pixelsForLatLngsOnTerrain({target});
    ASSERT_EQ(pixels.size(), 1u);
    EXPECT_NEAR(pixels[0].x, onSurface.x, 1e-9);
    const auto latLngs = test.map.latLngsForPixelsOnTerrain({onSurface});
    ASSERT_EQ(latLngs.size(), 1u);
    EXPECT_NEAR(latLngs[0].latitude(), picked.latitude(), 1e-9);
}

// Without terrain the terrain versions are the sea-level ones.
TEST(TerrainElevationIndex, WithoutTerrainProjectionIsSeaLevel) {
    TerrainProjectionTest test;
    test.map.getStyle().setTerrain(nullptr);
    test.map.jumpTo(CameraOptions().withZoom(10.0));
    test.render(2);

    const LatLng target{47.28, 11.42};
    const ScreenCoordinate onSurface = test.map.pixelForLatLngOnTerrain(target);
    const ScreenCoordinate atSeaLevel = test.map.pixelForLatLng(target);
    EXPECT_DOUBLE_EQ(onSurface.x, atSeaLevel.x);
    EXPECT_DOUBLE_EQ(onSurface.y, atSeaLevel.y);
    const LatLng picked = test.map.latLngForPixelOnTerrain(onSurface);
    EXPECT_NEAR(picked.latitude(), target.latitude(), 1e-6);
}

// Camera code that turns a screen point into a camera centre (iOS panning and moveIntoView, Android
// zoomBy around a point) unprojects on the plane the centre sits on: the centre pixel maps back to
// the centre, and a camera moved to a point unprojected this way puts that point where it was asked.
// The terrain pick answers on the plateau in front of that plane, so a centre taken from it moves
// the view.
TEST(TerrainElevationIndex, CameraCodeUnprojectsOnTheCentresPlane) {
    for (const double centerAltitude : {0.0, 400.0}) {
        TerrainProjectionTest test;
        test.map.jumpTo(CameraOptions().withZoom(10.0).withCenterAltitude(centerAltitude));
        test.render(4);
        ASSERT_TRUE(test.map.getTerrainElevation(innsbruck));

        const ScreenCoordinate centre{128.0, 128.0};
        const auto camera = test.map.getCameraOptions({});
        ASSERT_NEAR(*camera.centerAltitude, centerAltitude, 1e-6);
        const LatLng onPlane = test.map.latLngForPixelAtCenterAltitude(centre);
        // To within a tenth of a pixel (~5 m at z10); the pick below is off by over 100 m
        EXPECT_NEAR(onPlane.latitude(), camera.center->latitude(), 1e-4) << centerAltitude;
        EXPECT_NEAR(onPlane.longitude(), camera.center->longitude(), 1e-4) << centerAltitude;

        // The plateau is above the centre's plane, so the pick lands well short of the centre
        const LatLng picked = test.map.latLngForPixelOnTerrain(centre);
        EXPECT_GT(std::abs(picked.latitude() - camera.center->latitude()), 1e-3) << centerAltitude;

        // A pan: the point 40 px below the centre becomes the centre
        const LatLng target = test.map.latLngForPixelAtCenterAltitude({128.0, 168.0});
        test.map.jumpTo(CameraOptions().withCenter(target));
        const ScreenCoordinate landed = test.map.pixelForLatLng(target, centerAltitude);
        EXPECT_NEAR(landed.x, centre.x, 0.1) << centerAltitude;
        EXPECT_NEAR(landed.y, centre.y, 0.1) << centerAltitude;
    }
}

// The highest point of the copied tiles, exaggerated, is where the pick starts its march.
TEST(TerrainElevationIndex, KnowsItsHighestPoint) {
    const auto world = Projection::project(innsbruck, 4);
    const UnwrappedTileID child(4, static_cast<uint32_t>(world.x), static_cast<uint32_t>(world.y));
    TerrainElevationIndex index({{UnwrappedTileID(2, 2, 1), makeGrid(500.0)}, {child, makeGrid(900.0)}}, 1.5f);
    EXPECT_NEAR(index.getMaxElevation(), 900.0 * 1.5, 0.01);
}

// The lowest point of the copied tiles, exaggerated, is where the pick ends its march; sea level
// when no tile goes below it.
TEST(TerrainElevationIndex, KnowsItsLowestPoint) {
    const auto world = Projection::project(innsbruck, 4);
    const UnwrappedTileID child(4, static_cast<uint32_t>(world.x), static_cast<uint32_t>(world.y));
    TerrainElevationIndex below({{UnwrappedTileID(2, 2, 1), makeGrid(500.0)}, {child, makeGrid(-430.0)}}, 1.5f);
    EXPECT_NEAR(below.getMinElevation(), -430.0 * 1.5, 0.01);
    TerrainElevationIndex above({{UnwrappedTileID(2, 2, 1), makeGrid(500.0)}}, 1.5f);
    EXPECT_EQ(above.getMinElevation(), 0.0);
}

namespace {

// North-up and steeply pitched, so a point farther up the screen ray is farther north.
TransformState pitchedNorthUp(double zoom, double pitch) {
    Transform transform;
    transform.resize({256, 256});
    transform.jumpTo(CameraOptions().withCenter(innsbruck).withZoom(zoom).withBearing(0.0).withPitch(pitch));
    return transform.getState();
}

// Latitude where the ray through a y-down view pixel crosses the plane `height` metres up.
double latitudeAt(const TransformState& state, const ScreenCoordinate& pixel, double height) {
    return state.screenCoordinateToLatLng({pixel.x, state.getSize().height - pixel.y}, height).latitude();
}

} // namespace

// Heights that stop before the ray's sea-level point (a pixel high on a pitched screen, past the
// loaded tiles) still catch the ray on the ground in front of it.
TEST(TerrainElevationIndex, PickFindsTheGroundWhenSeaLevelIsPastTheHeights) {
    const TransformState state = pitchedNorthUp(10.0, 70.0);
    const ScreenCoordinate pixel{128.0, 40.0};
    const double plateau = 1000.0;
    // Heights stop halfway between where the ray reaches the plateau and where it reaches sea level
    const double edge = 0.5 * (latitudeAt(state, pixel, plateau) + latitudeAt(state, pixel, 0.0));
    const auto elevationAt = [&](const LatLng& latLng) -> std::optional<double> {
        return latLng.latitude() <= edge ? std::optional<double>(plateau) : std::nullopt;
    };
    const auto picked = pickTerrainSurface(state, pixel, elevationAt, plateau, 0.0);
    ASSERT_TRUE(picked);
    EXPECT_NEAR(picked->latitude(), latitudeAt(state, pixel, plateau), 1e-4);
}

// Ground below sea level (the Dead Sea shore is about 430 m under it) is picked where it is, not at
// the sea-level point of the ray, which at a 65 degree pitch lies depth * tan(pitch), some 900 m,
// nearer the camera.
TEST(TerrainElevationIndex, PickFindsGroundBelowSeaLevel) {
    const TransformState state = pitchedNorthUp(14.0, 65.0);
    const ScreenCoordinate pixel{128.0, 128.0};
    const double shore = -430.0;
    const auto elevationAt = [&](const LatLng&) -> std::optional<double> {
        return shore;
    };
    ASSERT_GT(latitudeAt(state, pixel, shore) - latitudeAt(state, pixel, 0.0), 0.005);

    const auto picked = pickTerrainSurface(state, pixel, elevationAt, 0.0, shore);
    ASSERT_TRUE(picked);
    EXPECT_NEAR(picked->latitude(), latitudeAt(state, pixel, shore), 1e-5);

    // Told of no ground below sea level, the march ends there, as before
    EXPECT_FALSE(pickTerrainSurface(state, pixel, elevationAt, 0.0, 0.0));
}

// A ray that passes over a ridge and lands in the depression behind it: the march above sea level
// finds nothing (the ray clears the ridge), and only the march below sea level finds the ground.
// Without it the pick fails.
TEST(TerrainElevationIndex, PickFindsADepressionBehindARidge) {
    const TransformState state = pitchedNorthUp(12.0, 65.0);
    const ScreenCoordinate pixel{128.0, 100.0};
    const double ridge = 300.0;
    const double shore = -430.0;
    // The ridge stands where the ray is between 700 m and 500 m up: under the ray, so it is passed
    const double ridgeNear = latitudeAt(state, pixel, 700.0);
    const double ridgeFar = latitudeAt(state, pixel, 500.0);
    ASSERT_LT(ridgeNear, ridgeFar);
    const auto elevationAt = [&](const LatLng& latLng) -> std::optional<double> {
        return latLng.latitude() >= ridgeNear && latLng.latitude() <= ridgeFar ? ridge : shore;
    };

    // A higher peak elsewhere in the loaded tiles, so the march starts above the ray over the ridge
    const auto picked = pickTerrainSurface(state, pixel, elevationAt, 800.0, shore);
    ASSERT_TRUE(picked);
    EXPECT_NEAR(picked->latitude(), latitudeAt(state, pixel, shore), 1e-4);

    // The march above sea level alone never meets the ground
    EXPECT_FALSE(pickTerrainSurface(state, pixel, elevationAt, 800.0, 0.0));
}

// A camera below sea level, above a depression deeper still (low over the Dead Sea): the march
// starts just under the camera, not at sea level above it, and finds the floor.
TEST(TerrainElevationIndex, PickFromACameraBelowSeaLevel) {
    Transform transform;
    transform.resize({256, 256});
    transform.jumpTo(
        CameraOptions().withCenter(innsbruck).withZoom(17.0).withBearing(0.0).withPitch(60.0).withCenterAltitude(
            -430.0));
    const TransformState state = transform.getState();
    const auto camera = state.getFreeCameraOptions().getLocation();
    ASSERT_TRUE(camera);
    ASSERT_LT(camera->altitude, 0.0);
    ASSERT_GT(camera->altitude, -430.0);
    const ScreenCoordinate pixel{128.0, 160.0};
    // Ground just behind the camera stands above it, which a march started over the camera samples.
    // The index's highest point is never under sea level, so the march starts under the camera.
    const auto elevationAt = [&](const LatLng& latLng) -> std::optional<double> {
        return latLng.latitude() < camera->location.latitude() ? -300.0 : -430.0;
    };

    const auto picked = pickTerrainSurface(state, pixel, elevationAt, 0.0, -430.0);
    ASSERT_TRUE(picked);
    EXPECT_NEAR(picked->latitude(), latitudeAt(state, pixel, -430.0), 1e-5);
}

// A height deeper than any ocean floor is a bad or no-data value: it does not lower the index's
// lowest point, which would spread the march below sea level over kilometres and step over ground.
TEST(TerrainElevationIndex, LowestPointIgnoresHeightsBelowTheOceanFloor) {
    const auto world = Projection::project(innsbruck, 4);
    const UnwrappedTileID child(4, static_cast<uint32_t>(world.x), static_cast<uint32_t>(world.y));
    // Terrarium: R * 256 + G + B / 256 - 32768. Every pixel -430 m (32338 = 126 * 256 + 82), one
    // at -32767.99 m: next to Terrarium's no-data value, which DEMData itself already reads as 0
    PremultipliedImage image({demTileSize, demTileSize});
    for (uint32_t i = 0; i < demTileSize * demTileSize; ++i) {
        uint8_t* px = image.data.get() + i * 4;
        px[0] = 126;
        px[1] = 82;
        px[2] = 0;
        px[3] = 255;
    }
    image.data[0] = 0;
    image.data[1] = 0;
    image.data[2] = 1;
    const DEMData dem(image, Tileset::RasterEncoding::Terrarium);
    ASSERT_LT(dem.getElevation(0, 0), TerrainElevationIndex::lowestGroundMeters);
    TerrainElevationIndex index({{child, std::make_shared<const TerrainElevationIndex::Grid>(dem)}}, 1.0f);
    EXPECT_NEAR(index.getMinElevation(), -430.0, 0.01);
}

// A cliff that rises above sea level in front of a depression still wins: the march above sea level
// is the one a terrain without a depression gets.
TEST(TerrainElevationIndex, PickFindsARidgeInFrontOfGroundBelowSeaLevel) {
    const TransformState state = pitchedNorthUp(12.0, 65.0);
    const ScreenCoordinate pixel{128.0, 100.0};
    const double cliff = 300.0;
    const double shore = -430.0;
    // The cliff ends halfway between where the ray reaches its top and where it reaches sea level
    const double edge = 0.5 * (latitudeAt(state, pixel, cliff) + latitudeAt(state, pixel, 0.0));
    const auto elevationAt = [&](const LatLng& latLng) -> std::optional<double> {
        return latLng.latitude() <= edge ? cliff : shore;
    };
    const auto picked = pickTerrainSurface(state, pixel, elevationAt, cliff, shore);
    ASSERT_TRUE(picked);
    EXPECT_NEAR(picked->latitude(), latitudeAt(state, pixel, cliff), 1e-4);
}

// A ridge the ray passes through only within one of the march's steps is found when the march
// starts at the highest terrain. Started from just below the camera, ~10 km up, the 64 steps are
// ~160 m apart: one lands in front of the ridge and the next behind it, and the pick lands on the
// sea-level ground beyond.
TEST(TerrainElevationIndex, PickDoesNotStepOverAThinRidge) {
    const TransformState state = pitchedNorthUp(9.0, 75.0);
    const ScreenCoordinate pixel{128.0, 60.0};
    // The heights the march from the camera samples are top * (1 - i / 64); put the ray's stretch
    // inside the ridge between two of them, around 1000 m up
    const double top = state.getFreeCameraOptions().getLocation()->altitude * 0.999;
    const double step = top / 64.0;
    const double above = std::ceil(1000.0 / step) * step;
    const double windowTop = above - 0.25 * step;
    const double windowBottom = above - 0.75 * step;
    const double ridge = windowTop + 10.0;
    const double nearEdge = latitudeAt(state, pixel, windowTop);
    const double farEdge = latitudeAt(state, pixel, windowBottom);
    ASSERT_LT(nearEdge, farEdge);
    const auto elevationAt = [&](const LatLng& latLng) -> std::optional<double> {
        return latLng.latitude() >= nearEdge && latLng.latitude() <= farEdge ? ridge : 0.0;
    };

    const auto picked = pickTerrainSurface(state, pixel, elevationAt, ridge, 0.0);
    ASSERT_TRUE(picked);
    EXPECT_NEAR(picked->latitude(), nearEdge, 0.25 * (farEdge - nearEdge));

    const auto fromTheCamera = pickTerrainSurface(
        state, pixel, elevationAt, std::numeric_limits<double>::infinity(), 0.0);
    ASSERT_TRUE(fromTheCamera);
    EXPECT_GT(fromTheCamera->latitude(), farEdge);
}

// The DEM source keeps the coarser ancestors of its cover that have already loaded, for layers that
// draw from shallower tiles, but never requests them: that fetched up to eight extra levels and made
// still renders wait for them. Over a source with maxzoom 2, only z2 tiles are asked for.
TEST(TerrainElevationIndex, DEMAncestorsAreNotRequested) {
    TerrainProjectionTest test;
    std::set<uint8_t> requested;
    test.fileSource->tileResponse = [&](const Resource& resource) {
        if (resource.tileData) {
            requested.insert(resource.tileData->z);
        }
        Response res;
        res.data = std::make_shared<std::string>(test.tile);
        return res;
    };
    test.map.jumpTo(CameraOptions().withZoom(10.0));
    test.render(4);
    ASSERT_TRUE(test.map.getTerrainElevation(innsbruck));
    EXPECT_EQ(std::set<uint8_t>{2}, requested);
}

// Across the antimeridian a point is projected unwrapped for the shortest path to the centre, so its
// height has to come from the DEM tiles drawn there, the next world's (wrap 1), not the wrapped
// longitude's tile in this world, which is not loaded.
TEST(TerrainElevationIndex, ProjectionOnTerrainAcrossTheAntimeridian) {
    TerrainProjectionTest test;
    const LatLng centre{-16.5, 179.95};
    test.map.jumpTo(CameraOptions().withCenter(centre).withZoom(10.0));
    test.render(4);
    ASSERT_TRUE(test.map.getTerrainElevation(centre));

    const LatLng east{-16.5, -179.95}; // just across the line, as a wrapped longitude
    LatLng unwrapped = east;
    unwrapped.unwrapForShortestPath(centre);
    const ScreenCoordinate onSurface = test.map.pixelForLatLngOnTerrain(east);
    const ScreenCoordinate atHeight = test.map.pixelForLatLng(unwrapped, plateauMeters);
    EXPECT_NEAR(onSurface.x, atHeight.x, 0.5);
    EXPECT_NEAR(onSurface.y, atHeight.y, 0.5);
}

namespace {

// A plateau DEM to z8 under a point symbol whose GeoJSON source stops at z6, so at map zoom 11 the
// symbol tile (z6) is shallower than the DEM cover (z8) and, since ancestors are never requested, no
// DEM tile covers it whole. (z6 keeps the point's tile quantisation to ~2 px at z11.)
const char* symbolOnTerrainStyle = R"STYLE({
  "version": 8,
  "sources": {
    "dem": {
      "type": "raster-dem",
      "tiles": ["http://example.com/{z}-{x}-{y}.png"],
      "encoding": "mapbox",
      "maxzoom": 8,
      "tileSize": 64
    },
    "pins": {
      "type": "geojson",
      "maxzoom": 6,
      "data": {"type": "Feature", "properties": {}, "geometry": {"type": "Point", "coordinates": [11.42, 47.28]}}
    }
  },
  "terrain": {"source": "dem", "exaggeration": 1.0},
  "layers": [{"id": "pin", "type": "symbol", "source": "pins", "layout": {"icon-image": "dot"}}]
})STYLE";

} // namespace

// Placement projects the collision boxes at the terrain height, so a symbol over the plateau is
// found where it is drawn on the surface and not at its sea-level position. The symbol's tile has
// no DEM tile covering it whole, so this also needs the sampler's per-point fallback to the deeper
// DEM tiles.
TEST(TerrainElevationIndex, SymbolCollisionBoxesSitOnTheTerrain) {
    TerrainProjectionTest test;
    test.map.getStyle().loadJSON(symbolOnTerrainStyle);
    test.map.getStyle().addImage(std::make_unique<style::Image>("dot", PremultipliedImage({8, 8}), 1.0f));
    test.map.jumpTo(CameraOptions().withCenter(innsbruck).withZoom(11.0).withPitch(60.0));
    test.render(6);
    ASSERT_TRUE(test.map.getTerrainElevation(innsbruck));

    const LatLng pin{47.28, 11.42};
    const ScreenCoordinate onSurface = test.map.pixelForLatLngOnTerrain(pin);
    const ScreenCoordinate atSeaLevel = test.map.pixelForLatLng(pin);
    // Far enough apart that an 8 px icon (with its collision padding) cannot cover both
    ASSERT_GT(std::hypot(onSurface.x - atSeaLevel.x, onSurface.y - atSeaLevel.y), 20.0);

    const RenderedQueryOptions options{std::vector<std::string>{"pin"}};
    EXPECT_EQ(1u, test.frontend.getRenderer()->queryRenderedFeatures(onSurface, options).size());
    EXPECT_EQ(0u, test.frontend.getRenderer()->queryRenderedFeatures(atSeaLevel, options).size());
}

namespace {

// Two z10 DEM columns either side of a tile edge: 2000 m to the west of it, sea level to the east.
// The glyph source stops at z10 too, so each symbol tile has exactly one DEM tile of its own.
constexpr int edgeTileX = 545;
constexpr double westMeters = 2000.0;

std::string labelAcrossTheEdgeStyle(const LatLng& from, const LatLng& to) {
    const auto coordinate = [](const LatLng& latLng) {
        return "[" + std::to_string(latLng.longitude()) + ", " + std::to_string(latLng.latitude()) + "]";
    };
    return R"STYLE({
  "version": 8,
  "glyphs": "http://example.com/{fontstack}/{range}.pbf",
  "sources": {
    "dem": {
      "type": "raster-dem",
      "tiles": ["http://example.com/{z}-{x}-{y}.png"],
      "encoding": "mapbox",
      "maxzoom": 10,
      "tileSize": 64
    },
    "road": {
      "type": "geojson",
      "maxzoom": 10,
      "data": {"type": "Feature", "properties": {}, "geometry": {"type": "LineString", "coordinates": [)STYLE" +
           coordinate(from) + ", " + coordinate(to) + R"STYLE(]}}
    }
  },
  "terrain": {"source": "dem", "exaggeration": 1.0},
  "layers": [{
    "id": "label",
    "type": "symbol",
    "source": "road",
    "layout": {
      "symbol-placement": "line-center",
      "text-field": "ABCDEFGHIJKLMNOP",
      "text-font": ["Open Sans Regular"],
      "text-size": 12
    }
  }]
})STYLE";
}

} // namespace

// A line label's collision circles run past its tile's edge, and so past the edge of the DEM tile it
// samples. There they take the neighbouring DEM tile's height rather than the height at the edge
// they left: with a cliff at the edge, the part of the label past it is found on the low ground it is
// drawn on.
TEST(TerrainElevationIndex, LineLabelPastTheTileEdgeSitsOnTheNeighbouringTile) {
    util::RunLoop loop;
    auto fileSource = std::make_shared<StubFileSource>(ResourceOptions::Default(), ClientOptions());
    const std::string high = encodePNG(makeDEMImage(westMeters));
    const std::string low = encodePNG(makeDEMImage(0.0));
    fileSource->tileResponse = [&](const Resource& resource) {
        Response res;
        res.data = std::make_shared<std::string>(resource.tileData && resource.tileData->x < edgeTileX ? high : low);
        return res;
    };
    fileSource->glyphsResponse = [](const Resource&) {
        Response res;
        res.data = std::make_shared<std::string>(util::read_file("test/fixtures/resources/glyphs.pbf"));
        return res;
    };
    HeadlessFrontend frontend{{512, 512}, 1};
    MapAdapter map(frontend,
                   MapObserver::nullObserver(),
                   fileSource,
                   MapOptions().withMapMode(MapMode::Static).withSize(frontend.getSize()));
    map.setCenterClampedToGround(false);

    // The label is centred 25 px west of the edge at z11 and about 120 px long, so its east end
    // runs well past the edge. The line reaches less far east than west, so the eastern tile's
    // share of it centres outside that tile and gives it no label of its own.
    const double edgeLongitude = edgeTileX / 1024.0 * 360.0 - 180.0;
    const double degreesPerPixel = 360.0 / (512.0 * 2048.0);
    const double latitude = 47.2692;
    const LatLng edge{latitude, edgeLongitude};
    map.getStyle().loadJSON(labelAcrossTheEdgeStyle({latitude, edgeLongitude - 150.0 * degreesPerPixel},
                                                    {latitude, edgeLongitude + 100.0 * degreesPerPixel}));
    map.jumpTo(CameraOptions().withCenter(edge).withZoom(11.0).withPitch(60.0));
    for (int i = 0; i < 6; ++i) {
        loop.runOnce();
        frontend.render(map);
    }
    ASSERT_TRUE(map.getTerrainElevation(edge));

    // 20 px past the edge, on the sea-level side. Clamped to the edge, this part of the label was
    // found at the western tile's height instead, 70 px up the screen.
    const LatLng pastTheEdge{latitude, edgeLongitude + 20.0 * degreesPerPixel};
    ASSERT_NEAR(0.0, map.getTerrainElevation(pastTheEdge).value_or(-1.0), 1.0);
    const ScreenCoordinate onSurface = map.pixelForLatLngOnTerrain(pastTheEdge);
    const ScreenCoordinate atTheWesternHeight = map.pixelForLatLng(pastTheEdge, westMeters);
    ASSERT_GT(std::hypot(onSurface.x - atTheWesternHeight.x, onSurface.y - atTheWesternHeight.y), 20.0);

    const RenderedQueryOptions options{std::vector<std::string>{"label"}};
    EXPECT_EQ(1u, frontend.getRenderer()->queryRenderedFeatures(onSurface, options).size());
    EXPECT_EQ(0u, frontend.getRenderer()->queryRenderedFeatures(atTheWesternHeight, options).size());
}

namespace {

// Terrain-RGB tile of a ramp that climbs to the north, 100 m for each DEM row (about 12 degrees at
// z10): 3000 m at `baseRow`, a row of the zoom 10 world (64 rows to a tile), and held between 0 and
// 6000 m further out.
std::string makeSlopeTile(const Resource& resource, double baseRow) {
    const auto& id = *resource.tileData;
    const double rowsPerTileRow = std::pow(2.0, 10.0 - id.z);
    PremultipliedImage image({demTileSize, demTileSize});
    for (uint32_t row = 0; row < demTileSize; ++row) {
        const double worldRow = (id.y * double(demTileSize) + row + 0.5) * rowsPerTileRow;
        const double metres = std::clamp(3000.0 - (worldRow - baseRow) * 100.0, 0.0, 6000.0);
        const auto encoded = static_cast<uint32_t>(std::lround((metres + 10000.0) * 10.0));
        for (uint32_t col = 0; col < demTileSize; ++col) {
            uint8_t* px = image.data.get() + (row * demTileSize + col) * 4;
            px[0] = static_cast<uint8_t>((encoded >> 16) & 0xFF);
            px[1] = static_cast<uint8_t>((encoded >> 8) & 0xFF);
            px[2] = static_cast<uint8_t>(encoded & 0xFF);
            px[3] = 255;
        }
    }
    return encodePNG(image);
}

// A DEM to z10 and a small square of fill around the point it is asked to draw at.
std::string patchOnTerrainStyle(const LatLng& at) {
    const auto corner = [&](double dLon, double dLat) {
        return "[" + std::to_string(at.longitude() + dLon) + ", " + std::to_string(at.latitude() + dLat) + "]";
    };
    return R"STYLE({
  "version": 8,
  "sources": {
    "dem": {
      "type": "raster-dem",
      "tiles": ["http://example.com/{z}-{x}-{y}.png"],
      "encoding": "mapbox",
      "maxzoom": 10,
      "tileSize": 64
    },
    "patch": {
      "type": "geojson",
      "data": {"type": "Feature", "properties": {}, "geometry": {"type": "Polygon", "coordinates": [[)STYLE" +
           corner(-0.002, -0.0014) + ", " + corner(0.002, -0.0014) + ", " + corner(0.002, 0.0014) + ", " +
           corner(-0.002, 0.0014) + ", " + corner(-0.002, -0.0014) + R"STYLE(]]}}
    }
  },
  "terrain": {"source": "dem", "exaggeration": 1.0},
  "layers": [{"id": "patch", "type": "fill", "source": "patch", "paint": {"fill-color": "red"}}]
})STYLE";
}

} // namespace

// A tap on the terrain queries the features under the ground it hit, not under the sea-level point
// the same pixel's ray reaches. On a slope the ground under a pixel is neither the height of the
// view's centre nor a plateau's, so the pick must follow the surface between them.
TEST(TerrainElevationIndex, QueryingFeaturesPicksTheSlopeUnderThePixel) {
    TerrainProjectionTest test;
    const double baseRow = Projection::project(innsbruck, 10).y * demTileSize;
    test.fileSource->tileResponse = [baseRow](const Resource& resource) {
        Response res;
        res.data = std::make_shared<std::string>(makeSlopeTile(resource, baseRow));
        return res;
    };
    // On the slope 4 km north of the centre
    const LatLng patch{innsbruck.latitude() + 0.04, innsbruck.longitude()};
    test.map.getStyle().loadJSON(patchOnTerrainStyle(patch));
    test.map.jumpTo(CameraOptions().withCenter(innsbruck).withZoom(10.0).withPitch(60.0));
    test.render(8);

    const auto height = test.map.getTerrainElevation(patch);
    const auto centreHeight = test.map.getTerrainElevation(innsbruck);
    ASSERT_TRUE(height);
    ASSERT_TRUE(centreHeight);
    // It is a slope: the patch sits well above the centre
    ASSERT_GT(*height - *centreHeight, 500.0);

    const ScreenCoordinate onSurface = test.map.pixelForLatLngOnTerrain(patch);
    const ScreenCoordinate atSeaLevel = test.map.pixelForLatLng(patch);
    const ScreenCoordinate atCentreHeight = test.map.pixelForLatLng(patch, *centreHeight);
    // Each candidate pixel is further from the next than the patch is wide
    ASSERT_GT(std::hypot(onSurface.x - atSeaLevel.x, onSurface.y - atSeaLevel.y), 20.0);
    ASSERT_GT(std::hypot(onSurface.x - atCentreHeight.x, onSurface.y - atCentreHeight.y), 10.0);

    const RenderedQueryOptions options{std::vector<std::string>{"patch"}};
    auto* renderer = test.frontend.getRenderer();
    EXPECT_EQ(1u, renderer->queryRenderedFeatures(onSurface, options).size());
    EXPECT_EQ(0u, renderer->queryRenderedFeatures(atSeaLevel, options).size());
    EXPECT_EQ(0u, renderer->queryRenderedFeatures(atCentreHeight, options).size());
}

// The mesh tile under a location decides the height: its vertices sit at the corners of its cells,
// each with the DEM's height there, and between them it is linear on two triangles a cell, split
// from the top-right to the bottom-left corner. A z3 mesh tile over a 256 px z2 DEM tile has a cell
// for every DEM pixel. In a pit one pixel deep and 100 m down, each corner of the pit's cell takes the
// mean of the four pixels around it, 75 m, and so does the whole cell; the DEM has 0 at the pixel's
// centre.
TEST(TerrainElevationIndex, AnswersTheGroundTheMeshDraws) {
    constexpr uint32_t dim = 256;
    constexpr uint32_t pit = 100;
    PremultipliedImage image({dim, dim});
    for (uint32_t y = 0; y < dim; ++y) {
        for (uint32_t x = 0; x < dim; ++x) {
            // Terrarium: R * 256 + G - 32768
            const uint32_t value = (x == pit && y == pit ? 0 : 100) + 32768;
            uint8_t* px = image.data.get() + (y * dim + x) * 4;
            px[0] = static_cast<uint8_t>(value >> 8);
            px[1] = static_cast<uint8_t>(value & 0xFF);
            px[2] = 0;
            px[3] = 255;
        }
    }
    const DEMData dem(image, Tileset::RasterEncoding::Terrarium);
    const auto grid = std::make_shared<const TerrainElevationIndex::Grid>(dem);
    const UnwrappedTileID demTile(2, 2, 1);
    // DEM pixel coordinates of tile 2/2/1 to a location
    const auto at = [&](double x, double y) {
        return Projection::unproject(Point<double>{2.0 + x / dim, 1.0 + y / dim} * util::tileSize_D, 4.0);
    };
    const LatLng pitCentre = at(pit + 0.5, pit + 0.5);

    // Without a mesh tile there, the DEM's own height
    const TerrainElevationIndex demOnly({{demTile, grid}}, 1.0f);
    EXPECT_NEAR(*demOnly.getElevation(pitCentre), 0.0, 1e-6);

    // The z3 tile 2/2/1's top-left child holds the pit (pixel 100 of 256 is in its first half)
    const TerrainElevationIndex index({{demTile, grid}}, 2.0f, {UnwrappedTileID(3, 4, 2)});
    EXPECT_NEAR(*index.getElevation(pitCentre), 75.0 * 2.0, 1e-6);
    EXPECT_NEAR(*index.getElevation(at(pit + 0.1, pit + 0.8)), 75.0 * 2.0, 1e-6);
    // The cell east of the pit's: its west corners 75 m, its east ones 100 m
    EXPECT_NEAR(*index.getElevation(at(pit + 1.25, pit + 0.5)), (75.0 + 25.0 * 0.25) * 2.0, 1e-6);
    // The cell south-east of the pit's: its top-left corner 75 m, the others 100 m, so the triangle
    // with the top-left corner is lower where it reaches
    EXPECT_NEAR(*index.getElevation(at(pit + 1.25, pit + 1.25)), (75.0 + 25.0 * 0.5) * 2.0, 1e-6);
    EXPECT_NEAR(*index.getElevation(at(pit + 1.75, pit + 1.75)), 100.0 * 2.0, 1e-6);
    // Outside the mesh tile, the DEM's height
    EXPECT_NEAR(*index.getElevation(at(200.5, 200.5)), 100.0 * 2.0, 1e-6);
}

namespace {

// The terrain mesh has 128 cells a side, so a mesh tile one zoom past a 256 px DEM has a vertex for
// every DEM pixel, at its corners: a DEM pixel's height sits at its centre (between the vertices),
// and a vertex takes the mean of the four pixels around it. Over a valley one pixel wide the drawn
// ground stands well above the valley's floor, while the DEM, sampled at the pixel's centre, has the
// floor. A 256 px Terrarium DEM to z13, as AWS Terrain Tiles: a valley running east to west along
// one z13 pixel row, its sides rising 40 m a pixel to 400 m over a 1000 m floor.
constexpr uint32_t valleyTileSize = 256;
constexpr double valleyFloor = 1000.0;
constexpr double valleyRise = 40.0;

double valleyHeight(double rowAtZ13, double floorRow) {
    return valleyFloor + std::min(valleyRise * std::abs(rowAtZ13 - floorRow), 400.0);
}

std::string makeValleyTile(const Resource& resource, double floorRow) {
    int z = 0, x = 0, y = 0;
    const auto name = resource.url.substr(resource.url.rfind('/') + 1);
    EXPECT_EQ(std::sscanf(name.c_str(), "%d-%d-%d.png", &z, &x, &y), 3) << resource.url;
    PremultipliedImage image({valleyTileSize, valleyTileSize});
    for (uint32_t j = 0; j < valleyTileSize; ++j) {
        // The z13 pixel row of this pixel's centre, a whole number at a z13 pixel's centre
        const double row = (y + (j + 0.5) / valleyTileSize) * std::exp2(13 - z) * valleyTileSize - 0.5;
        // Terrarium: R * 256 + G + B / 256 - 32768
        const double value = valleyHeight(row, floorRow) + 32768.0;
        const auto whole = static_cast<uint32_t>(value);
        for (uint32_t i = 0; i < valleyTileSize; ++i) {
            uint8_t* px = image.data.get() + (j * valleyTileSize + i) * 4;
            px[0] = static_cast<uint8_t>(whole >> 8);
            px[1] = static_cast<uint8_t>(whole & 0xFF);
            px[2] = static_cast<uint8_t>((value - whole) * 256.0);
            px[3] = 255;
        }
    }
    return encodePNG(image);
}

// Blue sky behind the terrain, and red ground: a polygon draped over the terrain, which shows on its
// underside too.
const char* valleyStyle = R"STYLE({
  "version": 8,
  "sources": {
    "dem": {
      "type": "raster-dem",
      "tiles": ["http://example.com/{z}-{x}-{y}.png"],
      "encoding": "terrarium",
      "maxzoom": 13,
      "tileSize": 256
    },
    "ground": {
      "type": "geojson",
      "data": {"type": "Polygon", "coordinates": [[[-122, 37], [-118, 37], [-118, 40], [-122, 40], [-122, 37]]]}
    }
  },
  "terrain": {"source": "dem", "exaggeration": 1.0},
  "layers": [
    {"id": "sky", "type": "background", "paint": {"background-color": "rgb(0, 0, 255)"}},
    {"id": "ground", "type": "fill", "source": "ground", "paint": {"fill-color": "rgb(255, 0, 0)", "fill-antialias": false}}
  ]
})STYLE";

} // namespace

// A DEM tile that has loaded answers the height read whether or not the mesh tile drawn for the spot
// exists yet, so a read is never empty while only the mesh lags behind the DEM.
TEST(TerrainElevationIndex, ADEMTileAnswersBeforeItsMeshTileIsBuilt) {
    const UnwrappedTileID demTile(2, 2, 1); // covers Innsbruck at z2
    const auto grid = makeGrid(1234.0);

    // No mesh tile at all
    const TerrainElevationIndex none({{demTile, grid}}, 1.0f);
    ASSERT_TRUE(none.getElevation(innsbruck));
    EXPECT_NEAR(*none.getElevation(innsbruck), 1234.0, 0.01);

    // A mesh tile elsewhere
    const TerrainElevationIndex elsewhere({{demTile, grid}}, 1.0f, {UnwrappedTileID(3, 0, 0)});
    ASSERT_TRUE(elsewhere.getElevation(innsbruck));
    EXPECT_NEAR(*elsewhere.getElevation(innsbruck), 1234.0, 0.01);

    // A coarser mesh tile over the spot while the finer DEM tile is the one that has loaded: the mesh
    // tile cannot draw from a DEM tile deeper than itself, and the read must not go empty
    const TerrainElevationIndex coarser({{demTile, grid}}, 1.0f, {UnwrappedTileID(1, 1, 0)});
    ASSERT_TRUE(coarser.getElevation(innsbruck));
    EXPECT_NEAR(*coarser.getElevation(innsbruck), 1234.0, 0.01);
}

// A photo preview's eye at a person's height over the ground, set by the height the map reads there
// (getTerrainElevation) plus half a meter, as an app does it. In a valley one DEM pixel wide the
// ground the mesh draws stands meters over the DEM's floor, so an eye half a meter over the floor's
// height was under the drawn ground, and looking level along the valley it saw the ground from
// underneath in the top half of the view, where the sky is. The height read has to be the drawn
// ground's.
TEST(TerrainElevationIndex, AnEyeHalfAMetreOverTheHeightReadIsOverTheDrawnGround) {
    util::RunLoop loop;
    auto fileSource = std::make_shared<StubFileSource>(ResourceOptions::Default(), ClientOptions());
    // The valley's floor on the z13 pixel row through 38.7 N
    const double floorRow = std::round(Projection::project(LatLng{38.7, -120.0}, 13).y * valleyTileSize - 0.5);
    fileSource->tileResponse = [floorRow](const Resource& resource) {
        Response res;
        res.data = std::make_shared<std::string>(makeValleyTile(resource, floorRow));
        return res;
    };
    constexpr uint32_t size = 256;
    HeadlessFrontend frontend{{size, size}, 1};
    MapAdapter map(frontend,
                   MapObserver::nullObserver(),
                   fileSource,
                   MapOptions().withMapMode(MapMode::Static).withSize(frontend.getSize()));
    map.getStyle().loadJSON(valleyStyle);
    map.setBounds(BoundOptions().withMaxPitch(179));
    // The app holds the eye where it puts it
    map.setCenterClampedToGround(false);

    // The eye on the floor's pixel row, a third of the way into a pixel from its west edge, looking
    // level east along the valley. At zoom 13 the mesh tile under it is z14 or z13 (no deeper than
    // the cover asks), with its vertices on the corners of the DEM pixels.
    const LatLng eye = Projection::unproject(
        Point<double>{
            (std::floor(Projection::project(LatLng{38.7, -120.0}, 13).x * valleyTileSize) + 0.33) / valleyTileSize,
            (floorRow + 0.5) / valleyTileSize} *
            util::tileSize_D,
        8192.0);
    constexpr double zoom = 13.0;
    const double scale = std::exp2(zoom);
    constexpr double fieldOfView = 40.0;
    const double cameraToCenter = 0.5 * size / std::tan(fieldOfView * std::numbers::pi / 360.0);
    const LatLng center = Projection::unproject(Projection::project(eye, scale) + Point<double>{cameraToCenter, 0.0},
                                                scale);
    const auto lookFrom = [&](double eyeMeters) {
        map.jumpTo(CameraOptions()
                       .withFov(fieldOfView)
                       .withCenter(center)
                       .withCenterAltitude(eyeMeters)
                       .withZoom(zoom)
                       .withPitch(90.0)
                       .withBearing(90.0));
        return frontend.render(map).image;
    };

    // Each new view brings in its own mesh: read again until the height under the eye holds
    PremultipliedImage image = lookFrom(valleyFloor + 400.0);
    std::optional<double> ground;
    for (int i = 0; i < 8; ++i) {
        const auto read = map.getTerrainElevation(eye);
        ASSERT_TRUE(read);
        const bool held = ground && std::abs(*read - *ground) < 0.01;
        ground = read;
        image = lookFrom(*ground + 0.5);
        if (held) {
            break;
        }
    }
    const auto location = map.getFreeCameraOptions().getLocation();
    ASSERT_TRUE(location);
    ASSERT_NEAR(location->altitude, *ground + 0.5, 0.01);
    ASSERT_NEAR(location->location.latitude(), eye.latitude(), 1e-6);
    ASSERT_NEAR(location->location.longitude(), eye.longitude(), 1e-6);

    // Level, the horizon is the middle row. The middle columns of the view's top 40 percent look up
    // the valley, over its floor and between its sides, and must be sky: clear, as the background
    // colors only the ground over terrain.
    int red = 0;
    int sky = 0;
    for (uint32_t y = 0; y < size * 4 / 10; ++y) {
        for (uint32_t x = size / 2 - 4; x < size / 2 + 4; ++x) {
            const uint8_t* px = image.data.get() + (y * size + x) * 4;
            red += px[0] > 200 && px[2] < 60 ? 1 : 0;
            sky += px[3] == 0 ? 1 : 0;
        }
    }
    EXPECT_EQ(red, 0) << "ground over the eye (" << sky << " sky pixels), the eye at " << location->altitude
                      << " m, the height read " << *ground << " m";
    EXPECT_GT(sky, 0);
}
