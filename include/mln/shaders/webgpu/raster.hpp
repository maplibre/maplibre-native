#pragma once

#include <mln/shaders/shader_source.hpp>
#include <mln/shaders/webgpu/shader_program.hpp>
#include <mln/shaders/raster_layer_ubo.hpp>

namespace mln {
namespace shaders {

template <>
struct ShaderSource<BuiltIn::RasterShader, gfx::Backend::Type::WebGPU> {
    static constexpr const char* name = "RasterShader";
    static const std::array<AttributeInfo, 2> attributes;
    static constexpr std::array<AttributeInfo, 0> instanceAttributes{};
    static const std::array<TextureInfo, 2> textures;

    static constexpr auto vertex = R"(
struct VertexInput {
    @location(0) position: vec2<i32>,
    @location(1) texcoord: vec2<i32>,
};

struct VertexOutput {
    @builtin(position) position: vec4<f32>,
    @location(0) pos0: vec3<f32>,
    @location(1) pos1: vec3<f32>,
};

struct RasterDrawableUBO {
    matrix: mat4x4<f32>,
    image_warp: vec3<f32>,
    pad1: f32,
};

struct RasterEvaluatedPropsUBO {
    spin_weights: vec4<f32>,
    tl_parent: vec2<f32>,
    scale_parent: f32,
    buffer_scale: f32,
    fade_t: f32,
    opacity: f32,
    brightness_low: f32,
    brightness_high: f32,
    saturation_factor: f32,
    contrast_factor: f32,
    pad1: f32,
    pad2: f32,
};

struct GlobalIndexUBO {
    value: u32,
    pad0: vec3<u32>,
};

struct GlobalPaintParamsUBO {
    pattern_atlas_texsize: vec2<f32>,
    units_to_pixels: vec2<f32>,
    world_size: vec2<f32>,
    camera_to_center_distance: f32,
    symbol_fade_change: f32,
    aspect_ratio: f32,
    pixel_ratio: f32,
    map_zoom: f32,
    pad1: f32,
    drape_tile: vec4<f32>,
};

@group(0) @binding(0) var<uniform> paintParams: GlobalPaintParamsUBO;

@group(0) @binding(1) var<uniform> globalIndex: GlobalIndexUBO;
@group(0) @binding(2) var<storage, read> drawableVector: array<RasterDrawableUBO>;
@group(0) @binding(4) var<uniform> props: RasterEvaluatedPropsUBO;

@vertex
fn main(in: VertexInput) -> VertexOutput {
    var out: VertexOutput;
    let drawable = drawableVector[globalIndex.value];
    let raw_clip = drawable.matrix * vec4<f32>(f32(in.position.x), f32(in.position.y), 0.0, 1.0);
    let clip = apply_drape_transform(raw_clip, drawable.matrix, paintParams.drape_tile);
    out.position = clip;

    let tex = vec2<f32>(f32(in.texcoord.x), f32(in.texcoord.y));
    let pos0 = (((tex / 8192.0) - vec2<f32>(0.5, 0.5)) / props.buffer_scale) + vec2<f32>(0.5, 0.5);
    let pos1 = pos0 * props.scale_parent + props.tl_parent;

    // An image source is mapped projectively onto its corners: the texture position is weighted by
    // the reciprocal of the mapping's denominator here and divided by it per fragment. image_warp.z
    // blends towards the bilinear mapping, whose weight is one, and is one for raster tiles.
    let denominator = dot(drawable.image_warp.xy, tex / 8192.0) + 1.0;
    let perspective_ratio = mix(1.0 / denominator, 1.0, drawable.image_warp.z);
    out.pos0 = vec3<f32>(pos0 * perspective_ratio, perspective_ratio);
    out.pos1 = vec3<f32>(pos1 * perspective_ratio, perspective_ratio);

    return out;
}
)";

    static constexpr auto fragment = R"(
struct FragmentInput {
    @location(0) pos0: vec3<f32>,
    @location(1) pos1: vec3<f32>,
};

struct RasterEvaluatedPropsUBO {
    spin_weights: vec4<f32>,
    tl_parent: vec2<f32>,
    scale_parent: f32,
    buffer_scale: f32,
    fade_t: f32,
    opacity: f32,
    brightness_low: f32,
    brightness_high: f32,
    saturation_factor: f32,
    contrast_factor: f32,
    pad1: f32,
    pad2: f32,
};

@group(0) @binding(4) var<uniform> props: RasterEvaluatedPropsUBO;
@group(1) @binding(0) var texture_sampler: sampler;
@group(1) @binding(1) var image0: texture_2d<f32>;
@group(1) @binding(2) var image1: texture_2d<f32>;

@fragment
fn main(in: FragmentInput) -> @location(0) vec4<f32> {
    var color0 = textureSample(image0, texture_sampler, in.pos0.xy / in.pos0.z);
    var color1 = textureSample(image1, texture_sampler, in.pos1.xy / in.pos1.z);

    if (color0.a > 0.0) {
        color0 = vec4<f32>(color0.rgb / color0.a, color0.a);
    }
    if (color1.a > 0.0) {
        color1 = vec4<f32>(color1.rgb / color1.a, color1.a);
    }

    var color = mix(color0, color1, props.fade_t);
    color.a = color.a * props.opacity;
    var rgb = color.rgb;

    let spin = props.spin_weights;
    rgb = vec3<f32>(dot(rgb, spin.xyz),
                    dot(rgb, spin.zxy),
                    dot(rgb, spin.yzx));

    let average = (color.r + color.g + color.b) / 3.0;
    rgb = rgb + (average - rgb) * props.saturation_factor;
    rgb = (rgb - vec3<f32>(0.5, 0.5, 0.5)) * props.contrast_factor + vec3<f32>(0.5, 0.5, 0.5);

    let high_vec = vec3<f32>(props.brightness_low, props.brightness_low, props.brightness_low);
    let low_vec = vec3<f32>(props.brightness_high, props.brightness_high, props.brightness_high);

    let final_rgb = mix(high_vec, low_vec, rgb) * color.a;
    return vec4<f32>(final_rgb, color.a);
}
)";
};

} // namespace shaders
} // namespace mln
