#include <mln/test/util.hpp>
#include <mln/test/stub_file_source.hpp>
#include <mln/test/map_adapter.hpp>

#include <mln/geometry/dem_data.hpp>
#include <mln/gfx/backend_scope.hpp>
#include <mln/gfx/context.hpp>
#include <mln/gfx/headless_backend.hpp>
#include <mln/gfx/headless_frontend.hpp>
#include <mln/gfx/renderer_backend.hpp>
#include <mln/gfx/texture2d.hpp>
#include <mln/map/camera.hpp>
#include <mln/map/map_options.hpp>
#include <mln/renderer/render_terrain.hpp>
#include <mln/style/image.hpp>
#include <mln/style/style.hpp>
#include <mln/style/terrain_impl.hpp>
#include <mln/util/image.hpp>
#include <mln/util/immutable.hpp>
#include <mln/util/run_loop.hpp>

#include <cmath>
#include <functional>
#include <memory>
#include <set>
#include <string>
#include <vector>

using namespace mln;

namespace {

// Labels over a DEM that goes deeper than the label tiles. The DEM is a flat plateau 1,000 m up and
// stops at zoom 13; the label source stops at zoom 12, so the DEM tiles under the label's tile are
// one zoom finer and the label's tile has no DEM tile of its own or above it. At sea level the label
// is inside the plateau and the depth pass hides it, so it shows only if it is lifted onto the DEM.
constexpr double plateauMetres = 1000.0;
constexpr double centreLat = 46.0;
constexpr double centreLon = 10.0;
constexpr uint32_t demTileSize = 64;

std::string makeFlatTile(double metres) {
    PremultipliedImage image({demTileSize, demTileSize});
    // Terrain-RGB: elevation = -10000 + (R * 65536 + G * 256 + B) * 0.1
    const auto value = static_cast<uint32_t>(std::lround((metres + 10000.0) * 10.0));
    for (uint32_t i = 0; i < demTileSize * demTileSize; ++i) {
        uint8_t* px = image.data.get() + i * 4;
        px[0] = static_cast<uint8_t>(value >> 16);
        px[1] = static_cast<uint8_t>((value >> 8) & 0xff);
        px[2] = static_cast<uint8_t>(value & 0xff);
        px[3] = 255;
    }
    return encodePNG(image);
}

const char* labelStyle = R"STYLE({
  "version": 8,
  "sources": {
    "dem": {
      "type": "raster-dem",
      "tiles": ["http://example.com/{z}-{x}-{y}.png"],
      "encoding": "mapbox",
      "maxzoom": 13,
      "tileSize": 512
    },
    "peaks": {
      "type": "geojson",
      "maxzoom": 12,
      "data": {"type": "Feature", "properties": {}, "geometry": {"type": "Point", "coordinates": [10.0, 46.0]}}
    }
  },
  "terrain": {"source": "dem", "exaggeration": 1.0},
  "layers": [
    {"id": "background", "type": "background", "paint": {"background-color": "white"}},
    {"id": "peaks", "type": "symbol", "source": "peaks",
     "layout": {"icon-image": "dot", "icon-allow-overlap": true, "icon-ignore-placement": true}}
  ]
})STYLE";

// Whether any pixel within `radius` of `point` is the icon's red; nothing else in the scene is red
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

