#pragma once

#include <mln/gfx/context.hpp>
#include <mln/gfx/vertex_buffer.hpp>
#include <mln/webgpu/renderer_backend.hpp>
#include <mln/webgpu/buffer_resource.hpp>
#include <mln/webgpu/buffer_uploader.hpp>
#include <map>
#include <memory>
#include <optional>
#include <vector>

namespace mln {
class RenderStaticData;
namespace gfx {
// Forward declaration
class AttributeBinding;
using AttributeBindingArray = std::vector<std::optional<AttributeBinding>>;
class RenderPass;
class Renderable;
class ShaderProgramBase;
} // namespace gfx

namespace shaders {
struct ClipUBO;
} // namespace shaders

namespace webgpu {

// Forward declaration
class VertexBufferResource;
class Texture2D;

class Context : public gfx::Context {
public:
    explicit Context(RendererBackend& backend);
    ~Context() override;

    RendererBackend& getBackend() { return backend; }
    const RendererBackend& getBackend() const { return backend; }

    // Frame management
    void beginFrame() override;
    void endFrame() override;
    void performCleanup() override;
    void reduceMemoryUsage() override;

    // Resource creation
    std::unique_ptr<gfx::OffscreenTexture> createOffscreenTexture(Size,
                                                                  gfx::TextureChannelDataType,
                                                                  bool,
                                                                  bool) override;
    std::unique_ptr<gfx::OffscreenTexture> createOffscreenTexture(Size, gfx::TextureChannelDataType) override;
    std::unique_ptr<gfx::CommandEncoder> createCommandEncoder() override;
    gfx::VertexAttributeArrayPtr createVertexAttributeArray() const override;
    gfx::UniqueDrawableBuilder createDrawableBuilder(std::string name) override;
    gfx::UniformBufferPtr createUniformBuffer(const void* data,
                                              std::size_t size,
                                              bool persistent = false,
                                              bool ssbo = false) override;
    gfx::UniqueUniformBufferArray createLayerUniformBufferArray() override;
    gfx::ShaderProgramBasePtr getGenericShader(gfx::ShaderRegistry&, const std::string& name) override;
    TileLayerGroupPtr createTileLayerGroup(int32_t layerIndex,
                                           std::size_t initialCapacity,
                                           std::string name,
                                           bool renderToTerrain) override;
    LayerGroupPtr createLayerGroup(int32_t layerIndex,
                                   std::size_t initialCapacity,
                                   std::string name,
                                   bool renderToTerrain) override;
    gfx::Texture2DPtr createTexture2D() override;
    gfx::DynamicTexturePtr createDynamicTexture(Size size, gfx::TexturePixelType pixelType) override;
    RenderTargetPtr createRenderTarget(const Size size, const gfx::TextureChannelDataType type, bool stencil) override;

    // State management
    void resetState(gfx::DepthMode depthMode, gfx::ColorMode colorMode) override;
    void setDirtyState() override;
    void clearStencilBuffer(int32_t) override;

    // Uniform buffer management
    bool emplaceOrUpdateUniformBuffer(gfx::UniformBufferPtr&,
                                      const void* data,
                                      std::size_t size,
                                      bool persistent = false) override;
    const gfx::UniformBufferArray& getGlobalUniformBuffers() const override;
    gfx::UniformBufferArray& mutableGlobalUniformBuffers() override;
    void bindGlobalUniformBuffers(gfx::RenderPass&) const noexcept override;
    void unbindGlobalUniformBuffers(gfx::RenderPass&) const noexcept override;

#if !defined(NDEBUG)
    void visualizeStencilBuffer() override;
    void visualizeDepthBuffer(float depthRangeSize) override;
#endif

    // Buffer creation (aligned with Metal)
    BufferResource createBuffer(
        const void* data, std::size_t size, uint32_t usage, bool isIndexBuffer, bool persistent) const;

    // Get reusable buffers (aligned with Metal)
    const BufferResource& getTileVertexBuffer();
    const BufferResource& getTileIndexBuffer();

