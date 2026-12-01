#include <mln/test/util.hpp>
#include <mln/test/map_adapter.hpp>

#include <mln/gfx/headless_frontend.hpp>
#include <mln/map/bound_options.hpp>
#include <mln/map/camera.hpp>
#include <mln/map/map_options.hpp>
#include <mln/map/mode.hpp>
#include <mln/renderer/tile_warming.hpp>
#include <mln/storage/file_source.hpp>
#include <mln/storage/resource.hpp>
#include <mln/storage/resource_options.hpp>
#include <mln/storage/response.hpp>
#include <mln/style/style.hpp>
#include <mln/util/async_request.hpp>
#include <mln/util/chrono.hpp>
#include <mln/util/client_options.hpp>
#include <mln/util/image.hpp>
#include <mln/util/run_loop.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <functional>
#include <map>
#include <numbers>
#include <numeric>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

using namespace mln;

namespace {

double monotonicSeconds() {
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

std::string flatTile(uint8_t r, uint8_t g, uint8_t b) {
    constexpr uint32_t size = 64;
    PremultipliedImage image({size, size});
    for (uint32_t i = 0; i < size * size; ++i) {
        uint8_t* px = image.data.get() + i * 4;
        px[0] = r;
        px[1] = g;
        px[2] = b;
        px[3] = 255;
    }
    return encodePNG(image);
}

class LinkFileSource;

class LinkRequest : public AsyncRequest {
public:
    LinkRequest(LinkFileSource& source_, uint64_t id_)
        : source(source_),
          id(id_) {}
    ~LinkRequest() override;
    LinkFileSource& source;
    uint64_t id;
};

// A network link and the cache in front of it, as the tile loader sees them: a fixed number of
// requests on the wire at once, each taking `latency`; those waiting start High first, then
// Regular, then Low, first come first served within each (OnlineFileSource); a response is kept
// and answers every later cache request at once (MainResourceLoader with its database).
//
// A request at Low priority is one made ahead of the view; every other is the view's own.
class LinkFileSource : public FileSource {
public:
    struct TileStats {
        double firstAsked = -1; // by the view
        bool wanted = false;    // the view had it from the cache or asked the network for it
        double ready = -1;      // the view had its data
        double gaveUp = -1;     // the view let go of it before it came
        bool aheadFetched = false;
        bool viewFetched = false;
        bool aheadUsed = false;
    };

    double latency = 0.02;
    size_t slots = 20;
    std::string demTile = flatTile(1, 173, 176);
    std::string imageTile = flatTile(120, 140, 90);

    std::map<std::string, TileStats> tiles;
    size_t viewStarted = 0;
    size_t aheadStarted = 0;
    size_t aheadCanceledOnWire = 0;
    size_t aheadCanceledWaiting = 0;
    size_t viewCanceledOnWire = 0;

    std::unique_ptr<AsyncRequest> request(const Resource& resource, Callback callback) override {
        if (resource.kind != Resource::Kind::Tile) throw std::runtime_error("unexpected request " + resource.url);
        const uint64_t id = ++lastID;
        const bool ahead = resource.priority == Resource::Priority::Low;
        Pending pending{.id = id, .resource = resource, .callback = std::move(callback), .ahead = ahead};
        if (!ahead) {
            auto& stats = tiles[resource.url];
            if (stats.firstAsked < 0) stats.firstAsked = monotonicSeconds();
        }
        live.insert(id);
        const bool inCache = cache.contains(resource.url);
        if (resource.loadingMethod == Resource::LoadingMethod::NetworkOnly && resource.priorExpires &&
            *resource.priorExpires > util::now()) {
            // The copy the tile already has is fresh: the request waits for it to expire
            // (OnlineFileRequest::schedule), which no run lasts long enough to see.
            return std::make_unique<LinkRequest>(*this, id);
        }
        if (resource.loadingMethod == Resource::LoadingMethod::CacheOnly ||
            (resource.loadingMethod == Resource::LoadingMethod::All && inCache)) {
            cacheLookups.push_back(std::move(pending));
        } else {
            const int queue = resource.priority == Resource::Priority::High ? 0 : ahead ? 2 : 1;
            if (!ahead) tiles[resource.url].wanted = true;
            waiting[queue].push_back(std::move(pending));
        }
        return std::make_unique<LinkRequest>(*this, id);
    }

    void cancel(uint64_t id) {
        if (!live.erase(id)) return;
        const double now = monotonicSeconds();
        for (auto& queue : waiting) {
            for (const auto& pending : queue) {
                if (pending.id != id) continue;
                if (pending.ahead) {
                    ++aheadCanceledWaiting;
                } else {
                    noteGaveUp(pending.resource.url, now);
                }
            }
        }
        for (const auto& pending : onWire) {
            if (pending.id != id) continue;
            if (pending.ahead) {
                ++aheadCanceledOnWire;
            } else {
                ++viewCanceledOnWire;
                noteGaveUp(pending.resource.url, now);
            }
        }
        std::erase_if(onWire, [&](const Pending& pending) { return pending.id == id; });
    }

    // Answers what is due. Called from the test's loop, on the thread the requests were made on.
    void pump() {
        const double now = monotonicSeconds();

        auto lookups = std::move(cacheLookups);
        cacheLookups.clear();
        for (auto& pending : lookups) {
            if (!live.erase(pending.id)) continue;
            Response response;
            if (cache.contains(pending.resource.url)) {
                response.data = std::make_shared<std::string>(payload(pending.resource.url));
                response.expires = util::now() + std::chrono::hours(1);
                if (!pending.ahead) {
                    auto& stats = tiles[pending.resource.url];
                    stats.wanted = true;
                    if (stats.ready < 0) {
                        stats.ready = now;
                        stats.gaveUp = -1;
                        if (stats.aheadFetched && !stats.viewFetched) stats.aheadUsed = true;
                    }
                }
            } else {
                response.noContent = true;
                response.error = std::make_unique<Response::Error>(Response::Error::Reason::NotFound, "not cached");
            }
            pending.callback(response);
        }

        std::vector<Pending> done;
        for (auto it = onWire.begin(); it != onWire.end();) {
            if (it->finish <= now) {
                done.push_back(std::move(*it));
                it = onWire.erase(it);
            } else {
                ++it;
            }
        }
        for (auto& pending : done) {
            if (!live.erase(pending.id)) continue;
            cache.insert(pending.resource.url);
            auto& stats = tiles[pending.resource.url];
            if (pending.ahead) {
                stats.aheadFetched = true;
            } else {
                stats.viewFetched = true;
                if (stats.ready < 0) {
                    stats.ready = now;
                    stats.gaveUp = -1;
                }
            }
            Response response;
            response.data = std::make_shared<std::string>(payload(pending.resource.url));
            response.expires = util::now() + std::chrono::hours(1);
            pending.callback(response);
        }

        for (auto& queue : waiting) {
            while (onWire.size() < slots && !queue.empty()) {
                Pending pending = std::move(queue.front());
                queue.pop_front();
                if (!live.contains(pending.id)) continue;
                pending.finish = now + latency;
                (pending.ahead ? aheadStarted : viewStarted)++;
                onWire.push_back(std::move(pending));
            }
        }
    }

    bool quiet() const {
        return onWire.empty() && cacheLookups.empty() && waiting[0].empty() && waiting[1].empty() && waiting[2].empty();
    }

    void resetCounts() {
        tiles.clear();
        viewStarted = aheadStarted = aheadCanceledOnWire = aheadCanceledWaiting = viewCanceledOnWire = 0;
    }

    bool canRequest(const Resource&) const override { return true; }
    bool supportsCacheOnlyRequests() const override { return true; }
    void setResourceOptions(ResourceOptions) override {}
    ResourceOptions getResourceOptions() override { return ResourceOptions::Default(); }
    void setClientOptions(ClientOptions) override {}
    ClientOptions getClientOptions() override { return {}; }

private:
    struct Pending {
        uint64_t id;
        Resource resource;
        Callback callback;
        bool ahead;
        double finish = 0;
    };

    void noteGaveUp(const std::string& url, double now) {
        auto& stats = tiles[url];
        if (stats.ready < 0) stats.gaveUp = now;
    }

    const std::string& payload(const std::string& url) const {
        return url.find("/dem/") != std::string::npos ? demTile : imageTile;
    }

    uint64_t lastID = 0;
    std::set<uint64_t> live;
    std::set<std::string> cache;
    std::vector<Pending> cacheLookups;
    std::array<std::deque<Pending>, 3> waiting;
    std::vector<Pending> onWire;
};

LinkRequest::~LinkRequest() {
    source.cancel(id);
}

// Imagery and elevation as the app's native 3D has them at its finest LiDAR setting
const char* benchStyle = R"STYLE({
  "version": 8,
  "sources": {
    "dem": {
      "type": "raster-dem",
      "tiles": ["http://example.com/dem/{z}-{x}-{y}.png"],
      "encoding": "mapbox",
      "maxzoom": 17,
      "tileSize": 256
    },
    "image": {
      "type": "raster",
      "tiles": ["http://example.com/image/{z}-{x}-{y}.png"],
      "maxzoom": 17,
      "tileSize": 256
    }
  },
  "terrain": {"source": "dem", "exaggeration": 1.0},
  "layers": [{"id": "image", "type": "raster", "source": "image"}]
})STYLE";

