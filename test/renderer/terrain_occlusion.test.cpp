#include <mln/test/util.hpp>
#include <mln/test/stub_file_source.hpp>
#include <mln/test/map_adapter.hpp>

#include <mln/gfx/backend_scope.hpp>
#include <mln/gfx/context.hpp>
#include <mln/gfx/headless_frontend.hpp>
#include <mln/layermanager/layer_manager.hpp>
#include <mln/map/bound_options.hpp>
#include <mln/map/camera.hpp>
#include <mln/map/map_options.hpp>
#include <mln/map/mode.hpp>
#include <mln/style/image.hpp>
#include <mln/style/style.hpp>
#include <mln/util/image.hpp>
#include <mln/util/projection.hpp>
#include <mln/util/run_loop.hpp>

#include <algorithm>
#include <cmath>
#include <string>
#include <utility>
#include <vector>

using namespace mln;

namespace {

// Symbol occlusion behind 3D terrain, checked in pixels on a scene whose DEM is generated here, so
// it does not depend on fixture tiles (the terrain/occlusion-debug render test asks for DEM tiles
// no fixture set has). A flat plain at sea level with a 3000 m ridge across it 2-3 km north of the
// centre; the camera looks north at pitch 60 from ~5 km up. One red icon stands at the centre, in
// front of the ridge, and one 5 km north, behind it: the line of sight to it passes the ridge
// about 1 km up, so the depth pass must hide it.
constexpr double centreLat = 46.0;
constexpr double centreLon = 10.0;
constexpr double metresPerDegreeLat = 111195.0;
constexpr double ridgeSouthLat = centreLat + 2000.0 / metresPerDegreeLat;
constexpr double ridgeNorthLat = centreLat + 3000.0 / metresPerDegreeLat;
constexpr double ridgeMetres = 3000.0;
constexpr double behindLat = centreLat + 5000.0 / metresPerDegreeLat;
constexpr uint32_t demTileSize = 256;

// Terrain-RGB: elevation = -10000 + (R * 65536 + G * 256 + B) * 0.1
void encodeHeight(uint8_t* px, double metres) {
    const auto value = static_cast<uint32_t>(std::lround((metres + 10000.0) * 10.0));
    px[0] = static_cast<uint8_t>(value >> 16);
    px[1] = static_cast<uint8_t>((value >> 8) & 0xff);
    px[2] = static_cast<uint8_t>(value & 0xff);
    px[3] = 255;
}

template <class Elevation>
std::string makeDEMTile(const CanonicalTileID& id, Elevation elevation) {
    PremultipliedImage image({demTileSize, demTileSize});
    const double tiles = std::pow(2.0, id.z);
    for (uint32_t y = 0; y < demTileSize; ++y) {
        // Latitude of the texel row's centre
        const double worldY = (id.y + (y + 0.5) / demTileSize) / tiles;
        const double lat = util::rad2deg(std::atan(std::sinh(M_PI * (1.0 - 2.0 * worldY))));
        const double metres = elevation(lat);
        for (uint32_t x = 0; x < demTileSize; ++x) {
            encodeHeight(image.data.get() + (y * demTileSize + x) * 4, metres);
        }
    }
    return encodePNG(image);
}

std::string makeRidgeTile(const CanonicalTileID& id, double groundMetres = 0.0) {
    return makeDEMTile(id, [groundMetres](double lat) {
        return groundMetres + (lat >= ridgeSouthLat && lat <= ridgeNorthLat ? ridgeMetres : 0.0);
    });
}

const std::string occlusionStyle = R"STYLE({
  "version": 8,
  "sources": {
    "dem": {
      "type": "raster-dem",
      "tiles": ["http://example.com/{z}-{x}-{y}.png"],
      "encoding": "mapbox",
      "maxzoom": 12,
      "tileSize": 256
    },
    "icons": {
      "type": "geojson",
      "data": {
        "type": "FeatureCollection",
        "features": [
          {"type": "Feature", "properties": {}, "geometry": {"type": "Point", "coordinates": [10.0, 46.0]}},
          {"type": "Feature", "properties": {}, "geometry": {"type": "Point", "coordinates": [10.0, BEHIND_LAT]}}
        ]
      }
    }
  },
  "terrain": {"source": "dem", "exaggeration": 1.0},
  "layers": [
    {"id": "background", "type": "background", "paint": {"background-color": "white"}},
    {"id": "icons", "type": "symbol", "source": "icons",
     "layout": {"icon-image": "dot", "icon-allow-overlap": true, "icon-ignore-placement": true}}
  ]
})STYLE";

