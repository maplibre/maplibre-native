#include <mln/vulkan/shader_cache.hpp>

#include <mln/util/filesystem.hpp>
#include <mln/util/instrumentation.hpp>
#include <mln/util/io.hpp>
#include <mln/util/logging.hpp>

#include <chrono>
#include <cstring>
#include <filesystem>
#include <random>
#include <utility>

namespace mln {
namespace vulkan {

namespace {

constexpr uint32_t entryMagic = 0x314e4c4d; // "MLN1"

constexpr auto temporaryExtension = ".tmp";

struct EntryHeader {
    uint32_t magic;
    uint32_t reserved;
    uint64_t size;
    uint64_t checksum;
};
static_assert(sizeof(EntryHeader) == 24);

// The hash has to be the same in every process, which `std::hash` does not promise (FNV-1a)
uint64_t stableHash(std::string_view data, uint64_t hash = 14695981039346656037ull) {
    for (const char c : data) {
        hash = (hash ^ static_cast<uint8_t>(c)) * 1099511628211ull;
    }
    return hash;
}

std::string toHex(uint64_t value) {
    constexpr auto digits = "0123456789abcdef";
    std::string result(16, '0');
    for (auto it = result.rbegin(); it != result.rend(); ++it, value >>= 4) {
        *it = digits[value & 0xf];
    }
    return result;
}

std::string spirvName(std::string_view source) {
    // Two independent hashes and the size make a collision between two shaders practically impossible
    return "spirv-" + toHex(stableHash(source)) + toHex(stableHash(source, 0x9e3779b97f4a7c15ull)) + "-" +
           std::to_string(source.size());
}

std::string pipelineName(const vk::PhysicalDeviceProperties& properties) {
    std::string id = std::to_string(properties.vendorID) + "-" + std::to_string(properties.deviceID) + "-" +
                     std::to_string(properties.driverVersion) + "-";
    id.append(reinterpret_cast<const char*>(properties.pipelineCacheUUID.data()), VK_UUID_SIZE);
    return "pipelines-" + toHex(stableHash(id));
}

// Drivers should reject data that they cannot use, but some crash on it instead
bool isPipelineDataCompatible(const std::string& data, const vk::PhysicalDeviceProperties& properties) {
    VkPipelineCacheHeaderVersionOne header;
    if (data.size() < sizeof(header)) return false;
    std::memcpy(&header, data.data(), sizeof(header));

    return header.headerSize >= sizeof(header) && header.headerSize <= data.size() &&
           header.headerVersion == VK_PIPELINE_CACHE_HEADER_VERSION_ONE && header.vendorID == properties.vendorID &&
           header.deviceID == properties.deviceID &&
           std::memcmp(header.pipelineCacheUUID, properties.pipelineCacheUUID.data(), VK_UUID_SIZE) == 0;
}

// Left behind when the process is killed during a write. Recent ones may still be in use by another process.
void removeAbandonedFiles(const std::string& directory) {
    std::error_code error;
    const auto oldest = std::filesystem::file_time_type::clock::now() - std::chrono::hours(1);
    for (std::filesystem::directory_iterator it(util::pathFromUTF8(directory), error), end; !error && it != end;
         it.increment(error)) {
        if (it->path().extension() != temporaryExtension) continue;
        std::error_code ignored;
        const auto time = it->last_write_time(ignored);
        if (!ignored && time < oldest) std::filesystem::remove(it->path(), ignored);
    }
}

std::string pack(const std::string& data) {
    const EntryHeader header{.magic = entryMagic, .reserved = 0, .size = data.size(), .checksum = stableHash(data)};
    std::string entry(sizeof(header), '\0');
    std::memcpy(entry.data(), &header, sizeof(header));
    return entry + data;
}

std::optional<std::string> unpack(const std::string& entry) {
    EntryHeader header;
    if (entry.size() < sizeof(header)) return std::nullopt;
    std::memcpy(&header, entry.data(), sizeof(header));

    std::string data = entry.substr(sizeof(header));
    if (header.magic != entryMagic || header.size != data.size() || header.checksum != stableHash(data)) {
        return std::nullopt;
    }
    return data;
}

} // namespace

ShaderCache::ShaderCache(std::string directory_)
    : directory(std::move(directory_)) {}

ShaderCache& ShaderCache::shared() {
    // Never destroyed, as render threads can outlive static objects when the process exits
    static auto* cache = new ShaderCache();
    return *cache;
}

void ShaderCache::setDirectory(std::string directory_) {
    std::scoped_lock lock(mutex);
    if (directory == directory_) return;
    directory = std::move(directory_);
    memory.clear();
    pipelineData.clear();
}

std::optional<std::string> ShaderCache::read(const std::string& name) const {
    std::string path;
    {
        std::scoped_lock lock(mutex);
        if (directory.empty()) {
            const auto it = memory.find(name);
            return it == memory.end() ? std::nullopt : std::make_optional(it->second);
        }
        path = directory + "/" + name;
    }

    const auto entry = util::readFile(path);
    return entry ? unpack(*entry) : std::nullopt;
}

void ShaderCache::write(const std::string& path, const std::string& name, const std::string& data) const {
    std::string temporaryPath;
    try {
        std::filesystem::create_directories(util::pathFromUTF8(path));
        const auto file = util::pathFromUTF8(path + "/" + name);
        const auto suffix = toHex((uint64_t{std::random_device{}()} << 32) | std::random_device{}());
        temporaryPath = path + "/" + name + "." + suffix + temporaryExtension;
        util::write_file(temporaryPath, pack(data));
        std::filesystem::rename(util::pathFromUTF8(temporaryPath), file);
    } catch (const std::exception& e) {
        Log::Warning(Event::Shader, std::string("Failed to write to the shader cache: ") + e.what());
        if (!temporaryPath.empty()) {
            std::error_code ignored;
            std::filesystem::remove(util::pathFromUTF8(temporaryPath), ignored);
        }
    }
}

void ShaderCache::flush() {
    MLN_TRACE_FUNC();

    // One at a time, so that older data never replaces newer data
    std::scoped_lock flushLock(flushMutex);

    std::string path;
    decltype(pipelineData) pending;
    {
        std::scoped_lock lock(mutex);
        if (directory.empty()) return;
        path = directory;
        pending = pipelineData;
    }

    for (const auto& [name, data] : pending) {
        write(path, name, *data);

        std::scoped_lock lock(mutex);
        const auto it = pipelineData.find(name);
        if (it != pipelineData.end() && it->second == data) pipelineData.erase(it);
    }

    removeAbandonedFiles(path);
}

std::optional<ShaderCache::Spirv> ShaderCache::getSpirv(std::string_view source) const {
    MLN_TRACE_FUNC();

    const auto data = read(spirvName(source));
    if (!data || data->empty() || data->size() % sizeof(uint32_t) != 0) return std::nullopt;

    Spirv spirv(data->size() / sizeof(uint32_t));
    std::memcpy(spirv.data(), data->data(), data->size());
    return spirv;
}

void ShaderCache::putSpirv(std::string_view source, const Spirv& spirv) {
    MLN_TRACE_FUNC();

    if (spirv.empty()) return;
    const auto name = spirvName(source);
    std::string data(reinterpret_cast<const char*>(spirv.data()), spirv.size() * sizeof(uint32_t));

    std::string path;
    {
        std::scoped_lock lock(mutex);
        if (directory.empty()) {
            memory.insert_or_assign(name, std::move(data));
            return;
        }
        path = directory;
    }
    write(path, name, data);
}

std::optional<std::string> ShaderCache::getPipelineData(const vk::PhysicalDeviceProperties& properties) const {
    MLN_TRACE_FUNC();

    const auto name = pipelineName(properties);
    {
        std::scoped_lock lock(mutex);
        if (const auto it = pipelineData.find(name); it != pipelineData.end()) return *it->second;
    }

    auto data = read(name);
    return data && isPipelineDataCompatible(*data, properties) ? std::move(data) : std::nullopt;
}

void ShaderCache::putPipelineData(const vk::PhysicalDeviceProperties& properties, std::string data) {
    MLN_TRACE_FUNC();

    if (data.size() > maxPipelineDataSize || !isPipelineDataCompatible(data, properties)) return;
    auto name = pipelineName(properties);
    auto shared = std::make_shared<const std::string>(std::move(data));

    std::scoped_lock lock(mutex);
    pipelineData.insert_or_assign(std::move(name), std::move(shared));
    ++pipelineDataVersion;
}

} // namespace vulkan
} // namespace mln
