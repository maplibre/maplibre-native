#pragma once

#include <mln/gfx/offscreen_texture.hpp>
#include <mln/gfx/types.hpp>

namespace mln {
namespace gl {

class Context;

class OffscreenTexture final : public gfx::OffscreenTexture {
public:
    /// @param depthStencil Whether to attach a combined depth and stencil renderbuffer
    OffscreenTexture(gl::Context&,
                     Size size,
                     gfx::TextureChannelDataType type = gfx::TextureChannelDataType::UnsignedByte,
                     bool depthStencil = false);

    bool isRenderable() override;

    PremultipliedImage readStillImage() override;
    const gfx::Texture2DPtr& getTexture() override;
};

} // namespace gl
} // namespace mln
