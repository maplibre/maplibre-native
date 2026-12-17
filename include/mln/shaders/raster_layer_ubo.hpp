#pragma once

#include <mln/shaders/layer_ubo.hpp>

namespace mln {
namespace shaders {

struct alignas(16) RasterDrawableUBO {
    /*  0 */ std::array<float, 4 * 4> matrix;
    /// How an image source is warped onto its corners: the perspective terms of the projective
    /// mapping, and how far it is blended towards the bilinear one. (0, 0, 1) for raster tiles.
    /* 64 */ std::array<float, 3> image_warp;
    /* 76 */ float pad1;
    /* 80 */
};
static_assert(sizeof(RasterDrawableUBO) == 5 * 16);

/// Evaluated properties that do not depend on the tile
struct alignas(16) RasterEvaluatedPropsUBO {
    /*  0 */ std::array<float, 4> spin_weights;
    /* 16 */ std::array<float, 2> tl_parent;
    /* 24 */ float scale_parent;
    /* 28 */ float buffer_scale;
    /* 32 */ float fade_t;
    /* 36 */ float opacity;
    /* 40 */ float brightness_low;
    /* 44 */ float brightness_high;
    /* 48 */ float saturation_factor;
    /* 52 */ float contrast_factor;
    /* 56 */ float pad1;
    /* 60 */ float pad2;
    /* 64 */
};
static_assert(sizeof(RasterEvaluatedPropsUBO) == 4 * 16);

} // namespace shaders
} // namespace mln
