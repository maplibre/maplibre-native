#include <mln/webgpu/context.hpp>

#include <webgpu/webgpu.h>

#include <mln/webgpu/vertex_buffer_resource.hpp>
#include <mln/util/geometry.hpp>
#include <mln/gfx/color_mode.hpp>
#include <algorithm>
#include <array>
#include <cstring>
#include <ranges>
#include <mln/gfx/depth_mode.hpp>
#include <mln/webgpu/command_encoder.hpp>
#include <mln/webgpu/drawable_builder.hpp>
#include <mln/webgpu/draw_scope_resource.hpp>
#include <mln/webgpu/dynamic_texture.hpp>
#include <mln/webgpu/offscreen_texture.hpp>
#include <mln/gfx/upload_pass.hpp>
#include <mln/webgpu/uniform_buffer.hpp>
#include <mln/webgpu/upload_pass.hpp>
#include <mln/webgpu/vertex_attribute.hpp>
#include <mln/webgpu/texture2d.hpp>
#include <mln/renderer/render_static_data.hpp>
#include <mln/renderer/render_target.hpp>
#include <mln/webgpu/tile_layer_group.hpp>
#include <mln/webgpu/layer_group.hpp>
#include <mln/webgpu/render_pass.hpp>
#include <mln/gfx/shader_registry.hpp>
#include <mln/util/hash.hpp>
#include <mln/util/logging.hpp>

#include <mln/shaders/attributes.hpp>
#include <mln/shaders/webgpu/clipping_mask.hpp>
#include <mln/shaders/webgpu/shader_program.hpp>
#include <mln/shaders/program_parameters.hpp>
#include <mln/gfx/gfx_types.hpp>

