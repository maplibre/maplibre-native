#pragma once

#include <mln/shaders/layer_ubo.hpp>

namespace mln {
namespace shaders {

/// Uniforms for drawing a layer that was rendered to a texture onto the target, as one surface
struct alignas(16) LayerCompositePropsUBO {
    /*  0 */ std::array<float, 4 * 4> matrix;
    /* 64 */ float opacity;
    /* 68 */ float pad1;
    /* 72 */ float pad2;
    /* 76 */ float pad3;
    /* 80 */
};
static_assert(sizeof(LayerCompositePropsUBO) == 5 * 16);

} // namespace shaders
} // namespace mln
