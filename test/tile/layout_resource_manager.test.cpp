#include <mln/plugin/plugin_registry.hpp>
#include <mln/test/stub_file_source.hpp>
#include <mln/tile/layout_resource_manager.hpp>
#include <mln/storage/response.hpp>
#include <mln/util/run_loop.hpp>

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <functional>
#include <thread>
#include <vector>

using namespace mln;

namespace {

class Requestor final : public LayoutResourceRequestor {
public:
    void onLayoutResourcesAvailable(LayoutResourceMap resources) override {
        ++calls;
        for (auto& [url, resource] : resources) received.insert_or_assign(url, std::move(resource));
    }

    unsigned calls = 0;
    LayoutResourceMap received;
};

struct Fixture {
    util::RunLoop loop;
    StubFileSource fileSource{StubFileSource::ResponseType::Manual};
    LayoutResourceManager manager;
    std::vector<std::string> requested;
    bool fail = false;
    Response::Error::Reason failReason = Response::Error::Reason::NotFound;
    std::optional<Timestamp> retryAfter;

    Fixture() {
        fileSource.response = [this](const Resource& resource) -> std::optional<Response> {
            requested.push_back(resource.url);
            Response response;
            if (fail) {
                response.error = std::make_unique<Response::Error>(failReason, "failed", retryAfter);
            } else {
                response.data = std::make_shared<std::string>("bytes of " + resource.url);
            }
            return response;
        };
    }
};

} // namespace

TEST(LayoutResourceManager, LoadsAUrlOnceForAllRequestorsThatWaitForIt) {
    Fixture fixture;
    Requestor first, second;
    fixture.manager.getResources(first, {"asset://car.glb"}, &fixture.fileSource);
    fixture.manager.getResources(second, {"asset://car.glb", "asset://truck.glb"}, &fixture.fileSource);
    EXPECT_EQ(0u, first.calls);
    EXPECT_EQ(0u, second.calls);

    fixture.fileSource.respondToAll();

    EXPECT_EQ((std::vector<std::string>{"asset://car.glb", "asset://truck.glb"}), [&] {
        auto urls = fixture.requested;
        std::sort(urls.begin(), urls.end());
        return urls;
    }());
    ASSERT_EQ(1u, first.received.size());
    ASSERT_EQ(2u, second.received.size());
    EXPECT_EQ(first.received.at("asset://car.glb"), second.received.at("asset://car.glb"));
    ASSERT_TRUE(second.received.at("asset://truck.glb")->data);
    EXPECT_EQ("bytes of asset://truck.glb", *second.received.at("asset://truck.glb")->data);
}

TEST(LayoutResourceManager, HandsOutALoadedResourceAtOnceWhileATileUsesIt) {
    Fixture fixture;
    Requestor first, second;
    fixture.manager.getResources(first, {"asset://car.glb"}, &fixture.fileSource);
    fixture.fileSource.respondToAll();

    fixture.manager.getResources(second, {"asset://car.glb"}, &fixture.fileSource);
    EXPECT_EQ(1u, second.calls);
    EXPECT_EQ(first.received.at("asset://car.glb"), second.received.at("asset://car.glb"));
    EXPECT_EQ(1u, fixture.requested.size());
}

TEST(LayoutResourceManager, RequestsAgainOnceNoTileUsesTheResource) {
    Fixture fixture;
    std::weak_ptr<const LayoutResource> released;
    {
        Requestor first;
        fixture.manager.getResources(first, {"asset://car.glb"}, &fixture.fileSource);
        fixture.fileSource.respondToAll();
        released = first.received.at("asset://car.glb");
        fixture.manager.removeRequestor(first);
    }
    EXPECT_TRUE(released.expired());

    Requestor second;
    fixture.manager.getResources(second, {"asset://car.glb"}, &fixture.fileSource);
    EXPECT_EQ(0u, second.calls);
    fixture.fileSource.respondToAll();
    EXPECT_EQ(1u, second.calls);
    EXPECT_EQ(2u, fixture.requested.size());
}

