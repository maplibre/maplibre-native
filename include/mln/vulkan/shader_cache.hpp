#pragma once

#include <mln/vulkan/renderer_backend.hpp>

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace mln {
namespace vulkan {

/// Keeps compiled shaders and driver pipeline data, so that a map does not have to compile GLSL to SPIR-V, and
/// SPIR-V to GPU code, that an earlier map has already compiled.
///
/// Without a directory the data is held in memory, and only maps of the same process share it. With a directory it is
/// held in files instead, which later processes read too. The files are only a cache: one that is missing, truncated
/// or written for another device is ignored, and deleting them is always safe.
///
/// All methods can be called from any thread. None of them throws on an I/O error.
class ShaderCache {
public:
    using Spirv = std::vector<uint32_t>;

    /// Pipeline data larger than this is not kept.
    static constexpr std::size_t maxPipelineDataSize = 16 * 1024 * 1024;

    ShaderCache() = default;
    explicit ShaderCache(std::string directory);
    ShaderCache(const ShaderCache&) = delete;
    ShaderCache& operator=(const ShaderCache&) = delete;

    /// The cache that all renderer backends of the process use
    static ShaderCache& shared();

    /// Sets the directory for the cache files, which is created if needed. An empty path keeps the data in memory.
    void setDirectory(std::string directory);

    /// Finds the SPIR-V compiled from `source`, which has to hold everything that affects the compiler's output
    std::optional<Spirv> getSpirv(std::string_view source) const;
    void putSpirv(std::string_view source, const Spirv& spirv);

    /// Finds the pipeline cache data that the driver of a device with these properties produced
    std::optional<std::string> getPipelineData(const vk::PhysicalDeviceProperties& properties) const;
    void putPipelineData(const vk::PhysicalDeviceProperties& properties, const std::string& data);

    /// Increases each time pipeline data is stored
    uint64_t getPipelineDataVersion() const { return pipelineDataVersion; }

private:
    std::optional<std::string> read(const std::string& name) const;
    void write(const std::string& name, std::string data);

    mutable std::mutex mutex;
    std::string directory;
    std::unordered_map<std::string, std::string> memory;
    std::atomic<uint64_t> pipelineDataVersion{0};
};

} // namespace vulkan
} // namespace mln
