#include <mln/test/util.hpp>
#include <mln/test/stub_file_source.hpp>
#include <mln/test/stub_map_observer.hpp>
#include <mln/test/map_adapter.hpp>

#include <mln/gfx/backend_scope.hpp>
#include <mln/gfx/headless_frontend.hpp>
#include <mln/map/bound_options.hpp>
#include <mln/map/camera.hpp>
#include <mln/map/map_options.hpp>
#include <mln/style/style.hpp>
#include <mln/tile/tile_id.hpp>
#include <mln/util/image.hpp>
#include <mln/util/projection.hpp>
#include <mln/util/run_loop.hpp>

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <numbers>
#include <string>
#include <thread>

using namespace mln;

namespace {

const LatLng center{38.2, -120.6};
constexpr double groundMeters = 3000.0;
// North of this latitude, every elevation tile waits: the far ground and all of its ancestors.
constexpr double heldNorthOf = 38.27;

const char* style = R"STYLE({
  "version": 8,
  "sources": {
    "dem": {"type": "raster-dem", "tiles": ["https://t.test/dem/{z}/{x}/{y}.png"],
            "encoding": "terrarium", "tileSize": 256, "maxzoom": 12},
    "imagery": {"type": "raster", "tiles": ["https://t.test/imagery/{z}/{x}/{y}.png"],
                "tileSize": 256, "maxzoom": 12}
  },
  "terrain": {"source": "dem", "exaggeration": 1},
  "layers": [{"id": "imagery", "type": "raster", "source": "imagery", "paint": {"raster-fade-duration": 0}}]
})STYLE";

// Hills of 300 m either side of 3,000 m, some 30 km apart, the same height at the same place in every
// tile at every zoom. Ground that is all at one height would let a placeholder at that height, or at 0 m
// under ground at 0 m, pass by accident.
double heightAt(double worldX, double worldY) {
    constexpr double waves = 1024.0;
    return groundMeters + 300.0 * std::sin(2.0 * std::numbers::pi * worldX * waves) *
                              std::sin(2.0 * std::numbers::pi * worldY * waves);
}

// Terrarium: (r * 256 + g + b / 256) - 32768
std::string demTile(const CanonicalTileID& id) {
    const double tiles = std::exp2(id.z);
    PremultipliedImage image({256, 256});
    for (uint32_t y = 0; y < 256; ++y) {
        for (uint32_t x = 0; x < 256; ++x) {
            const double stored = heightAt((id.x + (x + 0.5) / 256.0) / tiles, (id.y + (y + 0.5) / 256.0) / tiles) +
                                  32768.0;
            uint8_t* px = image.data.get() + (y * 256 + x) * 4;
            px[0] = static_cast<uint8_t>(stored / 256.0);
            px[1] = static_cast<uint8_t>(std::fmod(stored, 256.0));
            px[2] = static_cast<uint8_t>(std::fmod(stored * 256.0, 256.0));
            px[3] = 255;
        }
    }
    return encodePNG(image);
}

std::string imageryTile() {
    PremultipliedImage image({256, 256});
    for (uint32_t i = 0; i < 256 * 256; ++i) {
        image.data[i * 4 + 0] = 90;
        image.data[i * 4 + 1] = 120;
        image.data[i * 4 + 2] = 60;
        image.data[i * 4 + 3] = 255;
    }
    return encodePNG(image);
}

// "https://t.test/dem/<z>/<x>/<y>.png"
CanonicalTileID tileOf(const std::string& url) {
    unsigned z = 0, x = 0, y = 0;
    std::sscanf(url.c_str() + url.rfind("/dem/") + 5, "%u/%u/%u", &z, &x, &y);
    return {static_cast<uint8_t>(z), x, y};
}

// Whether any of the tile lies north of heldNorthOf
bool reachesTheHeldGround(const CanonicalTileID& id) {
    const double northEdge =
        Projection::unproject({0.0, static_cast<double>(id.y) / std::exp2(id.z) * util::tileSize_D}, 1.0).latitude();
    return northEdge > heldNorthOf;
}

