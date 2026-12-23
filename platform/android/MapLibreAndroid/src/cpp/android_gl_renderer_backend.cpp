#include "android_gl_renderer_backend.hpp"

#include <mln/gfx/backend_scope.hpp>
#include <mln/gl/context.hpp>
#include <mln/gl/defines.hpp>
#include <mln/gl/object.hpp>
#include <mln/gl/renderable_resource.hpp>
#include <mln/platform/gl_functions.hpp>
#include <mln/util/logging.hpp>

#include <EGL/egl.h>

#include <algorithm>
#include <cassert>
#include <optional>

namespace mln {
namespace android {

using platform::GLenum;
using platform::GLint;
using platform::GLsizei;
using platform::GLuint;

// With multisampling on, the map draws into a multisampled framebuffer that is resolved into the window
// surface at the end of the frame. A framebuffer rather than a multisampled EGL config, so it works whatever
// configs the device offers, emulators included. The map draws straight into the window surface when
// multisampling is off or the framebuffer cannot be made.
class AndroidGLRenderableResource final : public mln::gl::RenderableResource {
public:
    AndroidGLRenderableResource(AndroidGLRendererBackend& backend_)
        : backend(backend_) {}

    void bind() override {
        assert(gfx::BackendScope::exists());
        const auto size = backend.getSize();
        backend.setFramebufferBinding(multisampleFramebuffer(size, backend.getAntialiasingSampleCount()));
        backend.setViewport(0, 0, size);
    }

    void swap() override {
        resolve();
        const auto& swapBehaviour = static_cast<AndroidGLRendererBackend&>(backend).getSwapBehavior();
        if (swapBehaviour == gfx::Renderable::SwapBehaviour::Flush) {
            static_cast<gl::Context&>(backend.getContext()).finish();
        }
    }

private:
    // Copies the multisampled frame into the window surface and leaves the window surface bound, as
    // `updateAssumedState()` expects at the start of the next frame.
    void resolve() {
        using namespace platform;
        if (!framebuffer) {
            return;
        }

        auto& context = backend.getContext<gl::Context>();
        // The scissor test clips a blit too, and the last drawable may have left it on.
        context.scissorTest = {.x = 0, .y = 0, .width = 0, .height = 0};

        const auto width = static_cast<GLint>(framebufferSize.width);
        const auto height = static_cast<GLint>(framebufferSize.height);
        MBGL_CHECK_ERROR(glBindFramebuffer(GL_READ_FRAMEBUFFER, framebuffer->get()));
        MBGL_CHECK_ERROR(glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0));
        MBGL_CHECK_ERROR(glBlitFramebuffer(0, 0, width, height, 0, 0, width, height, GL_COLOR_BUFFER_BIT, GL_NEAREST));

        // The samples are not needed once resolved, which spares a tiled GPU writing them back to memory.
        const GLenum attachments[] = {GL_COLOR_ATTACHMENT0, GL_DEPTH_STENCIL_ATTACHMENT};
        MBGL_CHECK_ERROR(glInvalidateFramebuffer(GL_READ_FRAMEBUFFER, 2, attachments));

        // The read and draw bindings now differ, so the cached binding no longer says what is bound.
        context.bindFramebuffer.setDirty();
        backend.setFramebufferBinding(0);
    }

    // The color format of the window surface. A blit from a multisampled framebuffer needs the formats of
    // both to be the same.
    static GLenum surfaceColorFormat() {
        const EGLDisplay display = eglGetCurrentDisplay();
        EGLint configId = 0;
        EGLint numConfigs = 0;
        EGLConfig config = nullptr;
        EGLint red = 8;
        EGLint alpha = 8;
        if (display != EGL_NO_DISPLAY &&
            eglQueryContext(display, eglGetCurrentContext(), EGL_CONFIG_ID, &configId) == EGL_TRUE) {
            const EGLint attributes[] = {EGL_CONFIG_ID, configId, EGL_NONE};
            if (eglChooseConfig(display, attributes, &config, 1, &numConfigs) == EGL_TRUE && numConfigs == 1) {
                eglGetConfigAttrib(display, config, EGL_RED_SIZE, &red);
                eglGetConfigAttrib(display, config, EGL_ALPHA_SIZE, &alpha);
            }
        }
        if (red == 5) {
            return GL_RGB565;
        }
        return alpha == 0 ? GL_RGB8 : GL_RGBA8;
    }

