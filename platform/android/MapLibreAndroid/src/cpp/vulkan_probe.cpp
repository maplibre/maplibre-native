#include <android/log.h>
#include <dlfcn.h>
#include <jni.h>
#include <vulkan/vulkan.h>
#include <vulkan/vulkan_android.h>

#include <cstdint>
#include <vector>

namespace {

template <typename... Args>
void logFailure(const char* format, Args... args) {
    __android_log_print(ANDROID_LOG_WARN, "Mbgl-VulkanProbe", format, args...);
}

struct VulkanFunctions {
    PFN_vkCreateInstance createInstance = nullptr;
    PFN_vkDestroyInstance destroyInstance = nullptr;
    PFN_vkEnumeratePhysicalDevices enumeratePhysicalDevices = nullptr;
    PFN_vkGetPhysicalDeviceQueueFamilyProperties getQueueFamilyProperties = nullptr;
    PFN_vkCreateDevice createDevice = nullptr;
    PFN_vkDestroyDevice destroyDevice = nullptr;
};

template <typename Function>
bool loadFunction(void* library, const char* name, Function& function) {
    function = reinterpret_cast<Function>(dlsym(library, name));
    if (function == nullptr) {
        logFailure("%s not found", name);
        return false;
    }
    return true;
}

bool loadFunctions(void* library, VulkanFunctions& vk) {
    return loadFunction(library, "vkCreateInstance", vk.createInstance) &&
           loadFunction(library, "vkDestroyInstance", vk.destroyInstance) &&
           loadFunction(library, "vkEnumeratePhysicalDevices", vk.enumeratePhysicalDevices) &&
           loadFunction(library, "vkGetPhysicalDeviceQueueFamilyProperties", vk.getQueueFamilyProperties) &&
           loadFunction(library, "vkCreateDevice", vk.createDevice) &&
           loadFunction(library, "vkDestroyDevice", vk.destroyDevice);
}

// Mirrors the requirements of RendererBackend::initDevice, except for those that need a surface.
bool isDeviceSupported(const VulkanFunctions& vk, VkPhysicalDevice physicalDevice) {
    uint32_t queueFamilyCount = 0;
    vk.getQueueFamilyProperties(physicalDevice, &queueFamilyCount, nullptr);
    std::vector<VkQueueFamilyProperties> queueFamilies(queueFamilyCount);
    vk.getQueueFamilyProperties(physicalDevice, &queueFamilyCount, queueFamilies.data());

    for (uint32_t queueIndex = 0; queueIndex < queueFamilyCount; ++queueIndex) {
        const auto& queueFamily = queueFamilies[queueIndex];
        if (queueFamily.queueCount == 0 || (queueFamily.queueFlags & VK_QUEUE_GRAPHICS_BIT) == 0) {
            continue;
        }

        const float queuePriority = 1.0f;
        VkDeviceQueueCreateInfo queueInfo{};
        queueInfo.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
        queueInfo.queueFamilyIndex = queueIndex;
        queueInfo.queueCount = 1;
        queueInfo.pQueuePriorities = &queuePriority;

        // Device creation fails if the swapchain extension is missing.
        const char* const extensions[] = {VK_KHR_SWAPCHAIN_EXTENSION_NAME};
        VkDeviceCreateInfo deviceInfo{};
        deviceInfo.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
        deviceInfo.queueCreateInfoCount = 1;
        deviceInfo.pQueueCreateInfos = &queueInfo;
        deviceInfo.enabledExtensionCount = 1;
        deviceInfo.ppEnabledExtensionNames = extensions;

        VkDevice device = VK_NULL_HANDLE;
        const VkResult result = vk.createDevice(physicalDevice, &deviceInfo, nullptr, &device);
        if (result == VK_SUCCESS) {
            vk.destroyDevice(device, nullptr);
            return true;
        }
        logFailure("vkCreateDevice failed: %d", result);
    }
    return false;
}

bool hasSupportedDevice(const VulkanFunctions& vk, VkInstance instance) {
    uint32_t count = 0;
    VkResult result = vk.enumeratePhysicalDevices(instance, &count, nullptr);
    if (result != VK_SUCCESS || count == 0) {
        logFailure("No physical devices found: %d", result);
        return false;
    }
    std::vector<VkPhysicalDevice> physicalDevices(count);
    result = vk.enumeratePhysicalDevices(instance, &count, physicalDevices.data());
    if (result != VK_SUCCESS) {
        logFailure("vkEnumeratePhysicalDevices failed: %d", result);
        return false;
    }
    for (uint32_t index = 0; index < count; ++index) {
        if (isDeviceSupported(vk, physicalDevices[index])) {
            return true;
        }
    }
    logFailure("None of the %u physical devices is usable", count);
    return false;
}

bool probeVulkan(void* library) {
    VulkanFunctions vk;
    if (!loadFunctions(library, vk)) {
        return false;
    }

    // Same values as in RendererBackend::initInstance. Although this is optional in Vulkan, some drivers (such as the
    // one of the Android emulator) don't report any physical devices without it.
    VkApplicationInfo appInfo{};
    appInfo.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    appInfo.pApplicationName = "maplibre-native";
    appInfo.applicationVersion = 1;
    appInfo.pEngineName = "maplibre-native";
    appInfo.engineVersion = 1;
    appInfo.apiVersion = VK_API_VERSION_1_0;

    // Instance creation fails if either of the extensions needed to render to a window is missing.
    const char* const extensions[] = {VK_KHR_SURFACE_EXTENSION_NAME, VK_KHR_ANDROID_SURFACE_EXTENSION_NAME};
    VkInstanceCreateInfo instanceInfo{};
    instanceInfo.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    instanceInfo.pApplicationInfo = &appInfo;
    instanceInfo.enabledExtensionCount = 2;
    instanceInfo.ppEnabledExtensionNames = extensions;

    VkInstance instance = VK_NULL_HANDLE;
    const VkResult result = vk.createInstance(&instanceInfo, nullptr, &instance);
    if (result != VK_SUCCESS) {
        logFailure("vkCreateInstance failed: %d", result);
        return false;
    }
    const bool supported = hasSupportedDevice(vk, instance);
    vk.destroyInstance(instance, nullptr);
    return supported;
}

} // namespace

extern "C" JNIEXPORT jboolean JNICALL Java_org_maplibre_android_RenderingEngine_nativeIsVulkanSupported(JNIEnv*,
                                                                                                        jclass) {
    // Loaded dynamically because libvulkan.so is not available on all supported API levels.
    void* library = dlopen("libvulkan.so", RTLD_NOW | RTLD_LOCAL);
    if (library == nullptr) {
        logFailure("Failed to load libvulkan.so: %s", dlerror());
        return JNI_FALSE;
    }
    const bool supported = probeVulkan(library);
    dlclose(library);
    return supported ? JNI_TRUE : JNI_FALSE;
}
