layout (std140) uniform GlobalPaintParamsUBO {
    highp vec2 u_pattern_atlas_texsize;
    highp vec2 u_units_to_pixels;
    highp vec2 u_world_size;
    highp float u_camera_to_center_distance;
    highp float u_symbol_fade_change;
    highp float u_aspect_ratio;
    highp float u_pixel_ratio;
    highp float u_map_zoom;
    lowp float global_pad1;
    highp vec4 u_drape_tile;
};

layout (std140) uniform RasterDrawableUBO {
    highp mat4 u_matrix;
    highp vec3 u_image_warp;
    lowp float drawable_pad1;
};
layout (std140) uniform RasterEvaluatedPropsUBO {
    highp vec3 u_spin_weights;
    highp vec2 u_tl_parent;
    highp float u_scale_parent;
    highp float u_buffer_scale;
    highp float u_fade_t;
    highp float u_opacity;
    highp float u_brightness_low;
    highp float u_brightness_high;
    highp float u_saturation_factor;
    highp float u_contrast_factor;
    lowp float props_pad1;
    lowp float props_pad2;
};

layout (location = 0) in vec2 a_pos;
layout (location = 1) in vec2 a_texture_pos;

out vec3 v_pos0;
out vec3 v_pos1;

void main() {
    gl_Position = u_matrix * vec4(a_pos, 0, 1);
    gl_Position = apply_drape_transform(gl_Position, u_matrix, u_drape_tile);
    // We are using Int16 for texture position coordinates to give us enough precision for
    // fractional coordinates. We use 8192 to scale the texture coordinates in the buffer
    // as an arbitrarily high number to preserve adequate precision when rendering.
    // This is also the same value as the EXTENT we are using for our tile buffer pos coordinates,
    // so math for modifying either is consistent.
    vec2 pos0 = (((a_texture_pos / 8192.0) - 0.5) / u_buffer_scale ) + 0.5;
    vec2 pos1 = (pos0 * u_scale_parent) + u_tl_parent;

    // An image source is mapped projectively onto its corners: the texture position is weighted by
    // the reciprocal of the mapping's denominator here and divided by it per fragment. u_image_warp.z
    // blends towards the bilinear mapping, whose weight is one, and is one for raster tiles.
    float denominator = dot(u_image_warp.xy, a_texture_pos / 8192.0) + 1.0;
    float perspectiveRatio = mix(1.0 / denominator, 1.0, u_image_warp.z);
    v_pos0 = vec3(pos0 * perspectiveRatio, perspectiveRatio);
    v_pos1 = vec3(pos1 * perspectiveRatio, perspectiveRatio);
}