struct Camera {
    double north = 0; // metres from the start
    double east = 0;
    double zoom = 15.6;
    double bearing = 0;
};

// Screen points per second to metres per second at the start
double metresPerPoint(double latitude, double zoom) {
    return 40075016.686 * std::cos(latitude * std::numbers::pi / 180.0) / (512.0 * std::pow(2.0, zoom));
}

struct Journey {
    double seconds;
    std::function<Camera(double)> at;
};

Journey journeyNamed(const std::string& name, double speed /* metres per second */, double turnRate) {
    if (name == "pan") {
        return {6.0, [=](double t) {
                    return Camera{.north = speed * t};
                }};
    }
    if (name == "turn") {
        return {6.0, [=](double t) {
                    return Camera{.bearing = turnRate * t};
                }};
    }
    if (name == "zoom") {
        return {3.0, [=](double t) {
                    return Camera{.zoom = 15.0 + 0.4 * t};
                }};
    }
    if (name == "wander") {
        // North, then east while turning, a pause, then back the way it came
        return {8.5, [=](double t) {
                    Camera camera;
                    camera.north = speed * std::min(t, 2.5);
                    if (t > 2.5) {
                        const double leg = std::min(t, 5.0) - 2.5;
                        camera.east = speed * leg;
                        camera.bearing = 0.75 * turnRate * leg;
                    }
                    if (t > 6.0) camera.east -= speed * (t - 6.0);
                    return camera;
                }};
    }
    throw std::runtime_error("unknown journey " + name);
}

