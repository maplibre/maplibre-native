#include <mln/test/util.hpp>
#include <mln/test/stub_file_source.hpp>
#include <mln/test/map_adapter.hpp>

#include <mln/gfx/headless_frontend.hpp>
#include <mln/map/camera.hpp>
#include <mln/map/map_options.hpp>
#include <mln/map/mode.hpp>
#include <mln/style/style.hpp>
#include <mln/util/image.hpp>
#include <mln/util/run_loop.hpp>

#include <memory>
#include <string>

using namespace mln;

namespace {

// A red line running north-south a little west of the map center, seen straight down at zoom 16.
constexpr const char* lineGeoJSON =
    R"({"type": "Feature", "properties": {}, "geometry": {"type": "LineString", "coordinates": [[9.9995, 45.99], [9.9995, 46.01]]}})";

// `terrain` is the terrain member of the style, or empty for none.
std::string styleJSON(const std::string& terrain) {
    return std::string(R"({"version": 8, "sources": {
      "dem": {"type": "raster-dem", "tiles": ["http://example.com/dem/{z}-{x}-{y}.png"], "encoding": "mapbox",
              "maxzoom": 11, "tileSize": 256},
      "line": {"type": "geojson", "data": )") +
           lineGeoJSON + "}}," + (terrain.empty() ? "" : R"("terrain": )" + terrain + ",") +
           R"("layers": [{"id": "bg", "type": "background", "paint": {"background-color": "white"}},
      {"id": "line", "type": "line", "source": "line", "paint": {"line-color": "red", "line-width": 16}}]})";
}

// Red pixels in the band where the line is (about 47 px west of the center, 16 px wide).
int redInLineBand(const PremultipliedImage& image) {
    int red = 0;
    for (uint32_t y = 16; y < 240; ++y) {
        for (uint32_t x = 70; x < 92; ++x) {
            const uint8_t* px = image.data.get() + (y * image.size.width + x) * 4;
            red += px[0] > 150 && px[1] < 90 && px[2] < 90 ? 1 : 0;
        }
    }
    return red;
}

int renderRedInLineBand(const std::string& json) {
    util::RunLoop loop;
    auto fileSource = std::make_shared<StubFileSource>(ResourceOptions::Default(), ClientOptions());
    HeadlessFrontend frontend({256, 256}, 1);
    MapAdapter map(frontend,
                   MapObserver::nullObserver(),
                   fileSource,
                   MapOptions().withMapMode(MapMode::Static).withSize(frontend.getSize()));
    map.jumpTo(CameraOptions().withCenter(LatLng{46.0, 10.0}).withZoom(16.0).withPitch(0.0));
    map.getStyle().loadJSON(json);
    PremultipliedImage image;
    for (int i = 0; i < 4; ++i) {
        loop.runOnce();
        image = frontend.render(map).image;
    }
    return redInLineBand(image);
}

} // namespace

// A terrain that names a source the style does not have is no terrain: the map draws as it would
// without one (gl-js warns and renders flat).
TEST(TerrainInvalidSource, AMissingSourceDrawsTheMapFlat) {
    const int flat = renderRedInLineBand(styleJSON(""));
    ASSERT_GT(flat, 1000) << "the line draws when the style has no terrain";
    EXPECT_EQ(flat, renderRedInLineBand(styleJSON(R"({"source": "nope", "exaggeration": 2})")));
}

// The same for a source that is there but holds no elevation.
TEST(TerrainInvalidSource, ASourceThatIsNotARasterDEMDrawsTheMapFlat) {
    const int flat = renderRedInLineBand(styleJSON(""));
    ASSERT_GT(flat, 1000) << "the line draws when the style has no terrain";
    EXPECT_EQ(flat, renderRedInLineBand(styleJSON(R"({"source": "line", "exaggeration": 2})")));
}
