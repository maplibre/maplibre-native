// Metal source for the `gltf` plugin layer: a lit mesh drawn at every point of the layer's source.
//
// The mesh is stored once per point with its model-space offset kept apart from the point's tile
// coordinate, so heading, size and opacity are evaluated per frame as paint properties rather
// than baked into the tile at layout time. Size is in meters (`model-scale`), so a model keeps its real-world
// size at every zoom.
#pragma once

inline constexpr char gltfMetalSource[] = R"SHADER(
#include <metal_stdlib>
using namespace metal;

struct alignas(16) GltfUBO {
    float4x4 matrix;
    float4 camera;  // pixels_to_gl_units.xy, pixels_to_tile_units, unused
    float4 view;    // bearing, pixel_ratio, pixels_per_meter, unused
    float heading;
    float scale;
    float opacity;
    float variant;
    float4 interpolation;  // heading, scale, opacity, variant
    float4 interpolation1; // tint, unused
    float4 tint;           // premultiplied, as the host passes colors
};

struct GltfVertex {
    short2 a_position [[attribute(0)]];   // the anchor's tile coordinate, repeated for every mesh vertex
#if !MLN_PLUGIN_PROPERTY_MODEL_HEADING_IS_UNIFORM
    float2 a_heading [[attribute(1)]];
#endif
#if !MLN_PLUGIN_PROPERTY_MODEL_SCALE_IS_UNIFORM
    float2 a_scale [[attribute(2)]];
#endif
#if !MLN_PLUGIN_PROPERTY_MODEL_OPACITY_IS_UNIFORM
    float2 a_opacity [[attribute(3)]];
#endif
    float3 a_model [[attribute(4)]];      // mesh vertex, in mesh units
    float3 a_normal [[attribute(5)]];
    float4 a_color [[attribute(6)]];      // straight alpha
#if !MLN_PLUGIN_PROPERTY_MODEL_VARIANT_IS_UNIFORM
    float2 a_variant [[attribute(7)]];
#endif
    float4 a_variant_color [[attribute(8)]]; // the color in the first material variant, straight alpha
#if !MLN_PLUGIN_PROPERTY_MODEL_TINT_IS_UNIFORM
    float4 a_tint_min [[attribute(9)]];
    float4 a_tint_max [[attribute(10)]];
#endif
    // How far the material follows model-tint and how far the tint is lightened for it, from its extras.tint and
    // extras.tintLighten.
    float2 a_tint_weight [[attribute(11)]];
};

float3 srgbToLinear(float3 c) {
    return select(pow((c + 0.055) / 1.055, float3(2.4)), c / 12.92, c <= float3(0.04045));
}

struct GltfVaryings {
    float4 position [[position]];
    float3 normal;
    float4 color;
};

vertex GltfVaryings gltfVertex(GltfVertex in [[stage_in]],
                               constant GltfUBO& u [[buffer(MLN_PLUGIN_UNIFORM_0_BINDING)]]) {
    float heading = u.heading;
#if !MLN_PLUGIN_PROPERTY_MODEL_HEADING_IS_UNIFORM
    heading = mix(in.a_heading.x, in.a_heading.y, u.interpolation.x);
#endif
    float scale = u.scale;
#if !MLN_PLUGIN_PROPERTY_MODEL_SCALE_IS_UNIFORM
    scale = mix(in.a_scale.x, in.a_scale.y, u.interpolation.y);
#endif
    float opacity = u.opacity;
#if !MLN_PLUGIN_PROPERTY_MODEL_OPACITY_IS_UNIFORM
    opacity = mix(in.a_opacity.x, in.a_opacity.y, u.interpolation.z);
#endif
    float variant = u.variant;
#if !MLN_PLUGIN_PROPERTY_MODEL_VARIANT_IS_UNIFORM
    variant = mix(in.a_variant.x, in.a_variant.y, u.interpolation.w);
#endif
    float4 tint = u.tint;
#if !MLN_PLUGIN_PROPERTY_MODEL_TINT_IS_UNIFORM
    tint = mix(in.a_tint_min, in.a_tint_max, u.interpolation1.x);
#endif

    float2 center = float2(in.a_position);
    // The projection reads z as meters and scales it by pixels-per-meter.
    float pixelsPerMeter = u.view.z;

    float tileUnitsPerMeshUnit = scale * pixelsPerMeter * u.camera.z;

    // glTF is right-handed with +Y up and its front facing +Z, which leaves +X on the model's left. At heading 0
    // the front faces north, so +Z is north, +Y up and +X west: a rotation, where +X east would mirror the model.
    // Tile y grows southwards, and the heading turns clockwise.
    float b = heading * 0.017453292519943295;
    float c = cos(b);
    float s = sin(b);
    float2 ground = float2(-c * in.a_model.x + s * in.a_model.z, -s * in.a_model.x - c * in.a_model.z);

    GltfVaryings out;
    out.position = u.matrix * float4(center + ground * tileUnitsPerMeshUnit,
                                     in.a_model.y * scale,
                                     1.0);
    out.normal = float3(-c * in.a_normal.x + s * in.a_normal.z, -s * in.a_normal.x - c * in.a_normal.z, in.a_normal.y);
    // Blended while still linear, as the material colours are, before the fragment encodes them.
    float4 color = mix(in.a_color, in.a_variant_color, clamp(variant, 0.0, 1.0));
    // The tint is an sRGB style color, premultiplied, so it is unpremultiplied and decoded to linear first. Its
    // alpha is how strongly it applies, so a transition from transparent fades it in.
    if (tint.a > 0.0) {
        float3 tintColor = srgbToLinear(clamp(tint.rgb / tint.a, 0.0, 1.0));
        tintColor = mix(tintColor, float3(1.0), clamp(in.a_tint_weight.y, 0.0, 1.0));
        color.rgb = mix(color.rgb, tintColor, clamp(tint.a * in.a_tint_weight.x, 0.0, 1.0));
    }
    out.color = float4(color.rgb, color.a * clamp(opacity, 0.0, 1.0));
    return out;
}

// glTF colours are linear, while the map draws into a non-sRGB target whose every other colour is already sRGB
// encoded, so the lit colour is encoded here. Written as is, a linear colour reads far too dark: blue70 #184DA4
// is stored as (0.009, 0.074, 0.371) and would show as #02135F.
float3 linearToSrgb(float3 c) {
    return select(1.055 * pow(c, float3(1.0 / 2.4)) - 0.055, c * 12.92, c <= float3(0.0031308));
}

fragment float4 gltfFragment(GltfVaryings in [[stage_in]]) {
    float light = 0.32 + 0.68 * max(dot(normalize(in.normal), normalize(float3(0.35, -0.45, 0.82))), 0.0);
    float3 color = linearToSrgb(clamp(in.color.rgb * light, 0.0, 1.0));
    return float4(color * in.color.a, in.color.a);
}
)SHADER";
