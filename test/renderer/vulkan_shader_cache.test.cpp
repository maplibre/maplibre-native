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
#include <mln/vulkan/shader_cache.hpp>

#include <chrono>
#include <cstring>
#include <filesystem>
#include <thread>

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

    // Data whose own header names another device is not stored
    cache.putPipelineData(otherDevice, data);
    EXPECT_FALSE(cache.getPipelineData(otherDevice));
}

// A map drawn with stored shaders and pipelines looks the same as one that compiled them, and stores nothing new
TEST_F(ShaderCacheTest, MapsReuseShadersAndPipelines) {
    util::RunLoop loop;
    auto& cache = ShaderCache::shared();
    cache.setDirectory(directory);

    const auto render = [&] {
        HeadlessFrontend frontend{{64, 64}, 1};
        MapAdapter map(frontend,
                       MapObserver::nullObserver(),
                       std::make_shared<StubFileSource>(),
                       MapOptions().withMapMode(MapMode::Static).withSize(frontend.getSize()));
        map.getStyle().loadJSON(R"STYLE({
          "version": 8,
          "sources": {"point": {"type": "geojson", "data": {"type": "Point", "coordinates": [0, 0]}}},
          "layers": [
            {"id": "background", "type": "background", "paint": {"background-color": "green"}},
            {"id": "circle", "type": "circle", "source": "point", "paint": {"circle-radius": 10, "circle-color": "red"}}
          ]
        })STYLE");
        return frontend.render(map).image;
    };
    const auto storedPipelines = [&] {
        for (const auto& path : files()) {
            const auto name = path.filename().string();
            if (name.starts_with("pipelines-") && path.extension() != ".tmp") return true;
        }
        return false;
    };

    const auto compiled = render();
    // Pipeline data is written on another thread
    for (int i = 0; i < 200 && !storedPipelines(); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    EXPECT_TRUE(storedPipelines());
    const auto fileCount = files().size();
    EXPECT_GT(fileCount, 2u);
    const auto version = cache.getPipelineDataVersion();

    const auto reused = render();
    EXPECT_EQ(fileCount, files().size());
    EXPECT_EQ(version, cache.getPipelineDataVersion());

    ASSERT_TRUE(compiled.valid());
    ASSERT_EQ(compiled.size, reused.size);
    EXPECT_EQ(0, std::memcmp(compiled.data.get(), reused.data.get(), compiled.bytes()));

    cache.setDirectory({});
}

#endif
