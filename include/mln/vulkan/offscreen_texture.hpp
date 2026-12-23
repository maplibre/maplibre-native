#pragma once

#include <mln/gfx/offscreen_texture.hpp>
#include <mln/gfx/types.hpp>
#include <mln/vulkan/renderer_backend.hpp>

#include <cstddef>
#include <functional>

namespace mln {
namespace vulkan {

class Context;
class Texture2D;

struct OffscreenRenderPassKey {
    vk::Format colorFormat = vk::Format::eUndefined;

    bool operator==(const OffscreenRenderPassKey&) const = default;

    struct Hasher {
        std::size_t operator()(const OffscreenRenderPassKey& key) const noexcept {
            return std::hash<vk::Format>()(key.colorFormat);
        }
    };
};

class OffscreenTexture final : public gfx::OffscreenTexture {
public:
    OffscreenTexture(Context&, Size size, gfx::TextureChannelDataType type, bool depth, bool stencil);

    bool isRenderable() override;

    PremultipliedImage readStillImage() override;
    const gfx::Texture2DPtr& getTexture() override;
};

} // namespace vulkan
} // namespace mln