std::map<std::string, std::string> parseSpec(const char* spec) {
    std::map<std::string, std::string> out;
    std::stringstream list(spec);
    std::string item;
    while (std::getline(list, item, ';')) {
        const auto equals = item.find('=');
        if (equals != std::string::npos) out[item.substr(0, equals)] = item.substr(equals + 1);
    }
    return out;
}

} // namespace

// Not a test of behaviour: a measurement, run by hand with WARM_BENCH set, e.g.
// WARM_BENCH="journey=pan;pitch=60;latency=0.5;warming=1;lookahead=1;inflight=4;handover=2"
TEST(TerrainTileWarming, Bench) {
    const char* specText = std::getenv("WARM_BENCH");
    if (!specText) GTEST_SKIP() << "set WARM_BENCH to run";
    const auto spec = parseSpec(specText);
    const auto number = [&](const char* key, double fallback) {
        const auto it = spec.find(key);
        return it == spec.end() ? fallback : std::atof(it->second.c_str());
    };
    const std::string journeyName = spec.contains("journey") ? spec.at("journey") : "pan";
    const double pitch = number("pitch", 60);
    const double latency = number("latency", 0.5);
    const double pointsPerSecond = number("speed", 150);
    const double turnRate = number("turn", 20);
    const LatLng start{38.15224, -120.83795};

    TileWarmingOptions& options = tileWarmingOptions();
    options.enabled = number("warming", 0) != 0;
    options.lookAheadSeconds = number("lookahead", 0.0);
    options.maxInFlight = static_cast<size_t>(number("inflight", 12));
    options.handOverSeconds = number("handover", 2.0);
    options.maxPitchDegrees = number("maxpitch", 90);
    options.holdBackLeaving = number("holdback", 0) != 0;

    util::RunLoop loop;
    auto fileSource = std::make_shared<LinkFileSource>();
    HeadlessFrontend frontend(Size{393, 852}, 1);
    MapAdapter map(frontend,
                   MapObserver::nullObserver(),
                   fileSource,
                   MapOptions().withMapMode(MapMode::Continuous).withSize(frontend.getSize()));
    map.setTerrainLoadMode(TerrainLoadMode::Balanced);
    map.getStyle().loadJSON(benchStyle);
    map.setBounds(BoundOptions().withMaxPitch(85.0));

    const Journey journey = journeyNamed(
        journeyName, pointsPerSecond * metresPerPoint(start.latitude(), 15.6), turnRate);
    const auto jumpTo = [&](const Camera& camera) {
        const double latitude = start.latitude() + camera.north / 111320.0;
        const double longitude = start.longitude() +
                                 camera.east / (111320.0 * std::cos(start.latitude() * std::numbers::pi / 180.0));
        map.jumpTo(CameraOptions()
                       .withCenter(LatLng{latitude, longitude})
                       .withZoom(camera.zoom)
                       .withBearing(camera.bearing)
                       .withPitch(pitch));
    };
    size_t turns = 0;
    const auto turnLoop = [&] {
        fileSource->pump();
        loop.runOnce();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        ++turns;
    };
    const auto settle = [&](double quietFor, double atMost) {
        const double began = monotonicSeconds();
        double quietSince = -1;
        while (monotonicSeconds() - began < atMost) {
            turnLoop();
            const double now = monotonicSeconds();
            if (!fileSource->quiet()) {
                quietSince = -1;
            } else if (quietSince < 0) {
                quietSince = now;
            } else if (now - quietSince >= quietFor) {
                return;
            }
        }
    };

    // The start view, loaded over a fast link so that every run begins from the same state
    jumpTo(journey.at(0));
    settle(1.0, 60.0);
    fileSource->latency = latency;
    fileSource->resetCounts();
    turns = 0;
    TileWarmingStats& engine = tileWarmingStats();
    engine = TileWarmingStats{.enabled = true};

    const double began = monotonicSeconds();
    for (double t = 0; t < journey.seconds; t = monotonicSeconds() - began) {
        jumpTo(journey.at(t));
        turnLoop();
    }
    const size_t journeyTurns = turns;
    jumpTo(journey.at(journey.seconds));
    settle(0.5, 30.0);
    const double ended = monotonicSeconds();

    size_t viewTiles = 0, instant = 0, abandoned = 0, aheadFetched = 0, aheadUsed = 0, bothFetched = 0;
    double tileSeconds = 0, finestSeconds = 0;
    std::vector<double> waits;
    for (const auto& [url, stats] : fileSource->tiles) {
        if (stats.aheadFetched) {
            ++aheadFetched;
            if (stats.aheadUsed) ++aheadUsed;
            if (stats.viewFetched) ++bothFetched;
        }
        // A tile only looked up in the cache was never one the view waited on (an ancestor
        // tried as a stand-in)
        if (stats.firstAsked < 0 || !stats.wanted) continue;
        ++viewTiles;
        double waited;
        if (stats.ready >= 0) {
            waited = stats.ready - stats.firstAsked;
            waits.push_back(waited);
            if (waited < 0.1) ++instant;
        } else {
            ++abandoned;
            waited = (stats.gaveUp >= 0 ? stats.gaveUp : ended) - stats.firstAsked;
        }
        tileSeconds += waited;
        if (url.find("/17-") != std::string::npos) finestSeconds += waited;
    }
    std::sort(waits.begin(), waits.end());
    const double mean = waits.empty() ? 0 : std::accumulate(waits.begin(), waits.end(), 0.0) / waits.size();
    const double p90 = waits.empty() ? 0 : waits[static_cast<size_t>(0.9 * (waits.size() - 1))];

    std::printf(
        "WARMBENCH journey=%s pitch=%.0f latency=%.2f speed=%.0f turn=%.0f warming=%d lookahead=%.2f inflight=%zu "
        "handover=%.1f holdback=%d | missImage=%.1f missImageNear=%.1f missDem=%.1f missDemNear=%.1f | viewTiles=%zu "
        "instant=%zu tileSeconds=%.1f finestSeconds=%.1f meanWait=%.2f "
        "p90Wait=%.2f abandoned=%zu | viewRequests=%zu aheadRequests=%zu aheadFetched=%zu aheadUsed=%zu "
        "fetchedTwice=%zu aheadCanceledOnWire=%zu aheadCanceledWaiting=%zu viewCanceledOnWire=%zu | "
        "loopTurnsPerSecond=%.0f\n",
        journeyName.c_str(),
        pitch,
        latency,
        pointsPerSecond,
        turnRate,
        options.enabled ? 1 : 0,
        options.lookAheadSeconds,
        options.maxInFlight,
        options.handOverSeconds,
        options.holdBackLeaving ? 1 : 0,
        engine.missingTileSeconds[0],
        engine.missingNearTileSeconds[0],
        engine.missingTileSeconds[1],
        engine.missingNearTileSeconds[1],
        viewTiles,
        instant,
        tileSeconds,
        finestSeconds,
        mean,
        p90,
        abandoned,
        fileSource->viewStarted,
        fileSource->aheadStarted,
        aheadFetched,
        aheadUsed,
        bothFetched,
        fileSource->aheadCanceledOnWire,
        fileSource->aheadCanceledWaiting,
        fileSource->viewCanceledOnWire,
        journeyTurns / journey.seconds);
    std::fflush(stdout);
}