// Renders the scene, with the DEM tile of zoom `z` at `metresAtZoom(z)`, first from a wide view that
// loads shallow DEM tiles and then close in at a pitch, and checks where the icon is drawn
void expectTheIconOnThePlateau(const std::function<double(int)>& metresAtZoom,
                               bool wideViewFirst,
                               double heightOffset = 0.0) {
    util::RunLoop loop;
    auto fileSource = std::make_shared<StubFileSource>(ResourceOptions::Default(), ClientOptions());
    fileSource->tileResponse = [&](const Resource& resource) {
        Response res;
        res.data = std::make_shared<std::string>(makeFlatTile(metresAtZoom(resource.tileData->z)));
        return res;
    };
    HeadlessFrontend frontend{{512, 512}, 1};
    MapAdapter map(frontend,
                   MapObserver::nullObserver(),
                   fileSource,
                   MapOptions().withMapMode(MapMode::Static).withSize(frontend.getSize()));
    std::string style = labelStyle;
    style.replace(style.find(R"("icon-allow-overlap": true)"),
                  std::string(R"("icon-allow-overlap": true)").size(),
                  R"("icon-allow-overlap": true, "symbol-height-offset": )" + std::to_string(heightOffset));
    map.getStyle().loadJSON(style);
    PremultipliedImage dot({12, 12});
    for (uint32_t i = 0; i < 12 * 12; ++i) {
        dot.data[i * 4 + 0] = 255;
        dot.data[i * 4 + 1] = 0;
        dot.data[i * 4 + 2] = 0;
        dot.data[i * 4 + 3] = 255;
    }
    map.getStyle().addImage(std::make_unique<style::Image>("dot", std::move(dot), 1.0f));

    if (wideViewFirst) {
        // The DEM tile over the icon's zoom-8 tile loads and stays as an ancestor of the zoom-12 tile
        map.jumpTo(CameraOptions().withCenter(LatLng{centreLat, centreLon}).withZoom(8.0).withPitch(0.0));
        for (int i = 0; i < 4; ++i) {
            loop.runOnce();
            frontend.render(map);
        }
    }
    map.jumpTo(CameraOptions().withCenter(LatLng{centreLat, centreLon}).withZoom(13.0).withPitch(60.0));
    PremultipliedImage image;
    for (int i = 0; i < 16; ++i) {
        loop.runOnce();
        image = frontend.render(map).image;
    }

    const ScreenCoordinate onPlateau = map.pixelForLatLng(LatLng{centreLat, centreLon}, plateauMetres + heightOffset);
    const ScreenCoordinate atSeaLevel = map.pixelForLatLng(LatLng{centreLat, centreLon});
    ASSERT_GT(atSeaLevel.y - onPlateau.y, 40.0); // the two positions are far apart on screen
    EXPECT_TRUE(redNear(image, onPlateau, 4)) << "the label is not on the plateau";
    EXPECT_FALSE(redNear(image, atSeaLevel, 4)) << "the label sank to sea level";
}

} // namespace

// The DEM is one zoom finer than the label's tile and no ancestor of that tile is loaded: the label
// takes the height of the DEM tiles under its tile instead of sea level.
TEST(TerrainDEMFinerThanLabels, ALabelIsLiftedOntoADEMThatIsMoreDetailedThanItsTile) {
    expectTheIconOnThePlateau([](int) { return plateauMetres; }, false);
}

// symbol-height-offset adds to the height of the DEM under the tile, so the raised label stands 500 m
// above the plateau
TEST(TerrainDEMFinerThanLabels, ARaisedLabelStandsAboveADEMThatIsMoreDetailedThanItsTile) {
    expectTheIconOnThePlateau([](int) { return plateauMetres; }, false, 500.0);
}

// A shallow DEM tile that is an ancestor of the label's tile is loaded too, on flat ground at sea
// level. The label stands where the finer DEM puts the ground, not where the coarse ancestor does.
TEST(TerrainDEMFinerThanLabels, ALabelTakesTheFinerDEMOverALoadedAncestor) {
    expectTheIconOnThePlateau([](int z) { return z >= 13 ? plateauMetres : 0.0; }, true);
}

namespace {

// A DEM tile `dim` texels across, in Terrain-RGB, with `metresAt(x, y)` in texel (x, y)
DEMData makeDEM(int32_t dim,
                const std::function<double(int32_t, int32_t)>& metresAt,
                Tileset::RasterEncoding encoding = Tileset::RasterEncoding::Mapbox) {
    PremultipliedImage image({static_cast<uint32_t>(dim), static_cast<uint32_t>(dim)});
    for (int32_t y = 0; y < dim; ++y) {
        for (int32_t x = 0; x < dim; ++x) {
            uint8_t* px = image.data.get() + (static_cast<size_t>(y) * dim + x) * 4;
            const bool terrarium = encoding == Tileset::RasterEncoding::Terrarium;
            const auto value = static_cast<uint32_t>(terrarium ? std::lround((metresAt(x, y) + 32768.0) * 256.0)
                                                               : std::lround((metresAt(x, y) + 10000.0) * 10.0));
            px[0] = static_cast<uint8_t>(value >> 16);
            px[1] = static_cast<uint8_t>((value >> 8) & 0xff);
            px[2] = static_cast<uint8_t>(value & 0xff);
            px[3] = 255;
        }
    }
    return DEMData(image, encoding);
}

// The heights of a composed tile, read back through the decoder the terrain uses
DEMData asDEM(const PremultipliedImage& image, Tileset::RasterEncoding encoding = Tileset::RasterEncoding::Mapbox) {
    return DEMData(image, encoding);
}

constexpr int32_t composeDim = 16;
const UnwrappedTileID labelTile(12, 2161, 1457);

} // namespace

