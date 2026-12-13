#include <mln/test/util.hpp>
#include <mln/test/stub_file_source.hpp>
#include <mln/test/map_adapter.hpp>

#include <mln/gfx/headless_frontend.hpp>
#include <mln/map/camera.hpp>
#include <mln/map/map_options.hpp>
#include <mln/style/sources/image_source.hpp>
#include <mln/style/style.hpp>
#include <mln/util/image.hpp>
#include <mln/util/run_loop.hpp>

#include <array>
#include <cmath>
#include <memory>
#include <string>

using namespace mln;

namespace {

// A trapezoid, twice as wide at the bottom as at the top. Its diagonals cross a third of the way
// down, and a projective mapping takes that point to the image center, as it does with the unit
// square's diagonals. Two triangles split along the top-right to bottom-left diagonal take it to
// two thirds across and a third down the image instead.
constexpr double centerLat = 46.0;
constexpr double centerLng = 10.0;
constexpr double topLat = 46.003;
constexpr double bottomLat = 45.997;
constexpr double topHalfWidth = 0.004;
constexpr double bottomHalfWidth = 0.008;

const char* flatStyle = R"STYLE({
  "version": 8,
  "sources": {
    "photo": {
      "type": "image",
      "url": "http://example.com/unused.png",
      "coordinates": [[9.996, 46.003], [10.004, 46.003], [10.008, 45.997], [9.992, 45.997]]
    }
  },
  "layers": [{"id": "photo", "type": "raster", "source": "photo", "paint": {"raster-fade-duration": 0}}]
})STYLE";

const char* terrainStyle = R"STYLE({
  "version": 8,
  "sources": {
    "dem": {
      "type": "raster-dem",
      "tiles": ["http://example.com/dem/{z}-{x}-{y}.png"],
      "encoding": "mapbox",
      "maxzoom": 11,
      "tileSize": 256
    },
    "photo": {
      "type": "image",
      "url": "http://example.com/unused.png",
      "coordinates": [[9.996, 46.003], [10.004, 46.003], [10.008, 45.997], [9.992, 45.997]]
    }
  },
  "terrain": {"source": "dem", "exaggeration": 1.0},
  "layers": [{"id": "photo", "type": "raster", "source": "photo", "paint": {"raster-fade-duration": 0}}]
})STYLE";

std::string seaLevelDemTile() {
    PremultipliedImage image({256, 256});
    for (uint32_t i = 0; i < 256 * 256; ++i) {
        uint8_t* px = image.data.get() + i * 4;
        // Sea level in Terrain-RGB: (0 + 10000) / 0.1 = 100000 = 1 * 65536 + 134 * 256 + 160
        px[0] = 1;
        px[1] = 134;
        px[2] = 160;
        px[3] = 255;
    }
    return encodePNG(image);
}

// Gray, with a magenta square over the middle fifth.
PremultipliedImage centerMarkedImage() {
    constexpr uint32_t size = 64;
    PremultipliedImage image({size, size});
    for (uint32_t y = 0; y < size; ++y) {
        for (uint32_t x = 0; x < size; ++x) {
            const bool center = x >= 26 && x < 38 && y >= 26 && y < 38;
            uint8_t* px = image.data.get() + (y * size + x) * 4;
            px[0] = center ? 255 : 128;
            px[1] = center ? 0 : 128;
            px[2] = center ? 255 : 128;
            px[3] = 255;
        }
    }
    return image;
}

double mercatorY(double lat) {
    return std::log(std::tan(M_PI / 4.0 + lat * M_PI / 360.0));
}

double latitudeOf(double y) {
    return (2.0 * std::atan(std::exp(y)) - M_PI / 2.0) * 180.0 / M_PI;
}

// Where the trapezoid's diagonals cross. Longitude is linear in Web Mercator, so by symmetry the
// crossing is on the center meridian, at the fraction of the height that similar triangles give.
LatLng diagonalCrossing() {
    const double fraction = topHalfWidth / (topHalfWidth + bottomHalfWidth);
    const double y = mercatorY(topLat) + (mercatorY(bottomLat) - mercatorY(topLat)) * fraction;
    return {latitudeOf(y), centerLng};
}

struct Rig {
    util::RunLoop loop;
    std::shared_ptr<StubFileSource> fileSource = std::make_shared<StubFileSource>(ResourceOptions::Default(),
                                                                                  ClientOptions());
    std::string dem = seaLevelDemTile();
    HeadlessFrontend frontend{{256, 256}, 1};
    MapAdapter map;

    explicit Rig(const char* style)
        : map(frontend,
              MapObserver::nullObserver(),
              (
                  fileSource->tileResponse =
                      [this](const Resource&) {
                          Response res;
                          res.data = std::make_shared<std::string>(dem);
                          return res;
                      },
                  fileSource),
              MapOptions().withMapMode(MapMode::Static).withSize(frontend.getSize())) {
        map.getStyle().loadJSON(style);
        map.jumpTo(CameraOptions().withCenter(LatLng{centerLat, centerLng}).withZoom(14.0));
        map.getStyle().getSource("photo")->as<style::ImageSource>()->setImage(centerMarkedImage());
    }

    // The color under the diagonal crossing after a few frames.
    std::array<uint8_t, 3> colorAtDiagonalCrossing() {
        PremultipliedImage image;
        for (int i = 0; i < 4; ++i) {
            loop.runOnce();
            image = frontend.render(map).image;
        }
        const ScreenCoordinate point = map.pixelForLatLng(diagonalCrossing());
        const auto x = static_cast<uint32_t>(std::lround(point.x));
        const auto y = static_cast<uint32_t>(std::lround(point.y));
        EXPECT_LT(x, image.size.width);
        EXPECT_LT(y, image.size.height);
        const uint8_t* px = image.data.get() + (y * image.size.width + x) * 4;
        return {px[0], px[1], px[2]};
    }
};

void expectMagenta(const std::array<uint8_t, 3>& color) {
    EXPECT_GT(color[0], 200) << int(color[0]) << "," << int(color[1]) << "," << int(color[2]);
    EXPECT_LT(color[1], 60) << int(color[0]) << "," << int(color[1]) << "," << int(color[2]);
    EXPECT_GT(color[2], 200) << int(color[0]) << "," << int(color[1]) << "," << int(color[2]);
}

} // namespace

// An image source whose corners are not a parallelogram is mapped projectively, as maplibre-gl-js
// does: the crossing of the quad's diagonals shows the center of the image. Two affinely mapped
// triangles showed a point two thirds across and a third down the image there.
TEST(ImageSourceWarp, DiagonalCrossingShowsTheImageCenter) {
    Rig rig(flatStyle);
    expectMagenta(rig.colorAtDiagonalCrossing());
}

// The same holds when the image is draped on terrain.
TEST(ImageSourceWarp, DiagonalCrossingShowsTheImageCenterOnTerrain) {
    Rig rig(terrainStyle);
    expectMagenta(rig.colorAtDiagonalCrossing());
}
