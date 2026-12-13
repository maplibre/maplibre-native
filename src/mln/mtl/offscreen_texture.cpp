#include <mln/mtl/offscreen_texture.hpp>
#include <mln/mtl/context.hpp>
#include <mln/mtl/renderable_resource.hpp>
#include <mln/mtl/renderer_backend.hpp>
#include <mln/mtl/texture2d.hpp>

#include <Metal/Metal.hpp>

#include <TargetConditionals.h>

namespace mln {
namespace mtl {

class OffscreenTextureResource final : public RenderableResource {
public:
    OffscreenTextureResource(
        Context& context_, const Size size_, const gfx::TextureChannelDataType type_, bool depth, bool stencil)
        : context(context_),
          size(size_),
          type(type_),
          stencilInDepthTexture(stencil && TARGET_OS_SIMULATOR) {
        assert(!size.isEmpty());
        colorTexture = context.createTexture2D();
        colorTexture->setSize(size);
        colorTexture->setFormat(gfx::TexturePixelType::RGBA, type);
        colorTexture->setSamplerConfiguration({.filter = gfx::TextureFilterType::Linear,
                                               .wrapU = gfx::TextureWrapType::Clamp,
                                               .wrapV = gfx::TextureWrapType::Clamp});
        static_cast<Texture2D*>(colorTexture.get())
            ->setUsage(MTL::TextureUsageShaderRead | MTL::TextureUsageShaderWrite | MTL::TextureUsageRenderTarget);

        // On iOS simulator the stencil is in the depth texture, so a stencil-only request needs it too.
        if (depth || stencilInDepthTexture) {
            depthTexture = context.createTexture2D();
            depthTexture->setSize(size);
            depthTexture->setFormat(gfx::TexturePixelType::Depth, gfx::TextureChannelDataType::Float);
            depthTexture->setSamplerConfiguration({.filter = gfx::TextureFilterType::Linear,
                                                   .wrapU = gfx::TextureWrapType::Clamp,
                                                   .wrapV = gfx::TextureWrapType::Clamp});
            static_cast<Texture2D*>(depthTexture.get())
                ->setUsage(MTL::TextureUsageShaderRead | MTL::TextureUsageShaderWrite | MTL::TextureUsageRenderTarget);
        }

        // On iOS simulator, the depth target is PixelFormatDepth32Float_Stencil8 and also serves as the stencil
        // target (see bind()), so there is no separate stencil texture.
#if !TARGET_OS_SIMULATOR
        if (stencil) {
            stencilTexture = context.createTexture2D();
            stencilTexture->setSize(size);
            stencilTexture->setFormat(gfx::TexturePixelType::Stencil, gfx::TextureChannelDataType::UnsignedByte);
            stencilTexture->setSamplerConfiguration({.filter = gfx::TextureFilterType::Linear,
                                                     .wrapU = gfx::TextureWrapType::Clamp,
                                                     .wrapV = gfx::TextureWrapType::Clamp});
            static_cast<Texture2D*>(stencilTexture.get())
                ->setUsage(MTL::TextureUsageShaderRead | MTL::TextureUsageShaderWrite | MTL::TextureUsageRenderTarget);
        }
#endif

        // Neither depth nor stencil is loaded from or stored to memory: depth is cleared when a pass begins and
        // the stencil starts undefined until the clip masks write it. A tile-based GPU needs no memory behind them.
        if (context.getBackend().isMemorylessTextureSupported()) {
            for (const auto& texture : {depthTexture, stencilTexture}) {
                if (texture) {
                    auto& attachment = static_cast<Texture2D&>(*texture);
                    attachment.setUsage(MTL::TextureUsageRenderTarget);
                    attachment.setStorageMode(MTL::StorageModeMemoryless);
                }
            }
        }

        context.renderingStats().numFrameBuffers++;
    }

    ~OffscreenTextureResource() noexcept override { context.renderingStats().numFrameBuffers--; }