// The four zoom-13 tiles under a zoom-12 tile each fill their quarter of it
TEST(TerrainDEMFinerThanLabels, ComposeFillsEachQuarterFromItsOwnTile) {
    const auto dem = [](double metres) {
        return makeDEM(composeDim, [metres](int32_t, int32_t) { return metres; });
    };
    const DEMData topLeft = dem(100.0);
    const DEMData topRight = dem(200.0);
    const DEMData bottomLeft = dem(300.0);
    const DEMData bottomRight = dem(400.0);
    const std::vector<RenderTerrain::DEMPiece> pieces{{.id = UnwrappedTileID(13, 4322, 2914), .data = &topLeft},
                                                      {.id = UnwrappedTileID(13, 4323, 2914), .data = &topRight},
                                                      {.id = UnwrappedTileID(13, 4322, 2915), .data = &bottomLeft},
                                                      {.id = UnwrappedTileID(13, 4323, 2915), .data = &bottomRight}};
    const DEMData composed = asDEM(
        RenderTerrain::composeDEM(labelTile, composeDim, Tileset::RasterEncoding::Mapbox, pieces, nullptr));
    EXPECT_NEAR(composed.getElevation(2, 2), 100.0, 0.11);
    EXPECT_NEAR(composed.getElevation(13, 2), 200.0, 0.11);
    EXPECT_NEAR(composed.getElevation(2, 13), 300.0, 0.11);
    EXPECT_NEAR(composed.getElevation(13, 13), 400.0, 0.11);
    // The seam between them is at the middle of the tile
    EXPECT_NEAR(composed.getElevation(7, 7), 100.0, 0.11);
    EXPECT_NEAR(composed.getElevation(8, 8), 400.0, 0.11);
}

// A texel takes the finer tile's height at the texel's middle, interpolated in metres as the mesh
// reads it, and a deeper tile wins over the shallower one where they overlap
TEST(TerrainDEMFinerThanLabels, ComposeReadsTheMiddleOfEachBlockAndPrefersTheDeeperTile) {
    // Height 10 m per column and 1 m per row, so each texel says which one it came from
    const DEMData child = makeDEM(composeDim, [](int32_t x, int32_t y) { return 10.0 * x + y; });
    const DEMData grandchild = makeDEM(composeDim, [](int32_t, int32_t) { return 5000.0; });
    // The top-left zoom-13 tile, and the top-left zoom-14 tile of it
    const std::vector<RenderTerrain::DEMPiece> pieces{{.id = UnwrappedTileID(13, 4322, 2914), .data = &child},
                                                      {.id = UnwrappedTileID(14, 8644, 5828), .data = &grandchild}};
    const DEMData composed = asDEM(
        RenderTerrain::composeDEM(labelTile, composeDim, Tileset::RasterEncoding::Mapbox, pieces, nullptr));
    // The middle of composed texel (x, y) of the zoom-13 tile's quarter (8 texels across) is the middle of
    // child texels (2x, 2y) to (2x + 1, 2y + 1): child texel coordinate (2x + 0.5, 2y + 0.5)
    EXPECT_NEAR(composed.getElevation(6, 1), 10.0 * 12.5 + 2.5, 0.11);
    EXPECT_NEAR(composed.getElevation(7, 7), 10.0 * 14.5 + 14.5, 0.11);
    // The zoom-14 tile covers the top-left 4 texels
    EXPECT_NEAR(composed.getElevation(3, 3), 5000.0, 0.11);
    EXPECT_NEAR(composed.getElevation(4, 3), 10.0 * 8.5 + 6.5, 0.11);
}

// What no finer tile covers comes from the ancestor, smoothly: the right part of it, read in metres
TEST(TerrainDEMFinerThanLabels, ComposeFillsTheRestFromTheAncestor) {
    // A zoom-10 ancestor rising 10 m per texel from west to east, 1 m per texel from north to south
    const DEMData ancestor = makeDEM(composeDim, [](int32_t x, int32_t y) { return 10.0 * x + y; });
    const UnwrappedTileID ancestorID(10, 540, 364); // the zoom-12 tile is its 2nd column, 2nd row of 4
    const RenderTerrain::DEMPiece ancestorPiece{.id = ancestorID, .data = &ancestor};
    const DEMData finer = makeDEM(composeDim, [](int32_t, int32_t) { return 9000.0; });
    // Only the bottom-right zoom-13 tile is loaded
    const std::vector<RenderTerrain::DEMPiece> pieces{{.id = UnwrappedTileID(13, 4323, 2915), .data = &finer}};
    const DEMData composed = asDEM(
        RenderTerrain::composeDEM(labelTile, composeDim, Tileset::RasterEncoding::Mapbox, pieces, &ancestorPiece));
    EXPECT_NEAR(composed.getElevation(12, 12), 9000.0, 0.11);
    // The tile starts 16 * 1 ancestor texels in from the west and 16 * 1 from the north of the
    // zoom-10 tile (its column and row 1 of 4), and a composed texel is a quarter of an ancestor texel
    const auto expected = [](int32_t x, int32_t y) {
        const double ancestorX = (1.0 * composeDim + x + 0.5) / 4.0 - 0.5;
        const double ancestorY = (1.0 * composeDim + y + 0.5) / 4.0 - 0.5;
        return 10.0 * ancestorX + ancestorY;
    };
    EXPECT_NEAR(composed.getElevation(3, 2), expected(3, 2), 0.11);
    EXPECT_NEAR(composed.getElevation(12, 3), expected(12, 3), 0.11);
    EXPECT_NEAR(composed.getElevation(2, 12), expected(2, 12), 0.11);
}