// Whether any pixel within `radius` of `point` is the icons' red
bool redNear(const PremultipliedImage& image, const ScreenCoordinate& point, int radius) {
    for (int dy = -radius; dy <= radius; ++dy) {
        for (int dx = -radius; dx <= radius; ++dx) {
            const int x = static_cast<int>(std::lround(point.x)) + dx;
            const int y = static_cast<int>(std::lround(point.y)) + dy;
            if (x < 0 || y < 0 || std::cmp_greater_equal(x, image.size.width) ||
                std::cmp_greater_equal(y, image.size.height)) {
                continue;
            }
            const uint8_t* px = image.data.get() + (static_cast<size_t>(y) * image.size.width + x) * 4;
            if (px[0] > 200 && px[1] < 80 && px[2] < 80) {
                return true;
            }
        }
    }
    return false;
}

} // namespace

TEST(TerrainOcclusion, AnIconBehindARidgeIsHidden) {
    util::RunLoop loop;
    auto fileSource = std::make_shared<StubFileSource>(ResourceOptions::Default(), ClientOptions());
    fileSource->tileResponse = [](const Resource& resource) {
        Response res;
        res.data = std::make_shared<std::string>(makeRidgeTile({static_cast<uint8_t>(resource.tileData->z),
                                                                static_cast<uint32_t>(resource.tileData->x),
                                                                static_cast<uint32_t>(resource.tileData->y)}));
        return res;
    };
    HeadlessFrontend frontend{{512, 512}, 1};
    MapAdapter map(frontend,
                   MapObserver::nullObserver(),
                   fileSource,
                   MapOptions().withMapMode(MapMode::Static).withSize(frontend.getSize()));

    std::string style = occlusionStyle;
    style.replace(style.find("BEHIND_LAT"), std::string("BEHIND_LAT").size(), std::to_string(behindLat));
    map.getStyle().loadJSON(style);
    PremultipliedImage dot({12, 12});
    for (uint32_t i = 0; i < 12 * 12; ++i) {
        dot.data[i * 4 + 0] = 255;
        dot.data[i * 4 + 1] = 0;
        dot.data[i * 4 + 2] = 0;
        dot.data[i * 4 + 3] = 255;
    }
    map.getStyle().addImage(std::make_unique<style::Image>("dot", std::move(dot), 1.0f));
    map.jumpTo(
        CameraOptions().withCenter(LatLng{centreLat, centreLon}).withZoom(12.0).withPitch(60.0).withBearing(0.0));

    PremultipliedImage image;
    for (int i = 0; i < 4; ++i) {
        loop.runOnce();
        image = frontend.render(map).image;
    }

    // Both stand on sea-level ground, so their sea-level positions are where they are drawn
    const ScreenCoordinate front = map.pixelForLatLng(LatLng{centreLat, centreLon});
    const ScreenCoordinate behind = map.pixelForLatLng(LatLng{behindLat, centreLon});
    ASSERT_GT(front.y - behind.y, 20.0); // the far icon sits higher up the screen, inside it
    ASSERT_GT(behind.y, 10.0);

    EXPECT_TRUE(redNear(image, front, 4)) << "the icon in front of the ridge is drawn";
    EXPECT_FALSE(redNear(image, behind, 4)) << "the icon behind the ridge is hidden";
}

namespace {

// The same two points drawn as red circles ...
const std::string circleLayer = R"({"id": "icons", "type": "circle", "source": "icons",
     "paint": {"circle-color": "#ff0000", "circle-radius": 6, "circle-opacity": 1}})";