    void bind() override {
        assert(context.getBackend().getCommandQueue());
        // An upload pass and a render pass both bind this resource in one frame, and only the swap
        // after the render pass commits. Keep the pending command buffer: a new one per bind leaves
        // the previous one uncommitted, one per frame, until the queue has none left to hand out.
        if (!commandBuffer) {
            commandBuffer = NS::RetainPtr(context.getBackend().getCommandQueue()->commandBuffer());
        }
        colorTexture->create();

        renderPassDescriptor = NS::TransferPtr(MTL::RenderPassDescriptor::alloc()->init());
        if (auto* colorTarget = renderPassDescriptor->colorAttachments()->object(0)) {
            colorTarget->setTexture(static_cast<Texture2D*>(colorTexture.get())->getMetalTexture());
            // An offscreen texture exists to be sampled afterwards, so its colour
            // MUST be written back to the texture. Metal defaults a colour
            // attachment to MTL::StoreActionDontCare, which on a tile-based GPU
            // leaves the resolved texture undefined once the pass ends. Depth
            // below is deliberately DontCare - it is not read back.
            // (Committed while chasing the black terrain bands, which turned out
            // to be the missing 3D depth state in mtl::LayerGroup; this changed
            // nothing there, but relying on the default is undefined behaviour
            // regardless, so it stays.)
            colorTarget->setStoreAction(MTL::StoreActionStore);
        }

        if (depthTexture) {
            depthTexture->create();
            auto* metalDepthTexture = static_cast<Texture2D*>(depthTexture.get())->getMetalTexture();
            if (auto* depthTarget = renderPassDescriptor->depthAttachment()) {
                depthTarget->setTexture(metalDepthTexture);
                // Clear depth each frame; the drape's depth buffer is not read back.
                depthTarget->setLoadAction(MTL::LoadActionClear);
                depthTarget->setClearDepth(1.0);
                depthTarget->setStoreAction(MTL::StoreActionDontCare);
            }
            // A combined depth/stencil texture has to be attached as the stencil target as well, or the render
            // pass has no stencil and tile clip masks are not applied.
            if (stencilInDepthTexture) {
                if (auto* stencilTarget = renderPassDescriptor->stencilAttachment()) {
                    stencilTarget->setTexture(metalDepthTexture);
                }
            }
        }
        if (stencilTexture) {
            stencilTexture->create();
            if (auto* stencilTarget = renderPassDescriptor->stencilAttachment()) {
                stencilTarget->setTexture(static_cast<Texture2D*>(stencilTexture.get())->getMetalTexture());
            }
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
        assert(commandBuffer);
        if (mipmapped) {
            // The render pass that drew into the texture has ended; rebuild the chain from it before the
            // buffer is committed. swap() runs once per render of the texture, not once per frame.
            if (auto* blit = commandBuffer->blitCommandEncoder()) {
                blit->generateMipmaps(static_cast<Texture2D*>(colorTexture.get())->getMetalTexture());
                blit->endEncoding();
                context.renderingStats().numMipmapChainsBuilt++;
            }
        }
        commandBuffer->commit();
        lastCommitted = commandBuffer;
        commandBuffer.reset();
        renderPassDescriptor.reset();
    }

    PremultipliedImage readStillImage() {
        assert(static_cast<Texture2D*>(colorTexture.get())->getMetalTexture());

        // Wait for the last pass committed on this texture. Metal tracks the texture, so the passes that
        // wrote it before that one have finished too.
        if (lastCommitted) {
            lastCommitted->waitUntilCompleted();
            lastCommitted.reset();
        }

        auto data = std::make_unique<uint8_t[]>(colorTexture->getDataSize());
        MTL::Region region = MTL::Region::Make2D(0, 0, size.width, size.height);
        NS::UInteger bytesPerRow = size.width * colorTexture->getPixelStride();

        static_cast<Texture2D*>(colorTexture.get())->getMetalTexture()->getBytes(data.get(), bytesPerRow, region, 0);

        return {size, std::move(data)};
    }

    gfx::Texture2DPtr& getTexture() {
        assert(colorTexture);
        return colorTexture;
    }

    const RendererBackend& getBackend() const override { return context.getBackend(); }

    const MTLCommandBufferPtr& getCommandBuffer() const override { return commandBuffer; }

    MTLBlitPassDescriptorPtr getUploadPassDescriptor() const override {
        return NS::TransferPtr(MTL::BlitPassDescriptor::alloc()->init());
    }

    const MTLRenderPassDescriptorPtr& getRenderPassDescriptor() const override {
        assert(renderPassDescriptor);
        return renderPassDescriptor;
    }

private:
    Context& context;
    const Size size;
    const gfx::TextureChannelDataType type;
    const bool stencilInDepthTexture;
    bool mipmapped = false;
    gfx::Texture2DPtr colorTexture;
    gfx::Texture2DPtr depthTexture;
    gfx::Texture2DPtr stencilTexture;
    MTLCommandBufferPtr commandBuffer;
    MTLCommandBufferPtr lastCommitted;
    MTLRenderPassDescriptorPtr renderPassDescriptor;
};

OffscreenTexture::OffscreenTexture(
    Context& context, const Size size_, const gfx::TextureChannelDataType type, bool depth, bool stencil)
    : gfx::OffscreenTexture(size_, std::make_unique<OffscreenTextureResource>(context, size_, type, depth, stencil)) {}

bool OffscreenTexture::isRenderable() {
    assert(false);
    return true;
}

PremultipliedImage OffscreenTexture::readStillImage() {
    return getResource<OffscreenTextureResource>().readStillImage();
}

void OffscreenTexture::setMipmapped(bool mipmapped, uint8_t maxAnisotropy) {
    getResource<OffscreenTextureResource>().setMipmapped(mipmapped, maxAnisotropy);
}

const gfx::Texture2DPtr& OffscreenTexture::getTexture() {
    return getResource<OffscreenTextureResource>().getTexture();
}

} // namespace mtl
} // namespace mln