// No finer tile and no ancestor: 0 m in both encodings
TEST(TerrainDEMFinerThanLabels, ComposeWithNothingToReadIsSeaLevel) {
    for (const auto encoding : {Tileset::RasterEncoding::Mapbox, Tileset::RasterEncoding::Terrarium}) {
        const DEMData composed = asDEM(RenderTerrain::composeDEM(labelTile, composeDim, encoding, {}, nullptr),
                                       encoding);
        EXPECT_NEAR(composed.getElevation(5, 9), 0.0, 0.11);
    }
}

// A finer tile with Terrarium heights packs and reads back through the same encoding
TEST(TerrainDEMFinerThanLabels, ComposeKeepsTerrariumHeights) {
    const DEMData child = makeDEM(
        composeDim, [](int32_t, int32_t) { return 1234.5; }, Tileset::RasterEncoding::Terrarium);
    const std::vector<RenderTerrain::DEMPiece> pieces{{.id = UnwrappedTileID(13, 4322, 2914), .data = &child}};
    const DEMData composed = asDEM(
        RenderTerrain::composeDEM(labelTile, composeDim, Tileset::RasterEncoding::Terrarium, pieces, nullptr),
        Tileset::RasterEncoding::Terrarium);
    EXPECT_NEAR(composed.getElevation(2, 2), 1234.5, 0.01);
    EXPECT_NEAR(composed.getElevation(13, 13), 0.0, 0.01);
}

// Finer DEM tiles arriving under several layer tiles at once: one height texture is made a frame, the
// others keep what they had (nothing, or the texture made earlier) until a later frame
TEST(TerrainDEMFinerThanLabels, OneHeightTextureIsMadeAFrame) {
    const auto backend = gfx::HeadlessBackend::Create({32, 32});
    const gfx::BackendScope scope{*backend->getRendererBackend()};
    gfx::Context& context = backend->getRendererBackend()->getContext();

    const DEMData dem = makeDEM(composeDim, [](int32_t, int32_t) { return 100.0; });
    RenderTerrain terrain(makeMutable<style::Terrain::Impl>());
    const std::vector<UnwrappedTileID> layerTiles{{12, 2161, 1457}, {12, 2162, 1457}, {12, 2163, 1457}};
    std::vector<std::shared_ptr<gfx::Texture2D>> bound(layerTiles.size());
    std::vector<RenderTerrain::DEMPiece> held;

    // Loads one more zoom-13 tile under each layer tile, then draws frames until all have caught up
    const auto loadUnderEach = [&](uint32_t column) {
        for (const auto& tile : layerTiles) {
            held.push_back(
                {.id = UnwrappedTileID(13, tile.canonical.x * 2 + column, tile.canonical.y * 2), .data = &dem});
        }
        std::set<size_t> remade;
        for (size_t frame = 1; frame <= layerTiles.size() + 1; ++frame) {
            terrain.startDEMFrameForTesting(context, held);
            size_t madeThisFrame = 0;
            for (size_t i = 0; i < layerTiles.size(); ++i) {
                const auto data = terrain.getTerrainData(layerTiles[i], context);
                const auto texture = data ? data->demTexture : nullptr;
                if (texture != bound[i]) {
                    ASSERT_TRUE(texture);
                    EXPECT_TRUE(remade.insert(i).second) << "made twice from the same tiles";
                    bound[i] = texture;
                    ++madeThisFrame;
                }
            }
            EXPECT_EQ(madeThisFrame, frame <= layerTiles.size() ? 1u : 0u) << "frame " << frame;
        }
        EXPECT_EQ(remade.size(), layerTiles.size());
    };

    loadUnderEach(0); // first textures
    loadUnderEach(1); // each is made again
}