    // The multisampled framebuffer to draw into, made or resized as needed, or 0 for the window surface. The
    // requested count is set before the first frame and does not change.
    GLuint multisampleFramebuffer(const Size size, const uint32_t requestedSamples) {
        using namespace platform;
        if (requestedSamples < 2 || unsupported || size.isEmpty()) {
            return 0;
        }
        if (framebuffer && size == framebufferSize) {
            return framebuffer->get();
        }
        releaseFramebuffer();

        GLint maxSamples = 0;
        MBGL_CHECK_ERROR(glGetIntegerv(GL_MAX_SAMPLES, &maxSamples));
        const auto samples = std::min(static_cast<GLsizei>(requestedSamples), static_cast<GLsizei>(maxSamples));
        if (samples < 2) {
            Log::Warning(Event::Render, "Multisampling unsupported, GL_MAX_SAMPLES is " + std::to_string(maxSamples));
            unsupported = true;
            return 0;
        }

        auto& context = backend.getContext<gl::Context>();
        const auto width = static_cast<GLsizei>(size.width);
        const auto height = static_cast<GLsizei>(size.height);

        // The context does not track renderbuffer bindings outside itself, so the one it assumes is put back.
        GLint previousRenderbuffer = 0;
        MBGL_CHECK_ERROR(glGetIntegerv(GL_RENDERBUFFER_BINDING, &previousRenderbuffer));
        const auto makeRenderbuffer = [&](const GLenum format) {
            GLuint id = 0;
            MBGL_CHECK_ERROR(glGenRenderbuffers(1, &id));
            MBGL_CHECK_ERROR(glBindRenderbuffer(GL_RENDERBUFFER, id));
            MBGL_CHECK_ERROR(glRenderbufferStorageMultisample(GL_RENDERBUFFER, samples, format, width, height));
            // NOLINTNEXTLINE(performance-move-const-arg)
            return gl::UniqueRenderbuffer{std::move(id), {&context}};
        };
        colorRenderbuffer.emplace(makeRenderbuffer(surfaceColorFormat()));
        depthStencilRenderbuffer.emplace(makeRenderbuffer(GL_DEPTH24_STENCIL8));
        MBGL_CHECK_ERROR(glBindRenderbuffer(GL_RENDERBUFFER, static_cast<GLuint>(previousRenderbuffer)));

        GLuint framebufferId = 0;
        MBGL_CHECK_ERROR(glGenFramebuffers(1, &framebufferId));
        context.renderingStats().numFrameBuffers++;
        // NOLINTNEXTLINE(performance-move-const-arg)
        framebuffer.emplace(gl::UniqueFramebuffer{std::move(framebufferId), {&context}});

        context.bindFramebuffer = framebuffer->get();
        MBGL_CHECK_ERROR(
            glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, colorRenderbuffer->get()));
        MBGL_CHECK_ERROR(glFramebufferRenderbuffer(
            GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, depthStencilRenderbuffer->get()));
        const GLenum status = MBGL_CHECK_ERROR(glCheckFramebufferStatus(GL_FRAMEBUFFER));

        if (status != GL_FRAMEBUFFER_COMPLETE) {
            Log::Warning(Event::Render, "Multisampled framebuffer incomplete: " + std::to_string(status));
            context.bindFramebuffer = 0;
            releaseFramebuffer();
            unsupported = true;
            return 0;
        }

        framebufferSize = size;
        return framebuffer->get();
    }

    // The context deletes the buffers at its next cleanup, or on its destruction unless it was lost.
    void releaseFramebuffer() {
        framebuffer.reset();
        colorRenderbuffer.reset();
        depthStencilRenderbuffer.reset();
        framebufferSize = {};
    }

    AndroidGLRendererBackend& backend;
    std::optional<gl::UniqueFramebuffer> framebuffer;
    std::optional<gl::UniqueRenderbuffer> colorRenderbuffer;
    std::optional<gl::UniqueRenderbuffer> depthStencilRenderbuffer;
    Size framebufferSize;
    bool unsupported = false;
};

AndroidGLRendererBackend::AndroidGLRendererBackend()
    : gl::RendererBackend(gfx::ContextMode::Unique),
      mln::gfx::Renderable({64, 64}, std::make_unique<AndroidGLRenderableResource>(*this)) {}

AndroidGLRendererBackend::~AndroidGLRendererBackend() = default;

gl::ProcAddress AndroidGLRendererBackend::getExtensionFunctionPointer(const char* name) {
    assert(gfx::BackendScope::exists());
    return eglGetProcAddress(name);
}

void AndroidGLRendererBackend::updateViewPort() {
    assert(gfx::BackendScope::exists());
    setViewport(0, 0, getSize());
}

void AndroidGLRendererBackend::resizeFramebuffer(int width, int height) {
    setRenderableSize({static_cast<uint32_t>(width), static_cast<uint32_t>(height)});
}

PremultipliedImage AndroidGLRendererBackend::readFramebuffer() {
    assert(gfx::BackendScope::exists());
    // `swap()` has already resolved the frame into the window surface, so read that.
    setFramebufferBinding(0);
    return gl::RendererBackend::readFramebuffer(getSize());
}

void AndroidGLRendererBackend::updateAssumedState() {
    assumeFramebufferBinding(0);
    assumeViewport(0, 0, getSize());
}

void AndroidGLRendererBackend::markContextLost() {
    if (context) {
        getContext<gl::Context>().setCleanupOnDestruction(false);
    }
}

} // namespace android
} // namespace mln

namespace mln {
namespace gfx {

template <>
std::unique_ptr<android::AndroidRendererBackend> Backend::Create<mln::gfx::Backend::Type::OpenGL>(ANativeWindow*) {
    return std::make_unique<android::AndroidGLRendererBackend>();
}

} // namespace gfx
} // namespace mln