namespace mln {
namespace webgpu {

namespace {
const auto clipMaskStencilMode = gfx::StencilMode{
    /*.test=*/gfx::StencilMode::Always(),
    /*.ref=*/0,
    /*.mask=*/0xFF,
    /*.fail=*/gfx::StencilOpType::Keep,
    /*.depthFail=*/gfx::StencilOpType::Keep,
    /*.pass=*/gfx::StencilOpType::Replace,
};
const auto clipMaskDepthMode = gfx::DepthMode{
    .func = gfx::DepthFunctionType::Always, .mask = gfx::DepthMaskType::ReadOnly, .range = {0.0f, 1.0f}};

// One tile's clipping mask uniforms, padded to an offset that any bind group can use
struct alignas(256) ClipMaskSlot {
    shaders::ClipUBO ubo;
};
} // namespace

Context::Context(RendererBackend& backend_)
    : gfx::Context(gfx::Context::minimumRequiredVertexBindingCount),
      backend(backend_),
      globalUniformBuffers(std::make_unique<UniformBufferArray>()),
      bufferUploader(backend_) {}

Context::~Context() {
    backend.getThreadPool().runRenderJobs(true /* closeQueue */);
    releaseClipMaskBindGroups();
    for (auto& [format, entry] : mipChainPipelines) {
        if (entry.pipeline) {
            wgpuRenderPipelineRelease(entry.pipeline);
        }
    }
    if (mipChainSampler) {
        wgpuSamplerRelease(mipChainSampler);
    }
    if (mipChainPipelineLayout) {
        wgpuPipelineLayoutRelease(mipChainPipelineLayout);
    }
    if (mipChainBindGroupLayout) {
        wgpuBindGroupLayoutRelease(mipChainBindGroupLayout);
    }
    if (mipChainShader) {
        wgpuShaderModuleRelease(mipChainShader);
    }
}

namespace {
// A triangle that covers the target; each pixel takes the bilinear average of the 2x2 texels above it
constexpr const char* mipChainShaderSource = R"(
struct VertexOutput {
    @builtin(position) position: vec4<f32>,
    @location(0) uv: vec2<f32>,
};

@vertex
fn vertexMain(@builtin(vertex_index) index: u32) -> VertexOutput {
    let uv = vec2<f32>(f32((index << 1u) & 2u), f32(index & 2u));
    var out: VertexOutput;
    out.position = vec4<f32>(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, 0.0, 1.0);
    out.uv = uv;
    return out;
}

@group(0) @binding(0) var source: texture_2d<f32>;
@group(0) @binding(1) var sourceSampler: sampler;

@fragment
fn fragmentMain(in: VertexOutput) -> @location(0) vec4<f32> {
    return textureSampleLevel(source, sourceSampler, in.uv, 0.0);
}
)";
} // namespace

const Context::MipChainPipeline* Context::getMipChainPipeline(WGPUTextureFormat format) {
    if (const auto hit = mipChainPipelines.find(format); hit != mipChainPipelines.end()) {
        return hit->second.pipeline ? &hit->second : nullptr;
    }
    // Remember a failure too, so it is not retried every frame
    auto& entry = mipChainPipelines[format];

    WGPUDevice device = static_cast<WGPUDevice>(backend.getDevice());
    if (!device) {
        return nullptr;
    }

    // Made once; the sampler comes last, so a failed attempt is not repeated
    if (!mipChainSampler) {
        WGPUShaderSourceWGSL wgsl = {};
        wgsl.chain.sType = WGPUSType_ShaderSourceWGSL;
        wgsl.code = {mipChainShaderSource, WGPU_STRLEN};
        WGPUShaderModuleDescriptor shaderDesc = {};
        shaderDesc.label = {"Mip chain shader", WGPU_STRLEN};
        shaderDesc.nextInChain = &wgsl.chain;
        mipChainShader = wgpuDeviceCreateShaderModule(device, &shaderDesc);

        std::array<WGPUBindGroupLayoutEntry, 2> layoutEntries = {};
        layoutEntries[0].binding = 0;
        layoutEntries[0].visibility = WGPUShaderStage_Fragment;
        layoutEntries[0].texture.sampleType = WGPUTextureSampleType_Float;
        layoutEntries[0].texture.viewDimension = WGPUTextureViewDimension_2D;
        layoutEntries[0].texture.multisampled = false;
        layoutEntries[1].binding = 1;
        layoutEntries[1].visibility = WGPUShaderStage_Fragment;
        layoutEntries[1].sampler.type = WGPUSamplerBindingType_Filtering;
        WGPUBindGroupLayoutDescriptor layoutDesc = {};
        layoutDesc.label = {"Mip chain bind group layout", WGPU_STRLEN};
        layoutDesc.entryCount = layoutEntries.size();
        layoutDesc.entries = layoutEntries.data();
        mipChainBindGroupLayout = wgpuDeviceCreateBindGroupLayout(device, &layoutDesc);

        if (mipChainBindGroupLayout) {
            WGPUPipelineLayoutDescriptor pipelineLayoutDesc = {};
            pipelineLayoutDesc.label = {"Mip chain pipeline layout", WGPU_STRLEN};
            pipelineLayoutDesc.bindGroupLayoutCount = 1;
            pipelineLayoutDesc.bindGroupLayouts = &mipChainBindGroupLayout;
            mipChainPipelineLayout = wgpuDeviceCreatePipelineLayout(device, &pipelineLayoutDesc);
        }

        WGPUSamplerDescriptor samplerDesc = {};
        samplerDesc.label = {"Mip chain sampler", WGPU_STRLEN};
        samplerDesc.addressModeU = WGPUAddressMode_ClampToEdge;
        samplerDesc.addressModeV = WGPUAddressMode_ClampToEdge;
        samplerDesc.addressModeW = WGPUAddressMode_ClampToEdge;
        samplerDesc.magFilter = WGPUFilterMode_Linear;
        samplerDesc.minFilter = WGPUFilterMode_Linear;
        samplerDesc.mipmapFilter = WGPUMipmapFilterMode_Nearest;
        samplerDesc.lodMinClamp = 0.0f;
        samplerDesc.lodMaxClamp = 32.0f;
        samplerDesc.maxAnisotropy = 1;
        mipChainSampler = wgpuDeviceCreateSampler(device, &samplerDesc);
    }
    if (!mipChainShader || !mipChainPipelineLayout || !mipChainSampler) {
        Log::Error(Event::Render, "WebGPU: failed to create the mip chain shader");
        return nullptr;
    }

    WGPUColorTargetState colorTarget = {};
    colorTarget.format = format;
    colorTarget.writeMask = WGPUColorWriteMask_All;

    WGPUFragmentState fragmentState = {};
    fragmentState.module = mipChainShader;
    fragmentState.entryPoint = {"fragmentMain", WGPU_STRLEN};
    fragmentState.targetCount = 1;
    fragmentState.targets = &colorTarget;

    WGPURenderPipelineDescriptor pipelineDesc = {};
    pipelineDesc.label = {"Mip chain pipeline", WGPU_STRLEN};
    pipelineDesc.layout = mipChainPipelineLayout;
    pipelineDesc.vertex.module = mipChainShader;
    pipelineDesc.vertex.entryPoint = {"vertexMain", WGPU_STRLEN};
    pipelineDesc.primitive.topology = WGPUPrimitiveTopology_TriangleList;
    pipelineDesc.primitive.frontFace = WGPUFrontFace_CCW;
    pipelineDesc.primitive.cullMode = WGPUCullMode_None;
    pipelineDesc.multisample.count = 1;
    pipelineDesc.multisample.mask = 0xFFFFFFFF;
    pipelineDesc.fragment = &fragmentState;

    entry.pipeline = wgpuDeviceCreateRenderPipeline(device, &pipelineDesc);
    if (!entry.pipeline) {
        Log::Error(Event::Render, "WebGPU: failed to create the mip chain pipeline");
        return nullptr;
    }
    entry.bindGroupLayout = mipChainBindGroupLayout;
    entry.sampler = mipChainSampler;
    return &entry;
}

void Context::releaseClipMaskBindGroups() {
    for (auto bindGroup : clipMaskBindGroups) {
        wgpuBindGroupRelease(bindGroup);
    }
    clipMaskBindGroups.clear();
    clipMaskBindGroupLayout = nullptr;
}

void Context::beginFrame() {
    backend.getThreadPool().runRenderJobs();
    clipMaskSlotsUsed = 0;
}

void Context::endFrame() {
    // End the frame - submit WebGPU commands
}

void Context::performCleanup() {
    backend.getThreadPool().runRenderJobs();
    stats.numDrawCalls = 0;
    stats.numFrames++;
}

void Context::reduceMemoryUsage() {
    backend.getThreadPool().runRenderJobs();
}

std::unique_ptr<gfx::OffscreenTexture> Context::createOffscreenTexture(Size size,
                                                                       gfx::TextureChannelDataType type,
                                                                       bool depth,
                                                                       bool stencil) {
    return std::make_unique<OffscreenTexture>(*this, size, type, depth, stencil);
}

std::unique_ptr<gfx::OffscreenTexture> Context::createOffscreenTexture(Size size, gfx::TextureChannelDataType type) {
    return std::make_unique<OffscreenTexture>(*this, size, type, true, false);
}

std::unique_ptr<gfx::CommandEncoder> Context::createCommandEncoder() {
    auto encoder = std::make_unique<CommandEncoder>(*this);
    currentCommandEncoder = encoder.get();
    return encoder;
}

gfx::VertexAttributeArrayPtr Context::createVertexAttributeArray() const {
    return std::make_shared<VertexAttributeArray>();
}

gfx::UniqueDrawableBuilder Context::createDrawableBuilder(std::string name) {
    return std::make_unique<DrawableBuilder>(std::move(name));
}

gfx::UniformBufferPtr Context::createUniformBuffer(const void* data, std::size_t size, bool persistent, bool) {
    (void)persistent;
    return std::make_shared<UniformBuffer>(*this, data, size);
}

gfx::UniqueUniformBufferArray Context::createLayerUniformBufferArray() {
    return std::make_unique<UniformBufferArray>();
}

gfx::ShaderProgramBasePtr Context::getGenericShader(gfx::ShaderRegistry& registry, const std::string& name) {
    // Align with Metal - just get shader from registry without caching
    const auto shaderGroup = registry.getShaderGroup(name);
    auto shader = shaderGroup ? shaderGroup->getOrCreateShader(*this, {}) : gfx::ShaderProgramBasePtr{};
    return std::static_pointer_cast<gfx::ShaderProgramBase>(std::move(shader));
}

TileLayerGroupPtr Context::createTileLayerGroup(int32_t layerIndex,
                                                std::size_t initialCapacity,
                                                std::string name,
                                                bool renderToTerrain) {
    auto tileLayerGroup = std::make_shared<webgpu::TileLayerGroup>(
        layerIndex, initialCapacity, std::move(name), renderToTerrain);
    return tileLayerGroup;
}

LayerGroupPtr Context::createLayerGroup(int32_t layerIndex,
                                        std::size_t initialCapacity,
                                        std::string name,
                                        bool renderToTerrain) {
    auto layerGroup = std::make_shared<webgpu::LayerGroup>(
        layerIndex, initialCapacity, std::move(name), renderToTerrain);
    return layerGroup;
}

gfx::Texture2DPtr Context::createTexture2D() {
    return std::make_shared<Texture2D>(*this);
}

gfx::DynamicTexturePtr Context::createDynamicTexture(Size size, gfx::TexturePixelType pixelType) {
    return std::make_shared<DynamicTexture>(*this, size, pixelType);
}

RenderTargetPtr Context::createRenderTarget(const Size size,
                                            const gfx::TextureChannelDataType type,
                                            const bool stencil) {
    return std::make_shared<RenderTarget>(*this, size, type, stencil);
}

void Context::resetState(gfx::DepthMode, gfx::ColorMode) {
    // Reset WebGPU render state
}

void Context::setDirtyState() {
    // Mark state as needing update
}

void Context::clearStencilBuffer(int32_t value) {
    // Clear stencil buffer to specified value
    (void)value;
}

bool Context::emplaceOrUpdateUniformBuffer(gfx::UniformBufferPtr& ptr,
                                           const void* data,
                                           std::size_t size,
                                           bool persistent) {
    if (!ptr) {
        ptr = createUniformBuffer(data, size, persistent);
        return true;
    }

    // Update existing buffer
    auto* buffer = static_cast<UniformBuffer*>(ptr.get());
    buffer->update(data, size);
    return false;
}

const gfx::UniformBufferArray& Context::getGlobalUniformBuffers() const {
    return *globalUniformBuffers;
}

gfx::UniformBufferArray& Context::mutableGlobalUniformBuffers() {
    return *globalUniformBuffers;
}

void Context::bindGlobalUniformBuffers(gfx::RenderPass& renderPass) const noexcept {
    // In WebGPU, we can't bind buffers globally to the render pass like Metal does.
    // Instead, we need to ensure these buffers are available for drawables to include
    // in their bind groups. The actual binding happens per-drawable.

    // Store a reference to global buffers in the render pass for drawables to access
    auto& webgpuRenderPass = static_cast<webgpu::RenderPass&>(renderPass);
    webgpuRenderPass.setGlobalUniformBuffers(globalUniformBuffers.get());
}

void Context::unbindGlobalUniformBuffers(gfx::RenderPass& renderPass) const noexcept {
    // Clear the global buffer reference from the render pass
    auto& webgpuRenderPass = static_cast<webgpu::RenderPass&>(renderPass);
    webgpuRenderPass.setGlobalUniformBuffers(nullptr);
}

#if !defined(NDEBUG)
void Context::visualizeStencilBuffer() {
    // Debug visualization of stencil buffer
}

void Context::visualizeDepthBuffer([[maybe_unused]] float depthRangeSize) {
    // Debug visualization of depth buffer
}
#endif

std::unique_ptr<gfx::RenderbufferResource> Context::createRenderbufferResource(gfx::RenderbufferPixelType type,
                                                                               Size size) {
    (void)type;
    (void)size;
    return std::make_unique<RenderbufferResource>();
}

std::unique_ptr<gfx::DrawScopeResource> Context::createDrawScopeResource() {
    return std::make_unique<DrawScopeResource>(*this);
}

// Buffer creation (aligned with Metal)
BufferResource Context::createBuffer(
    const void* data, std::size_t size, uint32_t usage, bool isIndexBuffer, bool persistent) const {
    return BufferResource(const_cast<Context&>(*this), data, size, usage, isIndexBuffer, persistent);
}

// Get reusable tile vertex buffer (aligned with Metal)
const BufferResource& Context::getTileVertexBuffer() {
    if (!tileVertexBuffer) {
        const auto vertices = RenderStaticData::tileVertices();
        const uint32_t usage = WGPUBufferUsage_Vertex;
        tileVertexBuffer = createBuffer(vertices.data(), vertices.bytes(), usage, false, true);
    }
    return *tileVertexBuffer;
}

const VertexBufferResource& Context::getDefaultVertexBuffer(gfx::AttributeDataType type, std::size_t size) {
    auto& buffers = defaultVertexBuffers[type];
    if (!buffers.empty() && buffers.back()->getSizeInBytes() >= size) {
        return *buffers.back();
    }

    // Grow geometrically, so few of these are created.
    const std::size_t previous = buffers.empty() ? 0 : buffers.back()->getSizeInBytes();
    const std::size_t capacity = std::max({size, previous * 2, std::size_t{256}});

    // Colors and opacities default to 1, everything else to 0.
    const bool ones = type == gfx::AttributeDataType::Float4 || type == gfx::AttributeDataType::Float2;
    const std::vector<float> data((capacity + sizeof(float) - 1) / sizeof(float), ones ? 1.0f : 0.0f);
    buffers.push_back(std::make_unique<VertexBufferResource>(
        createBuffer(data.data(), data.size() * sizeof(float), WGPUBufferUsage_Vertex, false, true)));
    return *buffers.back();
}

// Get reusable tile index buffer (aligned with Metal)
const BufferResource& Context::getTileIndexBuffer() {
    if (!tileIndexBuffer) {
        const auto indices = RenderStaticData::quadTriangleIndices();
        const uint32_t usage = WGPUBufferUsage_Index;
        tileIndexBuffer = createBuffer(indices.data(), indices.bytes(), usage, true, true);
    }
    return *tileIndexBuffer;
}

// Fallback texture for shader-declared but unbound texture slots (mirrors Vulkan's
// getDummyTexture). WebGPU requires every bind group a pipeline declares to be set
// on each draw, so an optional/unbound texture binding must still receive a valid
// texture and sampler. Its contents are never sampled (shaders guard on a flag), so
// a 1x1 texture is sufficient.
const std::shared_ptr<Texture2D>& Context::getDummyTexture() {
    if (!dummyTexture) {
        auto image = std::make_shared<PremultipliedImage>(Size{1, 1});
        std::memset(image->data.get(), 0, image->bytes());
        dummyTexture = std::make_shared<Texture2D>(*this);
        dummyTexture->setImage(image);
        dummyTexture->setSamplerConfiguration({.filter = gfx::TextureFilterType::Nearest,
                                               .wrapU = gfx::TextureWrapType::Clamp,
                                               .wrapV = gfx::TextureWrapType::Clamp});
    }
    return dummyTexture;
}

bool Context::renderTileClippingMasks(gfx::RenderPass& renderPass,
                                      RenderStaticData& staticData,
                                      const std::vector<shaders::ClipUBO>& tileUBOs) {
    using ShaderClass = shaders::ShaderSource<shaders::BuiltIn::ClippingMaskProgram, gfx::Backend::Type::WebGPU>;

    if (tileUBOs.empty()) {
        return false;
    }

    if (!clipMaskShader) {
        if (auto group = staticData.shaders->getShaderGroup(ShaderClass::name)) {
            clipMaskShader = std::static_pointer_cast<gfx::ShaderProgramBase>(group->getOrCreateShader(*this, {}));
        }
    }
    if (!clipMaskShader) {
        Log::Error(Event::Render, "WebGPU: Failed to acquire clipping mask shader");
        return false;
    }

    auto& shader = static_cast<webgpu::ShaderProgram&>(*clipMaskShader);
    auto& webgpuRenderPass = static_cast<webgpu::RenderPass&>(renderPass);
    const auto encoder = webgpuRenderPass.getEncoder();
    if (!encoder) {
        Log::Error(Event::Render, "WebGPU: render pass encoder unavailable for clipping masks");
        return false;
    }

    const auto& renderable = webgpuRenderPass.getDescriptor().renderable;
    if (clipMaskRenderable != &renderable) {
        clipMaskPipelineHash.reset();
        clipMaskRenderable = &renderable;
    }

    const auto& vertexResource = getTileVertexBuffer();
    const auto& indexResource = getTileIndexBuffer();
    if (!vertexResource.getBuffer() || !indexResource.getBuffer()) {
        Log::Error(Event::Render, "WebGPU: Missing tile geometry buffers for clipping masks");
        return false;
    }

    const gfx::ColorMode colorMode = gfx::ColorMode::disabled();

    WGPUVertexAttribute vertexAttribute{};
    vertexAttribute.format = WGPUVertexFormat_Sint16x2;
    vertexAttribute.offset = 0;
    vertexAttribute.shaderLocation = static_cast<uint32_t>(ShaderClass::attributes[0].index);

    WGPUVertexBufferLayout vertexLayout{};
    vertexLayout.arrayStride = sizeof(gfx::Vertex<PositionOnlyLayoutAttributes>);
    vertexLayout.attributeCount = 1;
    vertexLayout.attributes = &vertexAttribute;
    vertexLayout.stepMode = WGPUVertexStepMode_Vertex;

    if (!clipMaskPipelineHash) {
        clipMaskPipelineHash = util::hash(colorMode.hash(),
                                          vertexLayout.arrayStride,
                                          static_cast<uint32_t>(vertexAttribute.format),
                                          vertexAttribute.shaderLocation);
    }

    const auto pipeline = shader.getRenderPipeline(renderable,
                                                   &vertexLayout,
                                                   1,
                                                   colorMode,
                                                   clipMaskDepthMode,
                                                   clipMaskStencilMode,
                                                   gfx::DrawModeType::Triangles,
                                                   clipMaskPipelineHash);
    if (!pipeline) {
        Log::Error(Event::Render, "WebGPU: Failed to create clipping mask pipeline");
        return false;
    }

    wgpuRenderPassEncoderSetPipeline(encoder, pipeline);

    wgpuRenderPassEncoderSetVertexBuffer(encoder,
                                         /*slot=*/0,
                                         vertexResource.getBuffer(),
                                         /*offset=*/0,
                                         vertexResource.getSizeInBytes());
    wgpuRenderPassEncoderSetIndexBuffer(encoder,
                                        indexResource.getBuffer(),
                                        WGPUIndexFormat_Uint16,
                                        /*offset=*/0,
                                        indexResource.getSizeInBytes());

    auto& rendererBackend = static_cast<RendererBackend&>(getBackend());
    WGPUDevice device = static_cast<WGPUDevice>(rendererBackend.getDevice());
    if (!device) {
        Log::Error(Event::Render, "WebGPU: Device unavailable for clipping masks");
        return false;
    }

    const auto& bindGroupOrder = shader.getBindGroupOrder();
    if (bindGroupOrder.empty()) {
        Log::Error(Event::Render, "WebGPU: No bind group layouts available for clipping mask shader");
        return false;
    }
    const uint32_t bindGroupIndex = bindGroupOrder.front();
    const auto layout = shader.getBindGroupLayout(bindGroupIndex);
    if (!layout) {
        Log::Error(Event::Render, "WebGPU: Bind group layout missing for clipping mask shader");
        return false;
    }

    const auto& bindingInfos = shader.getBindingInfosForGroup(bindGroupIndex);
    uint32_t uniformBinding = 0;
    bool bindingFound = false;
    for (const auto& info : bindingInfos) {
        if (info.type == webgpu::ShaderProgram::BindingType::UniformBuffer) {
            uniformBinding = info.binding;
            bindingFound = true;
            break;
        }
    }
    if (!bindingFound) {
        Log::Error(Event::Render, "WebGPU: Uniform binding not found for clipping mask shader");
        return false;
    }

    // Each tile gets its own slot in a buffer reused across frames, with a bind group made once per slot.
    // Writes land before the frame's commands run, so a frame that draws masks more than once uses new slots.
    const std::size_t firstSlot = clipMaskSlotsUsed;
    const std::size_t slotsNeeded = firstSlot + tileUBOs.size();
    if (slotsNeeded > clipMaskBindGroups.size() || layout != clipMaskBindGroupLayout) {
        const std::size_t slotCount = std::max(slotsNeeded, clipMaskBindGroups.size() * 2);
        // Draws already recorded keep the old buffer and bind groups alive
        releaseClipMaskBindGroups();
        clipMaskUniformBuffer.emplace(
            createBuffer(nullptr, slotCount * sizeof(ClipMaskSlot), WGPUBufferUsage_Uniform, false, false));
        if (!clipMaskUniformBuffer->getBuffer()) {
            Log::Error(Event::Render, "WebGPU: Failed to allocate uniform buffer for clipping masks");
            clipMaskUniformBuffer.reset();
            return false;
        }

        clipMaskBindGroupLayout = layout;
        clipMaskBindGroups.reserve(slotCount);
        for (const auto slot : std::views::iota(std::size_t{0}, slotCount)) {
            WGPUBindGroupEntry entry{};
            entry.binding = uniformBinding;
            entry.buffer = clipMaskUniformBuffer->getBuffer();
            entry.offset = slot * sizeof(ClipMaskSlot);
            entry.size = sizeof(shaders::ClipUBO);

            WGPUBindGroupDescriptor descriptor{};
            descriptor.layout = layout;
            descriptor.entryCount = 1;
            descriptor.entries = &entry;

            const auto bindGroup = wgpuDeviceCreateBindGroup(device, &descriptor);
            if (!bindGroup) {
                Log::Error(Event::Render, "WebGPU: Failed to create bind group for clipping masks");
                releaseClipMaskBindGroups();
                return false;
            }
            clipMaskBindGroups.push_back(bindGroup);
        }
    }

    std::vector<ClipMaskSlot> slots;
    slots.reserve(tileUBOs.size());
    for (const auto& ubo : tileUBOs) {
        slots.push_back({ubo});
    }
    clipMaskUniformBuffer->update(slots.data(), slots.size() * sizeof(ClipMaskSlot), firstSlot * sizeof(ClipMaskSlot));
    clipMaskSlotsUsed = slotsNeeded;

    for (auto slot = firstSlot; const auto& ubo : tileUBOs) {
        wgpuRenderPassEncoderSetBindGroup(encoder, bindGroupIndex, clipMaskBindGroups[slot++], 0, nullptr);
        wgpuRenderPassEncoderSetStencilReference(encoder, ubo.stencil_ref);

        wgpuRenderPassEncoderDrawIndexed(encoder,
                                         /*indexCount=*/6,
                                         /*instanceCount=*/1,
                                         /*firstIndex=*/0,
                                         /*baseVertex=*/0,
                                         /*firstInstance=*/0);
    }

    auto& renderStats = renderingStats();
    renderStats.numDrawCalls += tileUBOs.size();
    renderStats.totalDrawCalls += tileUBOs.size();

    return true;
}

gfx::AttributeBindingArray Context::getOrCreateVertexBindings(gfx::Context&,
                                                              const gfx::AttributeDataType vertexType,
                                                              const size_t vertexAttributeIndex,
                                                              const std::vector<uint8_t>& vertexData,
                                                              const gfx::VertexAttributeArray& defaults,
                                                              const gfx::VertexAttributeArray& overrides,
                                                              gfx::BufferUsageType,
                                                              const std::optional<std::chrono::duration<double>>&,
                                                              std::shared_ptr<VertexBufferResource>&) {
    static_cast<void>(vertexType);
    static_cast<void>(vertexAttributeIndex);
    static_cast<void>(vertexData);

    gfx::AttributeBindingArray result;
    result.resize(overrides.allocatedSize());

    // Process each vertex attribute
    overrides.visitAttributes([&](const gfx::VertexAttribute& attr) {
        const auto index = static_cast<std::size_t>(attr.getIndex());
        if (index >= result.size()) return;

        // Get the shared raw data if available
        gfx::VertexVectorBasePtr sharedRaw = attr.getSharedRawData();
        if (!sharedRaw) {
            // Try default attributes by ID
            defaults.visitAttributes([&](const gfx::VertexAttribute& defaultAttr) {
                if (!sharedRaw && defaultAttr.getIndex() == attr.getIndex()) {
                    sharedRaw = defaultAttr.getSharedRawData();
                }
            });
        }

        if (sharedRaw) {
            // Create vertex buffer from the shared data
            const auto dataSize = sharedRaw->getRawSize() * sharedRaw->getRawCount();
            if (dataSize > 0) {
                // Create GPU buffer for this vertex attribute
                uint32_t usage = WGPUBufferUsage_Vertex | WGPUBufferUsage_CopyDst;
                auto bufferResource = std::make_shared<VertexBufferResource>(
                    createBuffer(sharedRaw->getRawData(), dataSize, usage, false, false));

                // Create attribute binding
                result[index] = {/*.attribute = */ {attr.getDataType(), /*offset=*/0},
                                 /*.vertexStride = */ static_cast<uint32_t>(attr.getStride()),
                                 /*.vertexBufferResource = */ bufferResource.get(),
                                 /*.vertexOffset = */ 0,
                                 /*.bufferIndex = */ 0};
            }
        }
    });

    return result;
}

} // namespace webgpu
} // namespace mln
