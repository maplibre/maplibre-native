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
    float padding;
    float4 interpolation; // heading, scale, opacity, unused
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
    float a_shade [[attribute(7)]];       // the shade floor, 1 for no light
};

struct GltfVaryings {
    float4 position [[position]];
    float3 normal;
    float4 color;
    float shade;
    float3 light;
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

    GltfVaryings out;
    // What draws nothing must not write depth either, or it would hide the models behind it: a feature hidden by its
    // opacity, and a material whose alpha is 0, a BLEND one or one recolored by `model-material-colors`. Every vertex
    // of a triangle belongs to one feature and one material, so all three move past the far plane and the triangle
    // is clipped.
    float alpha = in.a_color.a * clamp(opacity, 0.0, 1.0);
    if (alpha <= 0.0) {
        out.position = float4(0.0, 0.0, 2.0, 1.0);
        out.normal = float3(0.0);
        out.color = float4(0.0);
        out.shade = 1.0;
        out.light = float3(0.0, 0.0, 1.0);
        return out;
    }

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

    out.position = u.matrix * float4(center + ground * tileUnitsPerMeshUnit,
                                     in.a_model.y * scale,
                                     1.0);
    out.normal = float3(-c * in.a_normal.x + s * in.a_normal.z, -s * in.a_normal.x - c * in.a_normal.z, in.a_normal.y);
    out.color = float4(in.a_color.rgb, alpha);
    out.shade = in.a_shade;
    // The light comes from the top left of the screen, 52 degrees up, as a style's `light` is anchored to the viewport
    // by default, so a model's shading does not swing round as the map turns. The bearing is the transform's, the
    // negated camera bearing, and the top left of the screen lies 45 degrees anticlockwise of the camera's.
    float lightAzimuth = -u.view.x - 0.7853981633974483;
    out.light = float3(0.6156614753256583 * sin(lightAzimuth),
                       -0.6156614753256583 * cos(lightAzimuth),
                       0.788010753606722);
    return out;
}

// glTF colours are linear, while the map draws into a non-sRGB target whose every other colour is already sRGB
// encoded, so the lit colour is encoded here. Written as is, a linear colour reads far too dark: blue70 #184DA4
// is stored as (0.009, 0.074, 0.371) and would show as #02135F.
float3 linearToSrgb(float3 c) {
    return select(1.055 * pow(c, float3(1.0 / 2.4)) - 0.055, c * 12.92, c <= float3(0.0031308));
}

fragment float4 gltfFragment(GltfVaryings in [[stage_in]]) {
    float light = in.shade + (1.0 - in.shade) * max(dot(normalize(in.normal), in.light), 0.0);
    float3 color = linearToSrgb(clamp(in.color.rgb * light, 0.0, 1.0));
    return float4(color * in.color.a, in.color.a);
}
)SHADER";