TEST(LayoutResourceManager, HandsOutAFailedLoadWithoutDataUntilItsRetryTime) {
    Fixture fixture;
    fixture.fail = true;
    Requestor first, second;
    fixture.manager.getResources(first, {"asset://car.glb"}, &fixture.fileSource);
    fixture.fileSource.respondToAll();
    ASSERT_EQ(1u, first.received.size());
    EXPECT_EQ(nullptr, first.received.at("asset://car.glb")->data);

    // A missing file is not requested again by the next tile; it gets the failure at once.
    fixture.fail = false;
    fixture.manager.getResources(second, {"asset://car.glb"}, &fixture.fileSource);
    ASSERT_EQ(1u, second.calls);
    EXPECT_EQ(nullptr, second.received.at("asset://car.glb")->data);
    EXPECT_EQ(1u, fixture.requested.size());
}

TEST(LayoutResourceManager, RequestsAFailedUrlAgainOnceItsRetryTimeHasPassed) {
    Fixture fixture;
    fixture.fail = true;
    // A rate limit whose retry time has already passed.
    fixture.failReason = Response::Error::Reason::RateLimit;
    fixture.retryAfter = util::now() - Seconds(1);
    Requestor first, second;
    fixture.manager.getResources(first, {"asset://car.glb"}, &fixture.fileSource);
    fixture.fileSource.respondToAll();
    EXPECT_EQ(nullptr, first.received.at("asset://car.glb")->data);

    fixture.fail = false;
    fixture.manager.getResources(second, {"asset://car.glb"}, &fixture.fileSource);
    EXPECT_EQ(0u, second.calls);
    fixture.fileSource.respondToAll();
    ASSERT_TRUE(second.received.at("asset://car.glb")->data);
    EXPECT_EQ(2u, fixture.requested.size());
}

TEST(LayoutResourceManager, HandsOutResourcesWithoutDataWithoutAFileSource) {
    Fixture fixture;
    Requestor requestor;
    fixture.manager.getResources(requestor, {"asset://car.glb"}, nullptr);
    EXPECT_EQ(1u, requestor.calls);
    EXPECT_EQ(nullptr, requestor.received.at("asset://car.glb")->data);
}

TEST(LayoutResourceManager, StopsNotifyingARemovedRequestor) {
    Fixture fixture;
    Requestor removed, kept;
    fixture.manager.getResources(removed, {"asset://car.glb"}, &fixture.fileSource);
    fixture.manager.getResources(kept, {"asset://car.glb"}, &fixture.fileSource);
    fixture.manager.removeRequestor(removed);
    fixture.fileSource.respondToAll();
    EXPECT_EQ(0u, removed.calls);
    EXPECT_EQ(1u, kept.calls);
}

TEST(LayoutResourceManager, CancelsARequestNoTileWaitsFor) {
    Fixture fixture;
    Requestor requestor;
    fixture.manager.getResources(requestor, {"asset://car.glb"}, &fixture.fileSource);
    fixture.manager.removeRequestor(requestor);
    fixture.fileSource.respondToAll();
    EXPECT_TRUE(fixture.requested.empty());
}

TEST(LayoutResourceManager, TakesAnAnswerTheFileSourceGivesInsideTheRequest) {
    util::RunLoop loop;
    StubFileSource fileSource{StubFileSource::ResponseType::Synchronous};
    fileSource.response = [](const Resource& resource) -> std::optional<Response> {
        Response response;
        response.data = std::make_shared<std::string>("bytes of " + resource.url);
        return response;
    };
    LayoutResourceManager manager;
    Requestor requestor;
    manager.getResources(requestor, {"asset://car.glb"}, &fileSource);
    EXPECT_EQ(1u, requestor.calls);
    ASSERT_TRUE(requestor.received.at("asset://car.glb")->data);
    EXPECT_EQ("bytes of asset://car.glb", *requestor.received.at("asset://car.glb")->data);
}

namespace {

class CallbackRequestor final : public LayoutResourceRequestor {
public:
    explicit CallbackRequestor(std::function<void()> callback_)
        : callback(std::move(callback_)) {}
    void onLayoutResourcesAvailable(LayoutResourceMap) override { callback(); }

private:
    std::function<void()> callback;
};

} // namespace

