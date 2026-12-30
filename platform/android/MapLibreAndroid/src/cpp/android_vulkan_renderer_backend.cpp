#include "android_vulkan_renderer_backend.hpp"

#include <mln/gfx/backend_scope.hpp>
#include <mln/vulkan/context.hpp>
#include <mln/vulkan/renderable_resource.hpp>

#include <cassert>
#include <vulkan/vulkan_android.h>

namespace mln {
namespace android {

class AndroidVulkanRenderableResource final : public mln::vulkan::SurfaceRenderableResource {
public:
    AndroidVulkanRenderableResource(AndroidVulkanRendererBackend& backend_)
        : SurfaceRenderableResource(backend_) {}

    std::vector<const char*> getDeviceExtensions() override {
        return {
            VK_KHR_SWAPCHAIN_EXTENSION_NAME,
        };
    }

    void createPlatformSurface() override {
        auto& backendImpl = static_cast<AndroidVulkanRendererBackend&>(backend);
        const vk::AndroidSurfaceCreateInfoKHR createInfo({}, backendImpl.getWindow());
        surface = backendImpl.getInstance()->createAndroidSurfaceKHRUnique(
            createInfo, nullptr, backendImpl.getDispatcher());

        const int apiLevel = android_get_device_api_level();
        if (apiLevel < __ANDROID_API_Q__) {
            setSurfaceTransformPollingInterval(30);
        }
    }

    void bind() override {}
    void swap() override {
        vulkan::SurfaceRenderableResource::swap();

        const auto& swapBehaviour = static_cast<AndroidVulkanRendererBackend&>(backend).getSwapBehavior();
        if (swapBehaviour == gfx::Renderable::SwapBehaviour::Flush) {
            static_cast<vulkan::Context&>(backend.getContext()).waitFrame();
        }
    }

private:
};

AndroidVulkanRendererBackend::AndroidVulkanRendererBackend(ANativeWindow* window_)
    : vulkan::RendererBackend(gfx::ContextMode::Unique),
      vulkan::Renderable({64, 64}, std::make_unique<AndroidVulkanRenderableResource>(*this)),
      window(window_) {
    init();
}

AndroidVulkanRendererBackend::~AndroidVulkanRendererBackend() = default;

bool AndroidVulkanRendererBackend::createSurface(ANativeWindow* window_) {
    window = window_;

    auto& resource = getResource<AndroidVulkanRenderableResource>();
    if (resource.getPlatformSurface()) {
        resource.destroyResources();
    }

    initSurface();
    initSwapchain();

    return true;
}

void AndroidVulkanRendererBackend::destroySurface() {
    window = nullptr;
    // The app is leaving the map, and its process may not live long enough to clean up
    savePipelineCache();
    getResource<AndroidVulkanRenderableResource>().destroyResources();
}

std::vector<const char*> AndroidVulkanRendererBackend::getInstanceExtensions() {
    auto extensions = mln::vulkan::RendererBackend::getInstanceExtensions();
    extensions.push_back(VK_KHR_SURFACE_EXTENSION_NAME);
    extensions.push_back(VK_KHR_ANDROID_SURFACE_EXTENSION_NAME);
    return extensions;
}

void AndroidVulkanRendererBackend::resizeFramebuffer(int, int) {
    if (context) {
        static_cast<vulkan::Context&>(*context).requestSurfaceUpdate();
    }
}

void AndroidVulkanRendererBackend::enableFramebufferRead(bool) {
    MBGL_VERIFY_THREAD(tid);

    if (!hasResource()) {
        return;
    }

    getResource<AndroidVulkanRenderableResource>().queueSurfaceRead();
}

PremultipliedImage AndroidVulkanRendererBackend::readFramebuffer() {
    MBGL_VERIFY_THREAD(tid);

    if (!hasResource() || !getResource<AndroidVulkanRenderableResource>().getPlatformSurface()) {
        return PremultipliedImage();
    }

    return std::move(*getResource<AndroidVulkanRenderableResource>().readImage());
}

} // namespace android
} // namespace mln

namespace mln {
namespace gfx {

template <>
std::unique_ptr<android::AndroidRendererBackend> Backend::Create<mln::gfx::Backend::Type::Vulkan>(
    ANativeWindow* window) {
    return std::make_unique<android::AndroidVulkanRendererBackend>(window);
}

} // namespace gfx
} // namespace mln
