#include <mln/vulkan/offscreen_texture.hpp>
#include <mln/vulkan/context.hpp>
#include <mln/vulkan/renderable_resource.hpp>
#include <mln/vulkan/renderer_backend.hpp>
#include <mln/vulkan/texture2d.hpp>
#include <mln/util/logging.hpp>

#include <algorithm>
#include <array>
#include <vector>

namespace mln {
namespace vulkan {

class OffscreenTextureResource final : public RenderableResource {
public:
    OffscreenTextureResource(RendererBackend& backend_,
                             const Size size,
                             const gfx::TextureChannelDataType type_,
                             bool stencil_)
        : RenderableResource(backend_),
          type(type_),
          wantsStencil(stencil_) {
        assert(!size.isEmpty());

        extent.width = size.width;
        extent.height = size.height;

        colorTexture = backend.getContext().createTexture2D();
        auto& texture = static_cast<Texture2D&>(*colorTexture);

        texture.setSize(size);
        texture.setFormat(gfx::TexturePixelType::RGBA, type);
        texture.setSamplerConfiguration({.filter = gfx::TextureFilterType::Linear,
                                         .wrapU = gfx::TextureWrapType::Clamp,
                                         .wrapV = gfx::TextureWrapType::Clamp});
        texture.setUsage(Texture2DUsage::Attachment);

        backend.getContext().renderingStats().numFrameBuffers++;
    }

    ~OffscreenTextureResource() noexcept override {
        framebuffer.reset();
        renderPass.reset();
        depthAllocation.reset();
        colorTexture.reset();

        backend.getContext().renderingStats().numFrameBuffers--;
    }

    void bind() override {
        auto& texture = static_cast<Texture2D&>(*colorTexture);
        const bool dirty = texture.isDirty();

        colorTexture->create();

        if (dirty) {
            // The texture may have a new size; the depth attachment must match it.
            const auto& textureSize = texture.getSize();
            extent.width = textureSize.width;
            extent.height = textureSize.height;
            releaseDepthImage();
        }

        createDepthImage();
        createRenderPass();

        if (dirty) {
            createFramebuffer();
        }
    }

    void setMipmapped(bool mipmapped_, uint8_t maxAnisotropy) {
        mipmapped = mipmapped_;
        colorTexture->setSamplerConfiguration({.filter = gfx::TextureFilterType::Linear,
                                               .wrapU = gfx::TextureWrapType::Clamp,
                                               .wrapV = gfx::TextureWrapType::Clamp,
                                               .maxAnisotropy = mipmapped ? maxAnisotropy : uint8_t{1},
                                               .mipmapped = mipmapped});
    }

    void swap() override {
        // Presented once the render pass that drew into the texture is over, so once per render
        if (mipmapped && framebuffer) {
            auto& context = backend.getContext<Context>();
            static_cast<Texture2D&>(*colorTexture).generateMips(context.getCommandBuffer());
            context.renderingStats().numMipmapChainsBuilt++;
        }
    }

    const vk::UniqueFramebuffer& getFramebuffer() const override { return framebuffer; };

    // True once createDepthImage() has picked a combined depth/stencil format; false for a
    // depth-only target or if stencil support was requested but no supported format was found
    // (createDepthImage() logs an error and hasStencilAttachment() falls back to depth-only so
    // the target still renders, just without tile-clipping).
    bool hasStencilAttachment() const override { return stencilSupported; }

    PremultipliedImage readStillImage() {
        if (!colorTexture) {
            return {};
        }

        const auto& image = static_cast<Texture2D&>(*colorTexture).readImage();
        return image ? image->clone() : PremultipliedImage();
    }

    gfx::Texture2DPtr& getTexture() {
        assert(colorTexture);
        return colorTexture;
    }

