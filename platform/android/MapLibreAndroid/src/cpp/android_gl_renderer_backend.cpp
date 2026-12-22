#include "android_gl_renderer_backend.hpp"

#include <mln/gfx/backend_scope.hpp>
#include <mln/gl/context.hpp>
#include <mln/gl/defines.hpp>
#include <mln/gl/renderable_resource.hpp>
#include <mln/platform/gl_functions.hpp>
#include <mln/util/logging.hpp>

#include <EGL/egl.h>

#include <algorithm>
#include <cassert>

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

    // Copies the multisampled frame into the window surface. The bindings are put back as they were, so the
    // context's state cache stays true.
    void resolve() {
        using namespace platform;
        if (framebuffer == 0) {
            return;
        }

        GLint previousFramebuffer = 0;
        MBGL_CHECK_ERROR(glGetIntegerv(GL_FRAMEBUFFER_BINDING, &previousFramebuffer));

        const auto width = static_cast<GLint>(framebufferSize.width);
        const auto height = static_cast<GLint>(framebufferSize.height);
        MBGL_CHECK_ERROR(glBindFramebuffer(GL_READ_FRAMEBUFFER, framebuffer));
        MBGL_CHECK_ERROR(glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0));
        MBGL_CHECK_ERROR(glBlitFramebuffer(0, 0, width, height, 0, 0, width, height, GL_COLOR_BUFFER_BIT, GL_NEAREST));

        // The samples are not needed once resolved, which spares a tiled GPU writing them back to memory.
        const GLenum attachments[] = {GL_COLOR_ATTACHMENT0, GL_DEPTH_STENCIL_ATTACHMENT};
        MBGL_CHECK_ERROR(glInvalidateFramebuffer(GL_READ_FRAMEBUFFER, 2, attachments));

        MBGL_CHECK_ERROR(glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(previousFramebuffer)));
    }

private:
    // The multisampled framebuffer to draw into, made or resized as needed, or 0 for the window surface.
    GLuint multisampleFramebuffer(const Size size, const uint32_t requestedSamples) {
        using namespace platform;
        if (requestedSamples != framebufferRequestedSamples) {
            releaseFramebuffer();
            framebufferRequestedSamples = requestedSamples;
            unsupported = false;
        }
        if (requestedSamples < 2 || unsupported || size.isEmpty()) {
            return 0;
        }
        if (framebuffer != 0 && size == framebufferSize) {
            return framebuffer;
        }

        GLint maxSamples = 0;
        MBGL_CHECK_ERROR(glGetIntegerv(GL_MAX_SAMPLES, &maxSamples));
        const auto samples = std::min(static_cast<GLsizei>(requestedSamples), static_cast<GLsizei>(maxSamples));
        if (samples < 2) {
            Log::Warning(Event::Render, "Multisampling unsupported, GL_MAX_SAMPLES is " + std::to_string(maxSamples));
            unsupported = true;
            return 0;
        }

        GLint previousFramebuffer = 0;
        GLint previousRenderbuffer = 0;
        MBGL_CHECK_ERROR(glGetIntegerv(GL_FRAMEBUFFER_BINDING, &previousFramebuffer));
        MBGL_CHECK_ERROR(glGetIntegerv(GL_RENDERBUFFER_BINDING, &previousRenderbuffer));

        if (framebuffer == 0) {
            MBGL_CHECK_ERROR(glGenFramebuffers(1, &framebuffer));
            MBGL_CHECK_ERROR(glGenRenderbuffers(2, renderbuffers));
        }

        const auto width = static_cast<GLsizei>(size.width);
        const auto height = static_cast<GLsizei>(size.height);
        MBGL_CHECK_ERROR(glBindRenderbuffer(GL_RENDERBUFFER, renderbuffers[0]));
        MBGL_CHECK_ERROR(glRenderbufferStorageMultisample(GL_RENDERBUFFER, samples, GL_RGBA8, width, height));
        MBGL_CHECK_ERROR(glBindRenderbuffer(GL_RENDERBUFFER, renderbuffers[1]));
        MBGL_CHECK_ERROR(
            glRenderbufferStorageMultisample(GL_RENDERBUFFER, samples, GL_DEPTH24_STENCIL8, width, height));

        MBGL_CHECK_ERROR(glBindFramebuffer(GL_FRAMEBUFFER, framebuffer));
        MBGL_CHECK_ERROR(
            glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, renderbuffers[0]));
        MBGL_CHECK_ERROR(
            glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, renderbuffers[1]));
        const GLenum status = MBGL_CHECK_ERROR(glCheckFramebufferStatus(GL_FRAMEBUFFER));

        MBGL_CHECK_ERROR(glBindRenderbuffer(GL_RENDERBUFFER, static_cast<GLuint>(previousRenderbuffer)));
        MBGL_CHECK_ERROR(glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(previousFramebuffer)));

        if (status != GL_FRAMEBUFFER_COMPLETE) {
            Log::Warning(Event::Render, "Multisampled framebuffer incomplete: " + std::to_string(status));
            releaseFramebuffer();
            unsupported = true;
            return 0;
        }

        framebufferSize = size;
        return framebuffer;
    }

    void releaseFramebuffer() {
        using namespace platform;
        if (framebuffer == 0) {
            return;
        }
        MBGL_CHECK_ERROR(glDeleteFramebuffers(1, &framebuffer));
        MBGL_CHECK_ERROR(glDeleteRenderbuffers(2, renderbuffers));
        framebuffer = 0;
        renderbuffers[0] = renderbuffers[1] = 0;
        framebufferSize = {};
    }

    AndroidGLRendererBackend& backend;
    GLuint framebuffer = 0;
    GLuint renderbuffers[2] = {0, 0};
    Size framebufferSize;
    uint32_t framebufferRequestedSamples = 1;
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
    // A multisampled framebuffer cannot be read: resolve it and read the window surface.
    getResource<AndroidGLRenderableResource>().resolve();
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