// ... and as a heatmap: a kernel behind the ridge must not add to the density that is drawn
const std::string heatmapLayer = R"JSON({"id": "icons", "type": "heatmap", "source": "icons",
     "paint": {"heatmap-radius": 12, "heatmap-intensity": 8, "heatmap-opacity": 1,
               "heatmap-color": ["interpolate", ["linear"], ["heatmap-density"],
                                 0, "rgba(255,0,0,0)", 0.3, "rgb(255,0,0)", 1, "rgb(255,0,0)"]}})JSON";

// Renders the scene above with `layer` in place of the symbol layer and checks the near point is drawn and the far
// one hidden
void expectOnlyTheNearPointIsDrawn(const std::string& layer, double groundMetres = 0.0) {
    util::RunLoop loop;
    auto fileSource = std::make_shared<StubFileSource>(ResourceOptions::Default(), ClientOptions());
    fileSource->tileResponse = [groundMetres](const Resource& resource) {
        Response res;
        res.data = std::make_shared<std::string>(makeRidgeTile({static_cast<uint8_t>(resource.tileData->z),
                                                                static_cast<uint32_t>(resource.tileData->x),
                                                                static_cast<uint32_t>(resource.tileData->y)},
                                                               groundMetres));
        return res;
    };
    HeadlessFrontend frontend{{512, 512}, 1};
    MapAdapter map(frontend,
                   MapObserver::nullObserver(),
                   fileSource,
                   MapOptions().withMapMode(MapMode::Static).withSize(frontend.getSize()));

    std::string style = occlusionStyle;
    const size_t layerStart = style.find(R"({"id": "icons")");
    const size_t layerEnd = style.find("}}\n  ]", layerStart);
    ASSERT_NE(layerStart, std::string::npos);
    ASSERT_NE(layerEnd, std::string::npos);
    style.replace(layerStart, layerEnd + 2 - layerStart, layer);
    style.replace(style.find("BEHIND_LAT"), std::string("BEHIND_LAT").size(), std::to_string(behindLat));
    map.getStyle().loadJSON(style);
    map.jumpTo(
        CameraOptions().withCenter(LatLng{centreLat, centreLon}).withZoom(12.0).withPitch(60.0).withBearing(0.0));

    PremultipliedImage image;
    for (int i = 0; i < 4; ++i) {
        loop.runOnce();
        image = frontend.render(map).image;
    }

    const ScreenCoordinate front = map.pixelForLatLng(LatLng{centreLat, centreLon}, groundMetres);
    const ScreenCoordinate behind = map.pixelForLatLng(LatLng{behindLat, centreLon}, groundMetres);
    ASSERT_GT(front.y - behind.y, 20.0);
    ASSERT_GT(behind.y, 10.0);

    EXPECT_TRUE(redNear(image, front, 4)) << "the point in front of the ridge is drawn";
    EXPECT_FALSE(redNear(image, behind, 4)) << "the point behind the ridge is hidden";
}

} // namespace

TEST(TerrainOcclusion, ACircleBehindARidgeIsHidden) {
    expectOnlyTheNearPointIsDrawn(circleLayer);
}

TEST(TerrainOcclusion, AHeatmapBehindARidgeIsHidden) {
    expectOnlyTheNearPointIsDrawn(heatmapLayer);
}