    /// A shared 1x1 fallback texture, bound whenever a shader declares a
    /// texture binding but the drawable has no texture set for it. WebGPU
    /// requires every bind group declared by a pipeline to be set on each draw,
    /// so an unbound (optional) texture slot must still receive a valid texture
    /// and sampler. Mirrors the Vulkan backend's getDummyTexture().
    const std::shared_ptr<Texture2D>& getDummyTexture();
    /// A shared vertex buffer of at least `size` bytes holding the default value of `type`,
    /// for attributes a drawable doesn't provide
    const VertexBufferResource& getDefaultVertexBuffer(gfx::AttributeDataType type, std::size_t size);

    // Tile clipping mask rendering
    bool renderTileClippingMasks(gfx::RenderPass& renderPass,
                                 RenderStaticData& staticData,
                                 const std::vector<shaders::ClipUBO>& tileUBOs);

    /// Buffer writes go through here so that a frame's writes are uploaded together
    BufferUploader& getBufferUploader() { return bufferUploader; }

    struct MipChainPipeline {
        WGPURenderPipeline pipeline = nullptr;
        WGPUBindGroupLayout bindGroupLayout = nullptr;
        WGPUSampler sampler = nullptr;
    };
    /// The pipeline that draws a mip level of a texture in `format` by filtering the level above it
    const MipChainPipeline* getMipChainPipeline(WGPUTextureFormat format);

    // Command encoder tracking
    class CommandEncoder* getCurrentCommandEncoder() const { return currentCommandEncoder; }
    void setCurrentCommandEncoder(class CommandEncoder* encoder) { currentCommandEncoder = encoder; }

    // Vertex binding creation - needed for drawable geometry
    gfx::AttributeBindingArray getOrCreateVertexBindings(gfx::Context&,
                                                         const gfx::AttributeDataType vertexType,
                                                         const size_t vertexAttributeIndex,
                                                         const std::vector<uint8_t>& vertexData,
                                                         const gfx::VertexAttributeArray& defaults,
                                                         const gfx::VertexAttributeArray& overrides,
                                                         gfx::BufferUsageType,
                                                         const std::optional<std::chrono::duration<double>>&,
                                                         std::shared_ptr<webgpu::VertexBufferResource>&);

protected:
    std::unique_ptr<gfx::RenderbufferResource> createRenderbufferResource(gfx::RenderbufferPixelType, Size) override;
    std::unique_ptr<gfx::DrawScopeResource> createDrawScopeResource() override;

private:
    RendererBackend& backend;
    std::unique_ptr<gfx::UniformBufferArray> globalUniformBuffers;
    class CommandEncoder* currentCommandEncoder = nullptr;
    BufferUploader bufferUploader;

    // Cached buffers (aligned with Metal)
    std::optional<BufferResource> tileVertexBuffer;
    std::optional<BufferResource> tileIndexBuffer;

    // Fallback texture for shader-declared but unbound texture slots
    std::shared_ptr<Texture2D> dummyTexture;
    // Default attribute buffers by type, largest last. Bindings may still point at the smaller ones.
    std::map<gfx::AttributeDataType, std::vector<std::unique_ptr<VertexBufferResource>>> defaultVertexBuffers;

    // Cached clipping resources
    gfx::ShaderProgramBasePtr clipMaskShader;
    const gfx::Renderable* clipMaskRenderable = nullptr;
    std::optional<std::size_t> clipMaskPipelineHash;
    // One uniform slot and bind group per tile, reused across frames
    std::optional<BufferResource> clipMaskUniformBuffer;
    std::vector<WGPUBindGroup> clipMaskBindGroups;
    WGPUBindGroupLayout clipMaskBindGroupLayout = nullptr;
    std::size_t clipMaskSlotsUsed = 0;

    void releaseClipMaskBindGroups();

    WGPUShaderModule mipChainShader = nullptr;
    WGPUBindGroupLayout mipChainBindGroupLayout = nullptr;
    WGPUPipelineLayout mipChainPipelineLayout = nullptr;
    WGPUSampler mipChainSampler = nullptr;
    std::map<WGPUTextureFormat, MipChainPipeline> mipChainPipelines;
};

} // namespace webgpu
} // namespace mln