    // Create the depth (and, for drape render targets, stencil) attachment for the offscreen
    // target. Terrain drape targets need a stencil to clip overlapping draped tiles against
    // each other (TexturePool::createRenderTargets), matching gl-js's render-to-texture
    // framebuffer; other offscreen textures (e.g. the depth-occlusion pass) stay depth-only.
    // eD32Sfloat is a Vulkan-mandated depth-only format; a combined depth/stencil format is
    // not universally guaranteed, so it is queried the same way
    // SurfaceRenderableResource::initDepthStencil() does for the main framebuffer.
    void createDepthImage() {
        if (depthAllocation) return;

        if (wantsStencil) {
            const auto& physicalDevice = backend.getPhysicalDevice();
            const auto& dispatcher = backend.getDispatcher();
            const std::vector<vk::Format> formats = {
                vk::Format::eD24UnormS8Uint,
                vk::Format::eD32SfloatS8Uint,
                vk::Format::eD16UnormS8Uint,
            };
            const auto& formatIt = std::find_if(formats.begin(), formats.end(), [&](const auto& format) {
                const auto& formatProps = physicalDevice.getFormatProperties(format, dispatcher);
                return formatProps.optimalTilingFeatures & vk::FormatFeatureFlagBits::eDepthStencilAttachment;
            });
            if (formatIt != formats.end()) {
                depthFormat = *formatIt;
                stencilSupported = true;
            } else {
                mln::Log::Error(mln::Event::Render, "Depth/Stencil format not available for offscreen texture");
            }
        }

        const auto imageCreateInfo = vk::ImageCreateInfo()
                                         .setImageType(vk::ImageType::e2D)
                                         .setFormat(depthFormat)
                                         .setExtent({extent.width, extent.height, 1})
                                         .setMipLevels(1)
                                         .setArrayLayers(1)
                                         .setSamples(vk::SampleCountFlagBits::e1)
                                         .setTiling(vk::ImageTiling::eOptimal)
                                         .setUsage(vk::ImageUsageFlagBits::eDepthStencilAttachment)
                                         .setSharingMode(vk::SharingMode::eExclusive)
                                         .setInitialLayout(vk::ImageLayout::eUndefined);

        VmaAllocationCreateInfo allocCreateInfo = {};
        allocCreateInfo.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
        allocCreateInfo.flags = VMA_ALLOCATION_CREATE_DEDICATED_MEMORY_BIT;

        depthAllocation = std::make_unique<ImageAllocation>(backend.getAllocator());
        if (!depthAllocation->create(allocCreateInfo, imageCreateInfo)) {
            mln::Log::Error(mln::Event::Render, "Vulkan offscreen depth allocation failed");
            depthAllocation.reset();
            return;
        }

        const auto depthAspect = stencilSupported
                                     ? (vk::ImageAspectFlagBits::eDepth | vk::ImageAspectFlagBits::eStencil)
                                     : vk::ImageAspectFlags(vk::ImageAspectFlagBits::eDepth);
        const auto imageViewCreateInfo = vk::ImageViewCreateInfo()
                                             .setImage(depthAllocation->image)
                                             .setViewType(vk::ImageViewType::e2D)
                                             .setFormat(depthFormat)
                                             .setSubresourceRange(vk::ImageSubresourceRange(depthAspect, 0, 1, 0, 1));

        depthAllocation->imageView = backend.getDevice()->createImageViewUnique(
            imageViewCreateInfo, nullptr, backend.getDispatcher());
    }

    void releaseDepthImage() {
        if (!depthAllocation) return;
        std::shared_ptr<ImageAllocation> oldDepth = std::move(depthAllocation);
        backend.getContext<Context>().enqueueDeletion([oldDepth](auto&) mutable { oldDepth.reset(); });
    }

