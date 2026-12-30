#if MLN_RENDER_BACKEND_VULKAN
#include <mln/test/util.hpp>

#include <mln/gfx/headless_frontend.hpp>
#include <mln/map/map_options.hpp>
#include <mln/style/style.hpp>
#include <mln/test/map_adapter.hpp>
#include <mln/test/stub_file_source.hpp>
#include <mln/util/image.hpp>
#include <mln/util/io.hpp>
#include <mln/util/run_loop.hpp>
#include <mln/vulkan/renderer_backend.hpp>
#include <mln/vulkan/shader_cache.hpp>

#include <chrono>
#include <cstring>
#include <filesystem>

using namespace mln;
using vulkan::ShaderCache;

namespace {

class ShaderCacheTest : public ::testing::Test {
protected:
    void SetUp() override {
        std::filesystem::remove_all(root);
        properties.vendorID = 1;
        properties.deviceID = 2;
        properties.driverVersion = 3;
        properties.pipelineCacheUUID[0] = 4;
    }
    void TearDown() override { std::filesystem::remove_all(root); }

    std::vector<std::filesystem::path> files() const {
        std::vector<std::filesystem::path> result;
        if (std::filesystem::exists(directory)) {
            for (const auto& entry : std::filesystem::directory_iterator(directory)) result.push_back(entry.path());
        }
        return result;
    }

    static std::string pipelineData(const vk::PhysicalDeviceProperties& device, const std::string& payload) {
        VkPipelineCacheHeaderVersionOne header{};
        header.headerSize = sizeof(header);
        header.headerVersion = VK_PIPELINE_CACHE_HEADER_VERSION_ONE;
        header.vendorID = device.vendorID;
        header.deviceID = device.deviceID;
        std::memcpy(header.pipelineCacheUUID, device.pipelineCacheUUID.data(), VK_UUID_SIZE);
        return std::string(reinterpret_cast<const char*>(&header), sizeof(header)) + payload;
    }

    // Next to the files of other tests, as Android apps cannot write to the temporary directory of the system
    const std::string root = "test/fixtures/shader_cache";
    const std::string directory = root + "/nested";
    // Whole seconds, which every file system can store
    const std::filesystem::file_time_type yesterday = std::chrono::floor<std::chrono::seconds>(
        std::filesystem::file_time_type::clock::now() - std::chrono::hours(24));
    const ShaderCache::Spirv spirv{0x07230203, 1, 2, 3};
    vk::PhysicalDeviceProperties properties;
};

} // namespace

TEST_F(ShaderCacheTest, MemoryOnly) {
    ShaderCache cache;
    EXPECT_FALSE(cache.getSpirv("a"));
    cache.putSpirv("a", spirv);
    EXPECT_EQ(spirv, cache.getSpirv("a"));
    EXPECT_FALSE(cache.getSpirv("b"));
    EXPECT_TRUE(files().empty());
}

TEST_F(ShaderCacheTest, FilesOutliveTheCache) {
    ShaderCache(directory).putSpirv("a", spirv);
    EXPECT_EQ(1u, files().size());

    const ShaderCache cache(directory);
    EXPECT_EQ(spirv, cache.getSpirv("a"));
    EXPECT_FALSE(cache.getSpirv("b"));
}

TEST_F(ShaderCacheTest, IgnoresDamagedFiles) {
    ShaderCache cache(directory);
    cache.putSpirv("a", spirv);
    ASSERT_EQ(1u, files().size());
    const auto path = files().front().string();
    const auto content = util::read_file(path);

    auto flipped = content;
    flipped.back() ^= 1;
    for (const auto& damaged : {std::string(), content.substr(0, 10), content.substr(0, content.size() - 4), flipped}) {
        util::write_file(path, damaged);
        EXPECT_FALSE(cache.getSpirv("a"));
    }

    cache.putSpirv("a", spirv);
    EXPECT_EQ(spirv, cache.getSpirv("a"));
}

TEST_F(ShaderCacheTest, UnusableDirectory) {
    std::filesystem::create_directories(root);
    util::write_file(directory, "a file where the directory should be");

    ShaderCache cache(directory);
    cache.putSpirv("a", spirv);
    EXPECT_FALSE(cache.getSpirv("a"));
}

TEST_F(ShaderCacheTest, PipelineDataBelongsToOneDriver) {
    ShaderCache cache(directory);
    const auto data = pipelineData(properties, "payload");
    const auto version = cache.getPipelineDataVersion();
    cache.putPipelineData(properties, data);
    EXPECT_EQ(data, cache.getPipelineData(properties));
    EXPECT_LT(version, cache.getPipelineDataVersion());

    auto updatedDriver = properties;
    updatedDriver.driverVersion = 4;
    EXPECT_FALSE(cache.getPipelineData(updatedDriver));

    auto otherDevice = properties;
    otherDevice.deviceID = 5;
    EXPECT_FALSE(cache.getPipelineData(otherDevice));

    cache.putPipelineData(otherDevice, data);
    EXPECT_FALSE(cache.getPipelineData(otherDevice));
}

