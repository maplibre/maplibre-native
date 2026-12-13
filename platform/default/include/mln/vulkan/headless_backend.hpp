#pragma once

#include <mln/gfx/headless_backend.hpp>
#include <mln/vulkan/renderer_backend.hpp>
#include <memory>
#include <functional>

namespace mln {
namespace vulkan {

class Texture2D;

class HeadlessBackend final : public vulkan::RendererBackend, public gfx::HeadlessBackend {
public:
    HeadlessBackend(Size = {256, 256},
                    SwapBehaviour = SwapBehaviour::NoFlush,
                    gfx::ContextMode = gfx::ContextMode::Unique);
    ~HeadlessBackend() override;
    gfx::Renderable& getDefaultRenderable() override;
    // The image is read back with its alpha
    bool showsThroughClear() const override { return true; }
    PremultipliedImage readStillImage() override;
    RendererBackend* getRendererBackend() override;

    class Impl {
    public:
        virtual ~Impl() = default;
        virtual bool glNeedsActiveContextOnDestruction() const { return false; }
        virtual void activateContext() {}
        virtual void deactivateContext() {}
        virtual void getContext() {}
    };

private:
    void activate() override;
    void deactivate() override;

    void createImpl();

private:
    std::unique_ptr<Impl> impl;
    bool active = false;
};

} // namespace vulkan
} // namespace mln
