// GLSL source for the `gltf` plugin layer, the OpenGL ES 3.0 translation of gltf_shader_metal.hpp.
#pragma once

inline constexpr char gltfOpenGLVertex[] = R"SHADER(
in vec2 a_position;   // the anchor's tile coordinate, repeated for every mesh vertex
#if !MLN_PLUGIN_PROPERTY_MODEL_HEADING_IS_UNIFORM
in vec2 a_heading;
#endif
#if !MLN_PLUGIN_PROPERTY_MODEL_SCALE_IS_UNIFORM
in vec2 a_scale;
#endif
#if !MLN_PLUGIN_PROPERTY_MODEL_OPACITY_IS_UNIFORM
in vec2 a_opacity;
#endif
in vec3 a_model;      // mesh vertex, in mesh units
in vec3 a_normal;
in vec4 a_color;      // straight alpha

layout(std140) uniform GltfUBO {
    mat4 matrix;
    vec4 camera;        // pixels_to_gl_units.xy, pixels_to_tile_units, unused
    vec4 view;          // bearing, pixel_ratio, pixels_per_meter, unused
    float heading;
    float scale;
    float opacity;
    float padding;
    vec4 interpolation; // heading, scale, opacity, unused
} u;

out vec3 v_normal;
out vec4 v_color;

void main() {
    float heading = u.heading;
#if !MLN_PLUGIN_PROPERTY_MODEL_HEADING_IS_UNIFORM
    heading = mix(a_heading.x, a_heading.y, u.interpolation.x);
#endif
    float scale = u.scale;
#if !MLN_PLUGIN_PROPERTY_MODEL_SCALE_IS_UNIFORM
    scale = mix(a_scale.x, a_scale.y, u.interpolation.y);
#endif
    float opacity = u.opacity;
#if !MLN_PLUGIN_PROPERTY_MODEL_OPACITY_IS_UNIFORM
    opacity = mix(a_opacity.x, a_opacity.y, u.interpolation.z);
#endif

    // What draws nothing must not write depth either, or it would hide the models behind it: a feature hidden by its
    // opacity, and a material whose alpha is 0, a BLEND one or one recolored by `model-material-colors`. Every vertex
    // of a triangle belongs to one feature and one material, so all three move past the far plane and the triangle
    // is clipped.
    float alpha = a_color.a * clamp(opacity, 0.0, 1.0);
    if (alpha <= 0.0) {
        gl_Position = vec4(0.0, 0.0, 2.0, 1.0);
        v_normal = vec3(0.0);
        v_color = vec4(0.0);
        return;
    }

    vec2 center = a_position;
    // The projection reads z as meters and scales it by pixels-per-meter.
    float pixelsPerMeter = u.view.z;

    float tileUnitsPerMeshUnit = scale * pixelsPerMeter * u.camera.z;

    // glTF is right-handed with +Y up and its front facing +Z, which leaves +X on the model's left. At heading 0
    // the front faces north, so +Z is north, +Y up and +X west: a rotation, where +X east would mirror the model.
    // Tile y grows southwards, and the heading turns clockwise.
    float b = heading * 0.017453292519943295;
    float c = cos(b);
    float s = sin(b);
    vec2 ground = vec2(-c * a_model.x + s * a_model.z, -s * a_model.x - c * a_model.z);

    gl_Position = u.matrix * vec4(center + ground * tileUnitsPerMeshUnit, a_model.y * scale, 1.0);
    v_normal = vec3(-c * a_normal.x + s * a_normal.z, -s * a_normal.x - c * a_normal.z, a_normal.y);
    v_color = vec4(a_color.rgb, alpha);
}
)SHADER";

inline constexpr char gltfOpenGLFragment[] = R"SHADER(
in vec3 v_normal;
in vec4 v_color;

// glTF colours are linear, while the map draws into a non-sRGB target whose every other colour is already sRGB
// encoded, so the lit colour is encoded here. Written as is, a linear colour reads far too dark: blue70 #184DA4
// is stored as (0.009, 0.074, 0.371) and would show as #02135F.
vec3 linearToSrgb(vec3 c) {
    return mix(1.055 * pow(c, vec3(1.0 / 2.4)) - 0.055, c * 12.92, vec3(lessThanEqual(c, vec3(0.0031308))));
}

void main() {
    float light = 0.32 + 0.68 * max(dot(normalize(v_normal), normalize(vec3(0.35, -0.45, 0.82))), 0.0);
    vec3 color = linearToSrgb(clamp(v_color.rgb * light, 0.0, 1.0));
    fragColor = vec4(color * v_color.a, v_color.a);
}
)SHADER";
