#include <mln/vulkan/offscreen_texture.hpp>
#include <mln/vulkan/context.hpp>
#include <mln/vulkan/renderable_resource.hpp>
#include <mln/vulkan/renderer_backend.hpp>
#include <mln/vulkan/texture2d.hpp>

namespace mln {
namespace vulkan {

class OffscreenTextureResource final : public RenderableResource {
public:
    OffscreenTextureResource(RendererBackend& backend_, const Size size, const gfx::TextureChannelDataType type_)
        : RenderableResource(backend_),
          type(type_) {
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
        destroyFramebuffer();
        colorTexture.reset();

        backend.getContext().renderingStats().numFrameBuffers--;
    }

    void bind() override {
        auto& texture = static_cast<Texture2D&>(*colorTexture);
        const bool dirty = texture.isDirty();

        colorTexture->create();

        if (dirty) {
            createFramebuffer();
        }
    }

    const vk::UniqueRenderPass& getRenderPass() const override {
        const auto& texture = static_cast<const Texture2D&>(*colorTexture);
        return backend.getContext<Context>().getOffscreenRenderPass({.colorFormat = texture.getVulkanFormat()});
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

    void createFramebuffer() {
        destroyFramebuffer();

        auto& texture = static_cast<Texture2D&>(*colorTexture);
        const auto& textureSize = texture.getSize();
        extent.width = textureSize.width;
        extent.height = textureSize.height;

        const auto framebufferCreateInfo = vk::FramebufferCreateInfo()
                                               .setRenderPass(getRenderPass().get())
                                               .setAttachments(texture.getVulkanImageView().get())
                                               .setAttachmentCount(1)
                                               .setWidth(extent.width)
                                               .setHeight(extent.height)
                                               .setLayers(1);

        framebuffer = backend.getDevice()->createFramebufferUnique(
            framebufferCreateInfo, nullptr, backend.getDispatcher());
    }

    void destroyFramebuffer() {
        if (!framebuffer) {
            return;
        }

        backend.getContext<Context>().enqueueDeletion([oldFramebuffer = framebuffer.release()](auto& context_) {
            context_.getBackend().getDevice()->destroyFramebuffer(
                oldFramebuffer, nullptr, context_.getBackend().getDispatcher());
        });
    }

private:
    const gfx::TextureChannelDataType type;

    gfx::Texture2DPtr colorTexture;
    vk::UniqueFramebuffer framebuffer;
};

OffscreenTexture::OffscreenTexture(Context& context,
                                   const Size size_,
                                   const gfx::TextureChannelDataType type,
                                   [[maybe_unused]] bool depth,
                                   [[maybe_unused]] bool stencil)
    : gfx::OffscreenTexture(size_, std::make_unique<OffscreenTextureResource>(context.getBackend(), size_, type)) {
    assert(!depth);
    assert(!stencil);
}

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