size_t drawn(const PremultipliedImage& image, size_t i) {
    return image.data[i * 4 + 3] > 127 ? 1 : 0;
}

class FarGroundView {
public:
    FarGroundView()
        : fileSource(std::make_shared<StubFileSource>(ResourceOptions::Default(), ClientOptions())),
          frontend(Size{400, 600}, 1),
          map(frontend,
              observer,
              fileSource,
              MapOptions().withMapMode(MapMode::Continuous).withSize(frontend.getSize())) {
        // A request that gets no response stays pending and is asked again, so the held tiles arrive
        // once they are let go.
        fileSource->tileResponse = [this](const Resource& resource) -> std::optional<Response> {
            Response res;
            if (resource.url.find("/dem/") == std::string::npos) {
                res.data = std::make_shared<std::string>(imagery);
                return res;
            }
            const auto id = tileOf(resource.url);
            if (reachesTheHeldGround(id)) {
                heldAsked = true;
                if (holding) {
                    return std::nullopt;
                }
            }
            res.data = std::make_shared<std::string>(demTile(id));
            return res;
        };
        map.setBounds(BoundOptions().withMaxPitch(85.0));
        map.getStyle().loadJSON(style);
        map.setCenterClampedToGround(true);
        map.jumpTo(CameraOptions()
                       .withCenter(center)
                       .withCenterAltitude(groundMeters)
                       .withZoom(15.0)
                       .withBearing(0.0)
                       .withPitch(70.0));
    }

    PremultipliedImage read() {
        gfx::BackendScope guard{*frontend.getBackend()};
        return frontend.readStillImage();
    }

    // The frame once it has stayed the same for a second, the held tiles still held: the map does not
    // become idle while they are asked for.
    PremultipliedImage settled() {
        PremultipliedImage last;
        int unchanged = 0;
        const auto start = std::chrono::steady_clock::now();
        while (unchanged < 4 && std::chrono::steady_clock::now() - start < std::chrono::seconds(60)) {
            const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(250);
            while (std::chrono::steady_clock::now() < end) {
                loop.runOnce();
                std::this_thread::sleep_for(std::chrono::milliseconds(8));
            }
            PremultipliedImage now = read();
            unchanged = last.valid() && std::memcmp(now.data.get(), last.data.get(), now.bytes()) == 0 ? unchanged + 1
                                                                                                       : 0;
            last = std::move(now);
        }
        return last;
    }

    util::RunLoop loop;
    std::shared_ptr<StubFileSource> fileSource;
    std::string imagery = imageryTile();
    StubMapObserver observer;
    HeadlessFrontend frontend;
    MapAdapter map;
    bool holding = true;
    bool heldAsked = false;
};

} // namespace

// The far ground's elevation tiles are late, and none of their ancestors has loaded: the mesh tiles there
// have no elevation to stand on. They used to be drawn flat at 0 m, 3 km under the hills around them, so
// the sky showed above them where the ground is once their elevation is in. Drawn at the height of the
// ground drawn around them, they leave next to no sky where the finished view has ground.
TEST(TerrainGroundPlaceholder, FarGroundWaitingForItsElevationStandsAtTheHeightOfTheGroundAroundIt) {
    FarGroundView view;
    const PremultipliedImage waiting = view.settled();
    ASSERT_TRUE(view.heldAsked) << "the far ground's elevation was asked for";

    view.holding = false;
    const PremultipliedImage finished = view.settled();

    size_t ground = 0;
    size_t sky = 0;
    for (size_t i = 0; i < finished.bytes() / 4; ++i) {
        ground += drawn(finished, i);
        sky += drawn(finished, i) && !drawn(waiting, i) ? 1 : 0;
    }
    ASSERT_GT(ground, finished.bytes() / 4 / 2) << "the finished view is mostly ground";
    // At 0 m, the top 58 rows were sky
    EXPECT_LT(sky, finished.size.width)
        << sky << " pixels show the sky while the far ground waits, where the finished view has ground";
}
