#include <mln/vulkan/offscreen_texture.hpp>
#include <mln/vulkan/context.hpp>
#include <mln/vulkan/renderable_resource.hpp>
#include <mln/vulkan/renderer_backend.hpp>
#include <mln/vulkan/texture2d.hpp>

namespace mln {
namespace vulkan {

class OffscreenTextureResource final : public RenderableResource {
public:
    OffscreenTextureResource(RendererBackend& backend_,
                             const Size size,
                             const gfx::TextureChannelDataType type_,
                             const bool depthStencil_)
        : RenderableResource(backend_),
          type(type_),
          depthStencil(depthStencil_) {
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
        colorTexture.reset();
        depthAllocation.reset();

        backend.getContext().renderingStats().numFrameBuffers--;
    }

    void bind() override {
        auto& texture = static_cast<Texture2D&>(*colorTexture);
        const bool dirty = texture.isDirty();

        colorTexture->create();
        if (depthStencil && !depthAllocation) {
            depthAllocation = createDepthStencilImage(extent, depthFormat, "OffscreenDepth");
        }
        createRenderPass();

        if (dirty) {
            createFramebuffer();
        }
    }

    const vk::UniqueFramebuffer& getFramebuffer() const override { return framebuffer; };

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

    void createRenderPass() {
        if (renderPass) return;

        assert(colorTexture);
        auto& texture = static_cast<Texture2D&>(*colorTexture);

        const auto colorAttachment = vk::AttachmentDescription(vk::AttachmentDescriptionFlags())
                                         .setFormat(texture.getVulkanFormat())
                                         .setSamples(vk::SampleCountFlagBits::e1)
                                         .setLoadOp(vk::AttachmentLoadOp::eClear)
                                         .setStoreOp(vk::AttachmentStoreOp::eStore)
                                         .setStencilLoadOp(vk::AttachmentLoadOp::eDontCare)
                                         .setStencilStoreOp(vk::AttachmentStoreOp::eDontCare)
                                         .setInitialLayout(vk::ImageLayout::eUndefined)
                                         .setFinalLayout(vk::ImageLayout::eShaderReadOnlyOptimal);

        const auto depthAttachment = vk::AttachmentDescription(vk::AttachmentDescriptionFlags())
                                         .setFormat(depthFormat)
                                         .setSamples(vk::SampleCountFlagBits::e1)
                                         .setLoadOp(vk::AttachmentLoadOp::eClear)
                                         .setStoreOp(vk::AttachmentStoreOp::eDontCare)
                                         .setStencilLoadOp(vk::AttachmentLoadOp::eClear)
                                         .setStencilStoreOp(vk::AttachmentStoreOp::eDontCare)
                                         .setInitialLayout(vk::ImageLayout::eUndefined)
                                         .setFinalLayout(vk::ImageLayout::eDepthStencilAttachmentOptimal);

        const vk::AttachmentReference colorAttachmentRef(0, vk::ImageLayout::eColorAttachmentOptimal);
        const vk::AttachmentReference depthAttachmentRef(1, vk::ImageLayout::eDepthStencilAttachmentOptimal);

        auto subpass = vk::SubpassDescription(vk::SubpassDescriptionFlags())
                           .setPipelineBindPoint(vk::PipelineBindPoint::eGraphics)
                           .setColorAttachments(colorAttachmentRef);
        if (depthAllocation) {
            subpass.setPDepthStencilAttachment(&depthAttachmentRef);
        }

        const auto subpassSrcStageMask = vk::PipelineStageFlags() | vk::PipelineStageFlagBits::eColorAttachmentOutput |
                                         vk::PipelineStageFlagBits::eLateFragmentTests;

        const auto subpassDstStageMask = vk::PipelineStageFlags() | vk::PipelineStageFlagBits::eColorAttachmentOutput |
                                         vk::PipelineStageFlagBits::eEarlyFragmentTests;

        const auto subpassSrcAccessMask = vk::AccessFlags() | vk::AccessFlagBits::eDepthStencilAttachmentWrite;

        const auto subpassDstAccessMask = vk::AccessFlags() | vk::AccessFlagBits::eColorAttachmentWrite |
                                          vk::AccessFlagBits::eDepthStencilAttachmentWrite;

        const auto subpassDependency = vk::SubpassDependency()
                                           .setSrcSubpass(VK_SUBPASS_EXTERNAL)
                                           .setDstSubpass(0)
                                           .setSrcStageMask(subpassSrcStageMask)
                                           .setDstStageMask(subpassDstStageMask)
                                           .setSrcAccessMask(subpassSrcAccessMask)
                                           .setDstAccessMask(subpassDstAccessMask);

        const std::array<vk::AttachmentDescription, 2> attachments = {colorAttachment, depthAttachment};

        const auto renderPassCreateInfo = vk::RenderPassCreateInfo()
                                              .setAttachmentCount(depthAllocation ? 2 : 1)
                                              .setPAttachments(attachments.data())
                                              .setSubpasses(subpass)
                                              .setDependencies(subpassDependency);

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

        const std::array<vk::ImageView, 2> attachments = {
            texture.getVulkanImageView().get(), depthAllocation ? depthAllocation->imageView.get() : vk::ImageView{}};

        const auto framebufferCreateInfo = vk::FramebufferCreateInfo()
                                               .setRenderPass(renderPass.get())
                                               .setAttachmentCount(depthAllocation ? 2 : 1)
                                               .setPAttachments(attachments.data())
                                               .setWidth(extent.width)
                                               .setHeight(extent.height)
                                               .setLayers(1);

        framebuffer = backend.getDevice()->createFramebufferUnique(
            framebufferCreateInfo, nullptr, backend.getDispatcher());
    }

private:
    const gfx::TextureChannelDataType type;
    const bool depthStencil;

    gfx::Texture2DPtr colorTexture;
    UniqueImageAllocation depthAllocation;
    vk::Format depthFormat{vk::Format::eUndefined};
    vk::UniqueFramebuffer framebuffer;
};

OffscreenTexture::OffscreenTexture(
    Context& context, const Size size_, const gfx::TextureChannelDataType type, const bool depth, const bool stencil)
    : gfx::OffscreenTexture(
          size_, std::make_unique<OffscreenTextureResource>(context.getBackend(), size_, type, depth || stencil)) {}

bool OffscreenTexture::isRenderable() {
    return true;
}

PremultipliedImage OffscreenTexture::readStillImage() {
    return getResource<OffscreenTextureResource>().readStillImage(); // NOLINT(clang-analyzer-cplusplus.NewDeleteLeaks)
}

const gfx::Texture2DPtr& OffscreenTexture::getTexture() {
    return getResource<OffscreenTextureResource>().getTexture();
}

} // namespace vulkan
} // namespace mln