// A wide view covers more mesh tiles than the 64 the OpenGL depth pass holds in one uniform block.
// Icons stand in a grid behind the ridge (all hidden by it) and in a row in front of it (all drawn);
// the tiles past the 64th used to lose their depth, so the icons on them showed through the ridge.
namespace {

// With `startInPerformance` the first frames are drawn in the Performance load mode (24 mesh tiles),
// then the map switches to Quality
void expectIconsHiddenWithMoreThan64MeshTiles(bool startInPerformance) {
    util::RunLoop loop;
    auto fileSource = std::make_shared<StubFileSource>(ResourceOptions::Default(), ClientOptions());
    fileSource->tileResponse = [](const Resource& resource) {
        Response res;
        res.data = std::make_shared<std::string>(makeRidgeTile({static_cast<uint8_t>(resource.tileData->z),
                                                                static_cast<uint32_t>(resource.tileData->x),
                                                                static_cast<uint32_t>(resource.tileData->y)}));
        return res;
    };
    constexpr uint32_t viewSize = 2000;
    HeadlessFrontend frontend{{viewSize, viewSize}, 1};
    MapAdapter map(frontend,
                   MapObserver::nullObserver(),
                   fileSource,
                   MapOptions().withMapMode(MapMode::Static).withSize(frontend.getSize()));

    std::vector<LatLng> behindPoints;
    std::vector<LatLng> frontPoints;
    std::string features;
    const auto addPoint = [&](const LatLng& point) {
        features += R"({"type":"Feature","properties":{},"geometry":{"type":"Point","coordinates":[)" +
                    std::to_string(point.longitude()) + "," + std::to_string(point.latitude()) + "]}},";
    };
    for (int i = -4; i <= 4; ++i) {
        for (int j = 0; j < 3; ++j) {
            behindPoints.emplace_back(centreLat + (4600.0 + 700.0 * j) / metresPerDegreeLat, centreLon + 0.02 * i);
            addPoint(behindPoints.back());
        }
        frontPoints.emplace_back(centreLat - 400.0 / metresPerDegreeLat, centreLon + 0.02 * i);
        addPoint(frontPoints.back());
    }
    features.pop_back();
    const std::string style = R"STYLE({"version": 8,
      "sources": {
        "dem": {"type": "raster-dem", "tiles": ["http://example.com/{z}-{x}-{y}.png"], "encoding": "mapbox",
                "maxzoom": 12, "tileSize": 256},
        "icons": {"type": "geojson", "data": {"type": "FeatureCollection", "features": [)STYLE" +
                              features + R"STYLE(]}}},
      "terrain": {"source": "dem", "exaggeration": 1.0},
      "layers": [
        {"id": "background", "type": "background", "paint": {"background-color": "white"}},
        {"id": "icons", "type": "symbol", "source": "icons",
         "layout": {"icon-image": "dot", "icon-allow-overlap": true, "icon-ignore-placement": true}}]})STYLE";
    map.getStyle().loadJSON(style);
    PremultipliedImage dot({12, 12});
    for (uint32_t i = 0; i < 12 * 12; ++i) {
        dot.data[i * 4 + 0] = 255;
        dot.data[i * 4 + 1] = 0;
        dot.data[i * 4 + 2] = 0;
        dot.data[i * 4 + 3] = 255;
    }
    map.getStyle().addImage(std::make_unique<style::Image>("dot", std::move(dot), 1.0f));
    map.jumpTo(
        CameraOptions().withCenter(LatLng{centreLat, centreLon}).withZoom(11.0).withPitch(50.0).withBearing(0.0));

    PremultipliedImage image;
    const auto renderFrames = [&] {
        for (int i = 0; i < 5; ++i) {
            loop.runOnce();
            image = frontend.render(map).image;
        }
    };
    if (startInPerformance) {
        map.setTerrainLoadMode(TerrainLoadMode::Performance);
        renderFrames();
        map.setTerrainLoadMode(TerrainLoadMode::Quality);
    }
    renderFrames();
    int meshTiles = 0;
    int depthTiles = 0;
    {
        gfx::BackendScope guard{*frontend.getBackend()};
        const auto& stats = frontend.getBackend()->getContext().renderingStats();
        meshTiles = stats.numTerrainTiles;
        depthTiles = stats.numTerrainDepthTiles;
    }
    ASSERT_GT(meshTiles, 64) << "the view must need more than one depth drawable's worth of tiles";

    int frontDrawn = 0;
    for (const auto& point : frontPoints) {
        frontDrawn += redNear(image, map.pixelForLatLng(point), 4) ? 1 : 0;
    }
    int behindOnScreen = 0;
    int behindDrawn = 0;
    for (const auto& point : behindPoints) {
        const auto pixel = map.pixelForLatLng(point);
        if (pixel.x < 0 || pixel.y < 0 || pixel.x >= viewSize || pixel.y >= viewSize) {
            continue;
        }
        ++behindOnScreen;
        behindDrawn += redNear(image, pixel, 4) ? 1 : 0;
    }
    EXPECT_EQ(frontDrawn, static_cast<int>(frontPoints.size())) << "the icons in front of the ridge are drawn";
    EXPECT_GT(behindOnScreen, 20);
    EXPECT_EQ(behindDrawn, 0) << "icons behind the ridge are drawn through it, with " << meshTiles << " mesh tiles";
    // The icons do not stand on every tile, so a tile left out of the depth pass is counted here
    EXPECT_EQ(depthTiles, meshTiles) << "every mesh tile is drawn in the depth pass";
}

} // namespace

TEST(TerrainOcclusion, IconsBehindARidgeAreHiddenWithMoreThan64MeshTiles) {
    expectIconsHiddenWithMoreThan64MeshTiles(false);
}

TEST(TerrainOcclusion, EveryMeshTileHasDepthAfterASwitchFromPerformanceToQuality) {
    expectIconsHiddenWithMoreThan64MeshTiles(true);
}

// A horizontal bearing sprite on a slope above the eye still has a well-defined perspective size.
TEST(TerrainOcclusion, UphillLocationIndicatorSpriteKeepsItsWidth) {
    if (!LayerManager::get()->hasLayerType("location-indicator")) {
        GTEST_SKIP() << "no location-indicator layer on this platform";
    }

    util::RunLoop loop;
    auto fileSource = std::make_shared<StubFileSource>(ResourceOptions::Default(), ClientOptions());
    fileSource->tileResponse = [](const Resource& resource) {
        const auto& id = *resource.tileData;
        const auto tile = makeDEMTile(
            {static_cast<uint8_t>(id.z), static_cast<uint32_t>(id.x), static_cast<uint32_t>(id.y)}, [](double lat) {
                return std::clamp(1543.16 + (lat - centreLat) * metresPerDegreeLat * 0.4, 700.0, 1800.0);
            });
        Response response;
        response.data = std::make_shared<std::string>(tile);
        return response;
    };
    HeadlessFrontend frontend{{512, 512}, 1};
    MapAdapter map(frontend,
                   MapObserver::nullObserver(),
                   fileSource,
                   MapOptions().withMapMode(MapMode::Static).withSize(frontend.getSize()));
    map.getStyle().loadJSON(R"({
        "version":8,"sources":{"dem":{"type":"raster-dem","tiles":["http://example.com/{z}-{x}-{y}.png"],
            "tileSize":256,"minzoom":12,"maxzoom":12}},"terrain":{"source":"dem"},
        "layers":[{"id":"background","type":"background","paint":{"background-color":"white"}},
                  {"id":"puck","type":"location-indicator","layout":{"bearing-image":"red-square"},
                   "paint":{"location":[46,10,0],"accuracy-radius":0}}]})");
    constexpr unsigned spriteSize = 32;
    PremultipliedImage square({spriteSize, spriteSize});
    for (std::size_t i = 0; i < square.bytes(); i += 4) {
        square.data[i] = 255;
        square.data[i + 1] = 0;
        square.data[i + 2] = 0;
        square.data[i + 3] = 255;
    }
    map.getStyle().addImage(std::make_unique<style::Image>("red-square", std::move(square), 1.0f));
    map.setBounds(BoundOptions().withMaxPitch(85));
    map.setCenterClampedToGround(false);
    const LatLng anchor{centreLat, centreLon};
    map.jumpTo(CameraOptions().withCenter(anchor).withCenterAltitude(1000).withZoom(14).withPitch(80));