    void createRenderPass() {
        if (renderPass) return;

        assert(colorTexture);
        auto& texture = static_cast<Texture2D&>(*colorTexture);

        const std::array<vk::AttachmentDescription, 2> attachments = {
            vk::AttachmentDescription(vk::AttachmentDescriptionFlags())
                .setFormat(texture.getVulkanFormat())
                .setSamples(vk::SampleCountFlagBits::e1)
                .setLoadOp(vk::AttachmentLoadOp::eClear)
                .setStoreOp(vk::AttachmentStoreOp::eStore)
                .setStencilLoadOp(vk::AttachmentLoadOp::eDontCare)
                .setStencilStoreOp(vk::AttachmentStoreOp::eDontCare)
                .setInitialLayout(vk::ImageLayout::eUndefined)
                .setFinalLayout(vk::ImageLayout::eShaderReadOnlyOptimal),

            vk::AttachmentDescription(vk::AttachmentDescriptionFlags())
                .setFormat(depthFormat)
                .setSamples(vk::SampleCountFlagBits::e1)
                .setLoadOp(vk::AttachmentLoadOp::eClear)
                .setStoreOp(vk::AttachmentStoreOp::eDontCare)
                .setStencilLoadOp(stencilSupported ? vk::AttachmentLoadOp::eClear : vk::AttachmentLoadOp::eDontCare)
                .setStencilStoreOp(vk::AttachmentStoreOp::eDontCare)
                .setInitialLayout(vk::ImageLayout::eUndefined)
                .setFinalLayout(vk::ImageLayout::eDepthStencilAttachmentOptimal)};

        const vk::AttachmentReference colorAttachmentRef(0, vk::ImageLayout::eColorAttachmentOptimal);
        const vk::AttachmentReference depthAttachmentRef(1, vk::ImageLayout::eDepthStencilAttachmentOptimal);

        const auto subpass = vk::SubpassDescription(vk::SubpassDescriptionFlags())
                                 .setPipelineBindPoint(vk::PipelineBindPoint::eGraphics)
                                 .setColorAttachments(colorAttachmentRef)
                                 .setPDepthStencilAttachment(&depthAttachmentRef);

        const std::array<vk::SubpassDependency, 3> dependencies = {
            vk::SubpassDependency()
                .setSrcSubpass(VK_SUBPASS_EXTERNAL)
                .setDstSubpass(0)
                .setSrcStageMask(vk::PipelineStageFlagBits::eColorAttachmentOutput)
                .setDstStageMask(vk::PipelineStageFlagBits::eColorAttachmentOutput)
                .setSrcAccessMask(vk::AccessFlagBits::eColorAttachmentWrite)
                .setDstAccessMask(vk::AccessFlagBits::eColorAttachmentWrite)
                .setDependencyFlags(vk::DependencyFlagBits::eByRegion),

            vk::SubpassDependency()
                .setSrcSubpass(VK_SUBPASS_EXTERNAL)
                .setDstSubpass(0)
                .setSrcStageMask(vk::PipelineStageFlagBits::eEarlyFragmentTests |
                                 vk::PipelineStageFlagBits::eLateFragmentTests)
                .setDstStageMask(vk::PipelineStageFlagBits::eEarlyFragmentTests |
                                 vk::PipelineStageFlagBits::eLateFragmentTests)
                .setSrcAccessMask(vk::AccessFlagBits::eDepthStencilAttachmentWrite)
                .setDstAccessMask(vk::AccessFlagBits::eDepthStencilAttachmentWrite)
                .setDependencyFlags(vk::DependencyFlagBits::eByRegion),

            // A later pass samples the color attachment, and the terrain depth target is read in vertex
            // shaders. A tiler runs those vertices alongside this pass's fragments unless told to wait.
            vk::SubpassDependency()
                .setSrcSubpass(0)
                .setDstSubpass(VK_SUBPASS_EXTERNAL)
                .setSrcStageMask(vk::PipelineStageFlagBits::eColorAttachmentOutput)
                .setDstStageMask(vk::PipelineStageFlagBits::eVertexShader | vk::PipelineStageFlagBits::eFragmentShader)
                .setSrcAccessMask(vk::AccessFlagBits::eColorAttachmentWrite)
                .setDstAccessMask(vk::AccessFlagBits::eShaderRead)};

        const auto renderPassCreateInfo =
            vk::RenderPassCreateInfo().setAttachments(attachments).setSubpasses(subpass).setDependencies(dependencies);

        renderPass = backend.getDevice()->createRenderPassUnique(
            renderPassCreateInfo, nullptr, backend.getDispatcher());
    }

    void createFramebuffer() {
        if (framebuffer) {
            backend.getContext<Context>().enqueueDeletion([oldFramebuffer = framebuffer.release()](auto& context_) {
                context_.getBackend().getDevice()->destroyFramebuffer(
                    oldFramebuffer, nullptr, context_.getBackend().getDispatcher());
            });
        }

        auto& texture = static_cast<Texture2D&>(*colorTexture);
        const auto& textureSize = texture.getSize();
        extent.width = textureSize.width;
        extent.height = textureSize.height;

        const std::array<vk::ImageView, 2> framebufferAttachments = {texture.getVulkanAttachmentView().get(),
                                                                     depthAllocation->imageView.get()};

        const auto framebufferCreateInfo = vk::FramebufferCreateInfo()
                                               .setRenderPass(renderPass.get())
                                               .setAttachments(framebufferAttachments)
                                               .setWidth(extent.width)
                                               .setHeight(extent.height)
                                               .setLayers(1);

        framebuffer = backend.getDevice()->createFramebufferUnique(
            framebufferCreateInfo, nullptr, backend.getDispatcher());
    }

private:
    const gfx::TextureChannelDataType type;
    const bool wantsStencil;
    bool stencilSupported = false;
    bool mipmapped = false;

    gfx::Texture2DPtr colorTexture;
    UniqueImageAllocation depthAllocation;
    vk::Format depthFormat{vk::Format::eD32Sfloat};
    vk::UniqueFramebuffer framebuffer;
};

OffscreenTexture::OffscreenTexture(Context& context,
                                   const Size size_,
                                   const gfx::TextureChannelDataType type,
                                   [[maybe_unused]] bool depth,
                                   bool stencil)
    : gfx::OffscreenTexture(size_,
                            std::make_unique<OffscreenTextureResource>(context.getBackend(), size_, type, stencil)) {}

bool OffscreenTexture::isRenderable() {
    return true;
}

PremultipliedImage OffscreenTexture::readStillImage() {
    return getResource<OffscreenTextureResource>().readStillImage(); // NOLINT(clang-analyzer-cplusplus.NewDeleteLeaks)
}

void OffscreenTexture::setMipmapped(bool mipmapped, uint8_t maxAnisotropy) {
    getResource<OffscreenTextureResource>().setMipmapped(mipmapped, maxAnisotropy);
}

const gfx::Texture2DPtr& OffscreenTexture::getTexture() {
    return getResource<OffscreenTextureResource>().getTexture();
}

} // namespace vulkan
} // namespace mln