TEST_F(ShaderCacheTest, FlushWritesPipelineData) {
    const auto data = pipelineData(properties, "payload");
    ShaderCache cache(directory);
    cache.putPipelineData(properties, data);
    EXPECT_EQ(data, cache.getPipelineData(properties));
    EXPECT_FALSE(ShaderCache(directory).getPipelineData(properties));

    cache.flush();
    EXPECT_EQ(data, cache.getPipelineData(properties));
    EXPECT_EQ(data, ShaderCache(directory).getPipelineData(properties));
}

TEST_F(ShaderCacheTest, FlushRemovesAbandonedFiles) {
    const std::string abandoned = directory + "/abandoned.tmp";
    const std::string inUse = directory + "/in-use.tmp";
    std::filesystem::create_directories(directory);
    util::write_file(abandoned, "");
    util::write_file(inUse, "");
    std::filesystem::last_write_time(abandoned, yesterday);

    ShaderCache cache(directory);
    cache.putSpirv("a", spirv);
    cache.flush();
    EXPECT_FALSE(std::filesystem::exists(abandoned));
    EXPECT_TRUE(std::filesystem::exists(inUse));
    EXPECT_EQ(spirv, cache.getSpirv("a"));
}

namespace {

constexpr auto circleLayer =
    R"({"id": "circle", "type": "circle", "source": "line", "paint": {"circle-radius": 10, "circle-color": "red"}})";
constexpr auto lineLayer =
    R"({"id": "line", "type": "line", "source": "line", "paint": {"line-width": 5, "line-color": "blue"}})";

class TestMap {
public:
    explicit TestMap(const std::string& layers)
        : map(frontend,
              MapObserver::nullObserver(),
              std::make_shared<StubFileSource>(),
              MapOptions().withMapMode(MapMode::Static).withSize(frontend.getSize())) {
        map.getStyle().loadJSON(R"({"version": 8, "sources": {"line": {"type": "geojson", "data":
            {"type": "LineString", "coordinates": [[-50, 0], [50, 0]]}}}, "layers": [)" +
                                layers + "]}");
    }

    PremultipliedImage render() { return frontend.render(map).image; }

    // Some drivers, such as lavapipe, only ever return the header
    bool driverKeepsPipelines() {
        const auto& backend = static_cast<const vulkan::RendererBackend&>(*frontend.getBackend());
        std::size_t size = 0;
        const auto result = backend.getDevice()->getPipelineCacheData(
            backend.getPipelineCache(), &size, nullptr, backend.getDispatcher());
        return result == vk::Result::eSuccess && size > sizeof(VkPipelineCacheHeaderVersionOne);
    }

private:
    HeadlessFrontend frontend{{64, 64}, 1};
    MapAdapter map;
};

} // namespace

TEST_F(ShaderCacheTest, MapsReuseShadersAndPipelines) {
    util::RunLoop loop;
    auto& cache = ShaderCache::shared();
    cache.setDirectory(directory);
    const auto initialVersion = cache.getPipelineDataVersion();

    PremultipliedImage compiled;
    bool keepsPipelines = false;
    {
        TestMap map(circleLayer);
        compiled = map.render();
        keepsPipelines = map.driverKeepsPipelines();
    }
    cache.flush();
    const auto version = cache.getPipelineDataVersion();
    EXPECT_EQ(keepsPipelines, version > initialVersion);

    // A shader that is not found is compiled and written again, which changes the time
    const auto stored = files();
    EXPECT_GE(stored.size(), keepsPipelines ? 3u : 2u);
    for (const auto& file : stored) std::filesystem::last_write_time(file, yesterday);

    const auto reused = TestMap(circleLayer).render();
    cache.flush();
    EXPECT_EQ(version, cache.getPipelineDataVersion());
    EXPECT_EQ(stored.size(), files().size());
    for (const auto& file : stored) EXPECT_EQ(yesterday, std::filesystem::last_write_time(file)) << file;

    ASSERT_TRUE(compiled.valid());
    ASSERT_EQ(compiled.size, reused.size);
    EXPECT_EQ(0, std::memcmp(compiled.data.get(), reused.data.get(), compiled.bytes()));

    cache.setDirectory({});
}

TEST_F(ShaderCacheTest, MapsKeepEachOthersPipelines) {
    util::RunLoop loop;
    auto& cache = ShaderCache::shared();
    cache.setDirectory(directory);

    {
        TestMap circles(circleLayer);
        TestMap lines(lineLayer);
        circles.render();
        lines.render();
    }
    const auto version = cache.getPipelineDataVersion();

    TestMap(std::string(circleLayer) + "," + lineLayer).render();
    EXPECT_EQ(version, cache.getPipelineDataVersion());

    cache.setDirectory({});
}

#endif
