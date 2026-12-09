#include <mln/gl/renderer_backend.hpp>
#include <mln/gfx/backend_scope.hpp>
#include <mln/gfx/shader_registry.hpp>
#include <mln/gl/context.hpp>
#include <mln/gl/extension.hpp>
#include <mln/shaders/shader_manifest.hpp>
#include <mln/util/instrumentation.hpp>
#include <mln/util/logging.hpp>

#include <mln/shaders/gl/shader_group_gl.hpp>
#include <mln/shaders/gl/legacy/programs.hpp>

#include <cassert>
#include <memory>
#include <stdexcept>

namespace mln {
namespace gl {

RendererBackend::RendererBackend(const gfx::ContextMode contextMode_)
    : gfx::RendererBackend(contextMode_) {}

RendererBackend::RendererBackend(const gfx::ContextMode contextMode_, const TaggedScheduler& threadPool_)
    : gfx::RendererBackend(contextMode_, threadPool_) {}

std::unique_ptr<gfx::Context> RendererBackend::createContext() {
    MLN_TRACE_FUNC();

    auto result = std::make_unique<gl::Context>(
        *this); // Tagged background thread pool will be owned by the RendererBackend
    result->enableDebugging();
    result->initializeExtensions(std::bind(&RendererBackend::getExtensionFunctionPointer, this, std::placeholders::_1));
    return result;
}

PremultipliedImage RendererBackend::readFramebuffer(const Size& size) {
    MLN_TRACE_FUNC();

    return getContext<gl::Context>().readFramebuffer<PremultipliedImage>(size);
}

void RendererBackend::assumeFramebufferBinding(const gl::FramebufferID fbo) {
    MLN_TRACE_FUNC();

    getContext<gl::Context>().bindFramebuffer.setCurrentValue(fbo);
    if (fbo != ImplicitFramebufferBinding) {
        assert(gl::value::BindFramebuffer::Get() == getContext<gl::Context>().bindFramebuffer.getCurrentValue());
    }
}

void RendererBackend::assumeViewport(int32_t x, int32_t y, const Size& size) {
    MLN_TRACE_FUNC();

    getContext<gl::Context>().viewport.setCurrentValue({.x = x, .y = y, .size = size});
    assert(gl::value::Viewport::Get() == getContext<gl::Context>().viewport.getCurrentValue());
}

void RendererBackend::assumeScissorTest(int32_t x, int32_t y, uint32_t width, uint32_t height) {
    MLN_TRACE_FUNC();

    getContext<gl::Context>().scissorTest.setCurrentValue({.x = x, .y = y, .width = width, .height = height});
    assert(gl::value::ScissorTest::Get() == getContext<gl::Context>().scissorTest.getCurrentValue());
}

bool RendererBackend::implicitFramebufferBound() {
    MLN_TRACE_FUNC();

    return getContext<gl::Context>().bindFramebuffer.getCurrentValue() == ImplicitFramebufferBinding;
}

void RendererBackend::setFramebufferBinding(const gl::FramebufferID fbo) {
    MLN_TRACE_FUNC();

    getContext<gl::Context>().bindFramebuffer = fbo;
    if (fbo != ImplicitFramebufferBinding) {
        assert(gl::value::BindFramebuffer::Get() == getContext<gl::Context>().bindFramebuffer.getCurrentValue());
    }
}

void RendererBackend::setViewport(int32_t x, int32_t y, const Size& size) {
    MLN_TRACE_FUNC();

    getContext<gl::Context>().viewport = {.x = x, .y = y, .size = size};
    assert(gl::value::Viewport::Get() == getContext<gl::Context>().viewport.getCurrentValue());
}

void RendererBackend::setScissorTest(int32_t x, int32_t y, uint32_t width, uint32_t height) {
    MLN_TRACE_FUNC();

    getContext<gl::Context>().scissorTest = {.x = x, .y = y, .width = width, .height = height};
    assert(gl::value::ScissorTest::Get() == getContext<gl::Context>().scissorTest.getCurrentValue());
}

RendererBackend::~RendererBackend() = default;

namespace {

/// Registers the shader group of one built-in shader; throws if the registry already has one by its name.
void registerShaderGroup(gfx::ShaderRegistry& registry,
                         const ProgramParameters& programParameters,
                         shaders::BuiltIn shaderID,
                         const ShaderGroupGL::Sources& sources) {
    const auto name = std::string(sources.name);
    if (!registry.registerShaderGroup(std::make_shared<ShaderGroupGL>(programParameters, shaderID, sources), name)) {
        throw std::runtime_error("Failed to register " + name + " with shader registry!");
    }
}

} // namespace

/// @brief Register a list of types with a shader registry instance
/// @tparam ...ShaderID Pack of BuiltIn:: shader IDs
/// @param registry A shader registry instance
/// @param programParameters ProgramParameters used to initialize each instance
template <shaders::BuiltIn... ShaderID>
void registerTypes(gfx::ShaderRegistry& registry, const ProgramParameters& programParameters) {
    MLN_TRACE_FUNC();

    /// The following fold expression will create a shader for every type
    /// in the parameter pack and register it with the shader registry.

    /// Registration throws on registration failure, we shouldn't expect registration to fail
    /// unless the shader registry instance provided already has conflicting programs present.
    (registerShaderGroup(registry, programParameters, ShaderID, ShaderGroupGL::sourcesOf<ShaderID>()), ...);
}

void RendererBackend::initShaders(gfx::ShaderRegistry& shaders, const ProgramParameters& programParameters) {
    MLN_TRACE_FUNC();

    registerTypes<shaders::BuiltIn::BackgroundShader,
                  shaders::BuiltIn::BackgroundPatternShader,
                  shaders::BuiltIn::CircleShader,
                  shaders::BuiltIn::CollisionBoxShader,
                  shaders::BuiltIn::CollisionCircleShader,
                  shaders::BuiltIn::DebugShader,
                  shaders::BuiltIn::FillShader,
                  shaders::BuiltIn::FillOutlineShader,
                  shaders::BuiltIn::FillPatternShader,
                  shaders::BuiltIn::FillOutlinePatternShader,
                  shaders::BuiltIn::FillOutlineTriangulatedShader,
                  shaders::BuiltIn::FillExtrusionShader,
                  shaders::BuiltIn::FillExtrusionPatternShader,
                  shaders::BuiltIn::HeatmapShader,
                  shaders::BuiltIn::HeatmapTextureShader,
                  shaders::BuiltIn::HillshadePrepareShader,
                  shaders::BuiltIn::HillshadeShader,
                  shaders::BuiltIn::ColorReliefShader,
                  shaders::BuiltIn::LineShader,
                  shaders::BuiltIn::LineGradientShader,
                  shaders::BuiltIn::LinePatternShader,
                  shaders::BuiltIn::LineSDFShader,
                  shaders::BuiltIn::LineGradientSDFShader,
                  shaders::BuiltIn::LocationIndicatorShader,
                  shaders::BuiltIn::LocationIndicatorTexturedShader,
                  shaders::BuiltIn::RasterShader,
                  shaders::BuiltIn::SymbolIconShader,
                  shaders::BuiltIn::SymbolSDFShader,
                  shaders::BuiltIn::SymbolTextAndIconShader,
                  shaders::BuiltIn::TerrainShader,
                  shaders::BuiltIn::TerrainDepthShader>(shaders, programParameters);

    // Initialize legacy shader programs
    Programs programs(programParameters);
    programs.registerWith(shaders);
}

} // namespace gl
} // namespace mln