    PremultipliedImage image;
    for (int i = 0; i < 4; ++i) {
        loop.runOnce();
        image = frontend.render(map).image;
    }
    const auto elevation = map.getTerrainElevation(anchor);
    ASSERT_TRUE(elevation);
    const auto eye = map.getFreeCameraOptions().getLocation();
    ASSERT_TRUE(eye);
    ASSERT_GT(*elevation, eye->altitude + 90);

    unsigned left = image.size.width;
    unsigned right = 0;
    for (uint32_t y = 0; y < image.size.height; ++y) {
        for (uint32_t x = 0; x < image.size.width; ++x) {
            const auto* pixel = image.data.get() + (y * image.size.width + x) * 4;
            if (pixel[0] > 200 && pixel[1] < 60 && pixel[2] < 60) {
                left = std::min(left, x);
                right = std::max(right, x);
            }
        }
    }
    ASSERT_LT(left, right) << "no uphill bearing sprite";
    // Default perspective compensation keeps the width near its nominal size at this distance.
    EXPECT_NEAR(right - left + 1, spriteSize, 4);
}

TEST(TerrainOcclusion, LocationIndicatorFollowsHighGroundAndIsHiddenBehindARidge) {
    if (!LayerManager::get()->hasLayerType("location-indicator")) {
        GTEST_SKIP() << "no location-indicator layer on this platform";
    }

    // At this pitch the red disks sit well above the pixels for the same coordinates at sea level.
    const std::string pucks = R"({"id":"near", "type":"location-indicator", "paint":{
        "location":[46,10,0], "accuracy-radius":110, "accuracy-radius-color":"#f00"}},
        {"id":"far", "type":"location-indicator", "paint":{"location":[)" +
                              std::to_string(behindLat) +
                              R"(,10,0], "accuracy-radius":110, "accuracy-radius-color":"#f00"}})";
    expectOnlyTheNearPointIsDrawn(pucks, 1000.0);
}

TEST(TerrainOcclusion, LocationIndicatorRespectsBuildingLayerOrder) {
    if (!LayerManager::get()->hasLayerType("location-indicator")) {
        GTEST_SKIP() << "no location-indicator layer on this platform";
    }

    util::RunLoop loop;
    PremultipliedImage flat({demTileSize, demTileSize});
    for (size_t offset = 0; offset < flat.bytes(); offset += 4) {
        encodeHeight(flat.data.get() + offset, 0.0);
    }
    auto fileSource = std::make_shared<StubFileSource>(ResourceOptions::Default(), ClientOptions());
    fileSource->tileResponse = [tile = std::make_shared<std::string>(encodePNG(flat))](const Resource&) {
        Response response;
        response.data = tile;
        return response;
    };
    HeadlessFrontend frontend{{512, 384}, 1};
    MapAdapter map(frontend,
                   MapObserver::nullObserver(),
                   fileSource,
                   MapOptions().withMapMode(MapMode::Static).withSize(frontend.getSize()));
    map.getStyle().loadJSON(R"({
      "version":8,"sources":{
        "dem":{"type":"raster-dem","tiles":["http://example.com/{z}-{x}-{y}.png"],"maxzoom":14,"tileSize":256},
        "building":{"type":"geojson","data":{"type":"Polygon","coordinates":[[
          [10.01131,46.00553],[10.01269,46.00553],[10.01269,46.00593],[10.01131,46.00593],[10.01131,46.00553]
        ]]}}
      },"terrain":{"source":"dem"},"layers":[
        {"id":"ground","type":"background","paint":{"background-color":"white"}},
        {"id":"under","type":"location-indicator","paint":{"location":[46.00611,10.0117,0],
          "accuracy-radius":6,"accuracy-radius-color":"red"}},
        {"id":"beside","type":"location-indicator","paint":{"location":[46.00611,10.01327,0],
          "accuracy-radius":6,"accuracy-radius-color":"red"}},
        {"id":"building","type":"fill-extrusion","source":"building","paint":{
          "fill-extrusion-height":95,"fill-extrusion-color":"#345678"}},
        {"id":"over","type":"location-indicator","paint":{"location":[46.00611,10.0123,0],
          "accuracy-radius":6,"accuracy-radius-color":"red"}}
      ]})");
    map.jumpTo(CameraOptions().withCenter(LatLng{46.006, 10.012}).withZoom(16).withPitch(55).withBearing(0));
    const auto image = frontend.render(map).image;

    // Both inner points project onto the building. Only the one above it in
    // the style should be drawn, and a point clear of the building stays visible.
    EXPECT_FALSE(redNear(image, map.pixelForLatLng({46.00611, 10.0117}), 2));
    EXPECT_TRUE(redNear(image, map.pixelForLatLng({46.00611, 10.0123}), 2));
    EXPECT_TRUE(redNear(image, map.pixelForLatLng({46.00611, 10.01327}), 2));
}