// A tile's destructor removes the tile on a worker thread. The removal waits until a notification that has started
// returns, so that the tile is never called once its destructor goes on.
TEST(LayoutResourceManager, RemovingARequestorOnAnotherThreadWaitsForItsNotification) {
    Fixture fixture;
    std::thread remover;
    std::atomic<bool> removed{false};
    bool removedDuringNotification = true;
    CallbackRequestor* self = nullptr;
    CallbackRequestor requestor([&] {
        remover = std::thread([&] {
            fixture.manager.removeRequestor(*self);
            removed = true;
        });
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        removedDuringNotification = removed;
    });
    self = &requestor;
    fixture.manager.getResources(requestor, {"asset://car.glb"}, &fixture.fileSource);
    fixture.fileSource.respondToAll();
    remover.join();
    EXPECT_FALSE(removedDuringNotification);
    EXPECT_TRUE(removed);
}

namespace {

std::atomic<int> resourcesCreated{0};
std::atomic<int> resourcesDestroyed{0};

mln_plugin_status createResource(mln_plugin_string, const uint8_t* data, size_t size, void** handle) {
    ++resourcesCreated;
    const std::string bytes(reinterpret_cast<const char*>(data), size);
    *handle = new std::string(bytes);
    // A broken file still hands its handle to the host, which must destroy it.
    return bytes == "broken" ? MLN_PLUGIN_STATUS_CALLBACK_ERROR : MLN_PLUGIN_STATUS_OK;
}

void destroyResource(void* handle) {
    ++resourcesDestroyed;
    delete static_cast<std::string*>(handle);
}

plugin::RegisteredLayerPtr resourceLayerType(const char* type) {
    plugin::LayerType layerType;
    layerType.type = type;
    layerType.createResource = createResource;
    layerType.destroyResource = destroyResource;
    return std::make_shared<const plugin::RegisteredLayer>(std::move(layerType));
}

} // namespace

TEST(LayoutResource, CreatesAHandleOncePerLayerTypeAcrossThreads) {
    resourcesCreated = resourcesDestroyed = 0;
    const auto layerType = resourceLayerType("test.resource");
    const auto otherLayerType = resourceLayerType("test.other-resource");
    {
        const LayoutResource resource(std::make_shared<const std::string>("bytes"));
        std::vector<std::shared_ptr<const PluginResourceHandle>> made(8);
        std::vector<std::thread> threads;
        for (auto& result : made) {
            threads.emplace_back([&] { result = resource.handle(*layerType, "asset://car.glb"); });
        }
        for (auto& thread : threads) thread.join();
        EXPECT_EQ(1, resourcesCreated.load());
        ASSERT_TRUE(made.front());
        EXPECT_EQ("bytes", *static_cast<const std::string*>(made.front()->value));
        for (const auto& result : made) EXPECT_EQ(made.front(), result);

        EXPECT_NE(made.front(), resource.handle(*otherLayerType, "asset://car.glb"));
        EXPECT_EQ(2, resourcesCreated.load());
        EXPECT_EQ(0, resourcesDestroyed.load());
    }
    // Each handle is destroyed once, with the resource.
    EXPECT_EQ(2, resourcesDestroyed.load());
}

TEST(LayoutResource, CreatesNothingFromAFailedLoad) {
    resourcesCreated = resourcesDestroyed = 0;
    const auto layerType = resourceLayerType("test.failed-resource");
    const LayoutResource resource(nullptr);
    EXPECT_EQ(nullptr, resource.handle(*layerType, "asset://car.glb"));
    EXPECT_EQ(0, resourcesCreated.load());
}

TEST(LayoutResource, DestroysTheHandleOfAFailedCreation) {
    resourcesCreated = resourcesDestroyed = 0;
    const auto layerType = resourceLayerType("test.broken-resource");
    const LayoutResource resource(std::make_shared<const std::string>("broken"));
    EXPECT_EQ(nullptr, resource.handle(*layerType, "asset://car.glb"));
    EXPECT_EQ(nullptr, resource.handle(*layerType, "asset://car.glb"));
    // Created once, and its handle destroyed at once.
    EXPECT_EQ(1, resourcesCreated.load());
    EXPECT_EQ(1, resourcesDestroyed.load());
}
