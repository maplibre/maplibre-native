#pragma once

#include <mln/shaders/symbol_layer_ubo.hpp>
#include <mln/shaders/shader_source.hpp>
#include <mln/shaders/mtl/shader_program.hpp>

namespace mln {
namespace shaders {

constexpr auto symbolShaderPrelude = R"(

enum {
    idSymbolDrawableUBO = idDrawableReservedVertexOnlyUBO,
    idSymbolTilePropsUBO = idDrawableReservedFragmentOnlyUBO,
    idSymbolEvaluatedPropsUBO = drawableReservedUBOCount,
    symbolUBOCount
};

struct alignas(16) SymbolDrawableUBO {
    /*   0 */ float4x4 matrix;
    /*  64 */ float4x4 label_plane_matrix;
    /* 128 */ float4x4 coord_matrix;

    /* 192 */ float2 texsize;
    /* 200 */ float2 texsize_icon;

    /* 208 */ /*bool*/ int is_text_prop;
    /* 212 */ /*bool*/ int rotate_symbol;
    /* 216 */ /*bool*/ int pitch_with_map;
    /* 220 */ /*bool*/ int is_size_zoom_constant;
    /* 224 */ /*bool*/ int is_size_feature_constant;
    /* 228 */ /*bool*/ int is_offset;

    /* 232 */ float size_t;
    /* 236 */ float size;

    // Interpolations
    /* 240 */ float fill_color_t;
    /* 244 */ float halo_color_t;
    /* 248 */ float opacity_t;
    /* 252 */ float halo_width_t;
    /* 256 */ float halo_blur_t;
    /* 260 */ float haze_alpha;  // the distance haze's alpha; 0 when there is none
    /* 264 */ float2 haze_ramp;  // haze = clamp(x - y / view depth, 0, 1)^2

    // 3D terrain elevation
    /* 272 */ float4 dem_coords;
    /* 288 */ float4 dem_unpack;
    /* 304 */ float dem_dim;
    /* 308 */ float dem_exaggeration;
    /* 312 */ float dem_enabled;
    /* 316 */ float depth_enabled;
    /* 320 */
};
static_assert(sizeof(SymbolDrawableUBO) == 20 * 16, "wrong size");

struct alignas(16) SymbolTilePropsUBO {
    /*  0 */ /*bool*/ int is_text;
    /*  4 */ /*bool*/ int is_halo;
    /*  8 */ float gamma_scale;
    /* 12 */ float pad1;
    /* 16 */
};
static_assert(sizeof(SymbolTilePropsUBO) == 16, "wrong size");

/// Evaluated properties that do not depend on the tile
struct alignas(16) SymbolEvaluatedPropsUBO {
    /*  0 */ float4 text_fill_color;
    /* 16 */ float4 text_halo_color;
    /* 32 */ float text_opacity;
    /* 36 */ float text_halo_width;
    /* 40 */ float text_halo_blur;
    /* 44 */ float pad1;
    /* 48 */ float4 icon_fill_color;
    /* 64 */ float4 icon_halo_color;
    /* 80 */ float icon_opacity;
    /* 84 */ float icon_halo_width;
    /* 88 */ float icon_halo_blur;
    /* 92 */ float pad2;
    /* 96 */
};
static_assert(sizeof(SymbolEvaluatedPropsUBO) == 6 * 16, "wrong size");

#define c_offscreen_degenerate_triangle_location -2.0

)";

template <>
struct ShaderSource<BuiltIn::SymbolIconShader, gfx::Backend::Type::Metal> {
    static constexpr auto name = "SymbolIconShader";
    static constexpr auto vertexMainFunction = "vertexMain";
    static constexpr auto fragmentMainFunction = "fragmentMain";

    static const std::array<AttributeInfo, 1> attributes;
    static const std::array<AttributeInfo, 10> instanceAttributes;
    static const std::array<TextureInfo, 3> textures;

    static constexpr auto prelude = symbolShaderPrelude;
    static constexpr auto source = R"(

struct VertexStage {
    float2 pos [[attribute(0)]];

#if !defined(HAS_UNIFORM_u_sorted_instance)
    ushort sorted_instance [[attribute(1)]];
#endif
};

struct SymbolInstance {
    short2 pos_scale[2];
    short2 offset_tltr[2];
    short2 offset_blbr[2];
    ushort2 texture_rect[2];
    short2 pixeloffset[2];
    ushort2 size_sdf;
    float height_offset; // `symbol-height-offset`, in meters
};

struct DynamicInstance {
    float projected_pos[3];
};

struct OpacityInstance {
    float fade_opacity;
};

struct DataInstance {
#if !defined(HAS_UNIFORM_u_opacity)
    float opacity[2];
#endif
};

struct FragmentStage {
    float4 position [[position, invariant]];
    half2 tex;

#if defined(HAS_UNIFORM_u_opacity)
    // We only need to pass `fade_opacity` separately if opacity is a
    // uniform, otherwise it's multiplied into fragment opacity, below.
    half fade_opacity;
#else
    half opacity;
#endif
};

FragmentStage vertex vertexMain(thread const VertexStage vertx [[stage_in]],
                                device const GlobalPaintParamsUBO& paintParams [[buffer(idGlobalPaintParamsUBO)]],
                                device const uint32_t& uboIndex [[buffer(idGlobalUBOIndex)]],
                                device const SymbolDrawableUBO* drawableVector [[buffer(idSymbolDrawableUBO)]],
                                uint instanceID [[ instance_id ]],
                                device const SymbolInstance* symbolInstances [[buffer(symbolUBOCount + 2)]],
                                device const DynamicInstance* dynamicInstances [[buffer(symbolUBOCount + 3)]],
                                device const OpacityInstance* opacityInstances [[buffer(symbolUBOCount + 4)]],
                                device const DataInstance* dataInstances [[buffer(symbolUBOCount + 5)]],
                                texture2d<float, access::sample> demTexture [[texture(1)]],
                                sampler demSampler [[sampler(1)]],
                                texture2d<float, access::sample> depthTexture [[texture(2)]],
                                sampler depthSampler [[sampler(2)]]) {

#if defined(HAS_UNIFORM_u_sorted_instance)
    const uint instance = instanceID;
#else
    const uint instance = vertx.sorted_instance;
#endif

    device const SymbolDrawableUBO& drawable = drawableVector[uboIndex];
    device const SymbolInstance& symbol = symbolInstances[instance];
    device const DynamicInstance& dynamic = dynamicInstances[instance];
    device const OpacityInstance& opacity = opacityInstances[instance];

    const float2 raw_fade_opacity = unpack_opacity(opacity.fade_opacity);
    const float fade_change = raw_fade_opacity[1] > 0.5 ? paintParams.symbol_fade_change : -paintParams.symbol_fade_change;
    const float fade_opacity = max(0.0, min(1.0, raw_fade_opacity[0] + fade_change));

#if defined(HAS_UNIFORM_u_opacity)
    const half fo = half(fade_opacity);
#else
    device const DataInstance& data = dataInstances[instance];
    const half fo = half(unpack_mix_float(data.opacity, drawable.opacity_t) * fade_opacity);
#endif

    // This will check to see if the opacity is zero and push the triangle offscreen if it is
    // so the GPU will cull the vertex and never send it to the fragment shader
    if (fo == 0.0) {
            return {
                .position     = float4(c_offscreen_degenerate_triangle_location,
                                                   c_offscreen_degenerate_triangle_location,
                                                   c_offscreen_degenerate_triangle_location, 1.0),
            };
        }

    const float2 a_pos = float2(symbol.pos_scale[0]);
    const float2 a_offset = float2(select(symbol.offset_tltr[uint(vertx.pos.x)], symbol.offset_blbr[uint(vertx.pos.x)], uint(vertx.pos.y)));

    const float2 a_tex = float2(symbol.texture_rect[0]) + vertx.pos * float2(symbol.texture_rect[1]);
    const float2 a_size = float2(symbol.size_sdf);

    const float a_size_min = floor(a_size[0] * 0.5);
    const float2 a_pxoffset = float2(symbol.pixeloffset[0]) + vertx.pos * float2(symbol.pixeloffset[1] - symbol.pixeloffset[0]);
    const float2 a_minFontScale = float2(symbol.pos_scale[1]) / 256.0;

    const float segment_angle = -dynamic.projected_pos[2];

    float size;
    if (!drawable.is_size_zoom_constant && !drawable.is_size_feature_constant) {
        size = mix(a_size_min, a_size[1], drawable.size_t) / 128.0;
    } else if (drawable.is_size_zoom_constant && !drawable.is_size_feature_constant) {
        size = a_size_min / 128.0;
    } else {
        size = drawable.size;
    }

    const float ele = get_elevation(
        a_pos, demTexture, demSampler, drawable.dem_coords, drawable.dem_unpack, drawable.dem_dim, drawable.dem_exaggeration, drawable.dem_enabled) +
        symbol.height_offset;
    const float4 projectedPoint = drawable.matrix * float4(a_pos, ele, 1);
    const float camera_to_anchor_distance = projectedPoint.w;
    // See comments in symbol_sdf.vertex
    const float distance_ratio = drawable.pitch_with_map ?
        camera_to_anchor_distance / paintParams.camera_to_center_distance :
        paintParams.camera_to_center_distance / camera_to_anchor_distance;
    const float perspective_ratio = clamp(
            0.5 + 0.5 * distance_ratio,
            0.0, // Prevents oversized near-field symbols in pitched/overzoomed tiles
            4.0);

    if (!drawable.is_offset) {
        size *= perspective_ratio;
    }

    const float fontScale = drawable.is_text_prop ? size / 24.0 : size;

    float symbol_rotation = 0.0;
    if (drawable.rotate_symbol) {
        // See comments in symbol_sdf.vertex
        const float4 offsetProjectedPoint = drawable.matrix * float4(a_pos + float2(1, 0), ele, 1);

        const float2 a = projectedPoint.xy / projectedPoint.w;
        const float2 b = offsetProjectedPoint.xy / offsetProjectedPoint.w;
        symbol_rotation = atan2((b.y - a.y) / paintParams.aspect_ratio, b.x - a.x);
    }

    const float angle_sin = sin(segment_angle + symbol_rotation);
    const float angle_cos = cos(segment_angle + symbol_rotation);
    const float2x2 rotation_matrix = float2x2(angle_cos, -1.0 * angle_sin, angle_sin, angle_cos);

    const float4 projected_pos = drawable.label_plane_matrix * float4(dynamic.projected_pos[0], dynamic.projected_pos[1], ele, 1.0);
    const float z = float(drawable.pitch_with_map) * projected_pos.z / projected_pos.w;
    const float2 pos0 = projected_pos.xy / projected_pos.w;
    const float2 posOffset = a_offset * max(a_minFontScale, fontScale) / 32.0 + a_pxoffset / 16.0;
    const float4 position = drawable.coord_matrix * float4(pos0 + rotation_matrix * posOffset, z, 1.0);
    // Fade out symbols hidden behind the terrain (see calculate_visibility)
    // and symbols over ground the distance haze has taken (see haze_visibility)
    const half vis = half(calculate_visibility(projectedPoint, depthTexture, depthSampler, drawable.depth_enabled, paintParams.units_to_pixels.y) *
                          haze_visibility(projectedPoint.w, drawable.haze_alpha, drawable.haze_ramp));

    return {
        .position     = position,
        .tex          = half2(a_tex / drawable.texsize),
#if defined(HAS_UNIFORM_u_opacity)
        .fade_opacity = fo * vis,
#else
        .opacity      = fo * vis,
#endif
    };
}

half4 fragment fragmentMain(FragmentStage in [[stage_in]],
                            device const uint32_t& uboIndex [[buffer(idGlobalUBOIndex)]],
                            device const SymbolTilePropsUBO* tilePropsVector [[buffer(idSymbolTilePropsUBO)]],
                            device const SymbolEvaluatedPropsUBO& props [[buffer(idSymbolEvaluatedPropsUBO)]],
                            texture2d<float, access::sample> image [[texture(0)]],
                            sampler image_sampler [[sampler(0)]]) {
#if defined(OVERDRAW_INSPECTOR)
    return half4(1.0);
#endif

#if defined(HAS_UNIFORM_u_opacity)
    device const SymbolTilePropsUBO& tileProps = tilePropsVector[uboIndex];
    const float opacity = (tileProps.is_text ? props.text_opacity : props.icon_opacity) * in.fade_opacity;
#else
    const float opacity = in.opacity; // fade_opacity is baked in for this case
#endif

    return half4(image.sample(image_sampler, float2(in.tex)) * opacity);
}
)";
};

template <>
struct ShaderSource<BuiltIn::SymbolSDFShader, gfx::Backend::Type::Metal> {
    static constexpr auto name = "SymbolSDFShader";
    static constexpr auto vertexMainFunction = "vertexMain";
    static constexpr auto fragmentMainFunction = "fragmentMain";

    static const std::array<AttributeInfo, 1> attributes;
    static const std::array<AttributeInfo, 14> instanceAttributes;
    static const std::array<TextureInfo, 3> textures;

    static constexpr auto prelude = symbolShaderPrelude;
    static constexpr auto source = R"(

struct VertexStage {
    float2 pos [[attribute(0)]];

#if !defined(HAS_UNIFORM_u_sorted_instance)
    ushort sorted_instance [[attribute(1)]];
#endif
};

struct SymbolInstance {
    short2 pos_scale[2];
    short2 offset_tltr[2];
    short2 offset_blbr[2];
    ushort2 texture_rect[2];
    short2 pixeloffset[2];
    ushort2 size_sdf;
    float height_offset; // `symbol-height-offset`, in meters
};

struct DynamicInstance {
    float projected_pos[3];
};

struct OpacityInstance {
    float fade_opacity;
};

struct DataInstance {
#if !defined(HAS_UNIFORM_u_opacity)
    float opacity[2];
#endif
#if !defined(HAS_UNIFORM_u_fill_color)
    float fill_color[4];
#endif
#if !defined(HAS_UNIFORM_u_halo_color)
    float halo_color[4];
#endif
#if !defined(HAS_UNIFORM_u_halo_width)
    float halo_width[2];
#endif
#if !defined(HAS_UNIFORM_u_halo_blur)
    float halo_blur[2];
#endif
};

struct FragmentStage {
    float4 position [[position, invariant]];

#if !defined(HAS_UNIFORM_u_fill_color)
    half4 fill_color;
#endif
#if !defined(HAS_UNIFORM_u_halo_color)
    half4 halo_color;
#endif

    half2 tex;
    half gamma_scale;
    half fontScale;
    half fade_opacity;

#if !defined(HAS_UNIFORM_u_opacity)
    half opacity;
#endif
#if !defined(HAS_UNIFORM_u_halo_width)
    half halo_width;
#endif
#if !defined(HAS_UNIFORM_u_halo_blur)
    half halo_blur;
#endif
};

FragmentStage vertex vertexMain(thread const VertexStage vertx [[stage_in]],
                                device const GlobalPaintParamsUBO& paintParams [[buffer(idGlobalPaintParamsUBO)]],
                                device const uint32_t& uboIndex [[buffer(idGlobalUBOIndex)]],
                                device const SymbolDrawableUBO* drawableVector [[buffer(idSymbolDrawableUBO)]],
                                uint instanceID [[ instance_id ]],
                                device const SymbolInstance* symbolInstances [[buffer(symbolUBOCount + 2)]],
                                device const DynamicInstance* dynamicInstances [[buffer(symbolUBOCount + 3)]],
                                device const OpacityInstance* opacityInstances [[buffer(symbolUBOCount + 4)]],
                                device const DataInstance* dataInstances [[buffer(symbolUBOCount + 5)]],
                                texture2d<float, access::sample> demTexture [[texture(1)]],
                                sampler demSampler [[sampler(1)]],
                                texture2d<float, access::sample> depthTexture [[texture(2)]],
                                sampler depthSampler [[sampler(2)]]) {

#if defined(HAS_UNIFORM_u_sorted_instance)
    const uint instance = instanceID;
#else
    const uint instance = vertx.sorted_instance;
#endif

    device const SymbolDrawableUBO& drawable = drawableVector[uboIndex];
    device const SymbolInstance& symbol = symbolInstances[instance];
    device const DynamicInstance& dynamic = dynamicInstances[instance];
    device const OpacityInstance& opacity = opacityInstances[instance];
    device const DataInstance& data = dataInstances[instance];

    const float2 fade_opacity = unpack_opacity(opacity.fade_opacity);
    const float fade_change = (fade_opacity[1] > 0.5) ? paintParams.symbol_fade_change : -paintParams.symbol_fade_change;
    const half fo = half(max(0.0, min(1.0, fade_opacity[0] + fade_change)));

    // This will check to see if the opacity is zero and push the triangle offscreen if it is
    // so the GPU will cull the vertex and never send it to the fragment shader
    if (fo == 0.0) {
        return {
            .position     = float4(c_offscreen_degenerate_triangle_location,
                                               c_offscreen_degenerate_triangle_location,
                                               c_offscreen_degenerate_triangle_location, 1.0),
        };
    }

    const float2 a_pos = float2(symbol.pos_scale[0]);
    const float2 a_offset = float2(select(symbol.offset_tltr[uint(vertx.pos.x)], symbol.offset_blbr[uint(vertx.pos.x)], uint(vertx.pos.y)));

    const float2 a_tex = float2(symbol.texture_rect[0]) + vertx.pos * float2(symbol.texture_rect[1]);
    const float2 a_size = float2(symbol.size_sdf);

    const float a_size_min = floor(a_size[0] * 0.5);
    const float2 a_pxoffset = float2(symbol.pixeloffset[0]) + vertx.pos * float2(symbol.pixeloffset[1] - symbol.pixeloffset[0]);

    const float segment_angle = -dynamic.projected_pos[2];

    float size;
    if (!drawable.is_size_zoom_constant && !drawable.is_size_feature_constant) {
        size = mix(a_size_min, a_size[1], drawable.size_t) / 128.0;
    } else if (drawable.is_size_zoom_constant && !drawable.is_size_feature_constant) {
        size = a_size_min / 128.0;
    } else {
        size = drawable.size;
    }

    const float ele = get_elevation(
        a_pos, demTexture, demSampler, drawable.dem_coords, drawable.dem_unpack, drawable.dem_dim, drawable.dem_exaggeration, drawable.dem_enabled) +
        symbol.height_offset;
    const float4 projectedPoint = drawable.matrix * float4(a_pos, ele, 1);
    const float camera_to_anchor_distance = projectedPoint.w;
    // If the label is pitched with the map, layout is done in pitched space,
    // which makes labels in the distance smaller relative to viewport space.
    // We counteract part of that effect by multiplying by the perspective ratio.
    // If the label isn't pitched with the map, we do layout in viewport space,
    // which makes labels in the distance larger relative to the features around
    // them. We counteract part of that effect by dividing by the perspective ratio.
    const float distance_ratio = drawable.pitch_with_map ?
        camera_to_anchor_distance / paintParams.camera_to_center_distance :
        paintParams.camera_to_center_distance / camera_to_anchor_distance;
    const float perspective_ratio = clamp(
        0.5 + 0.5 * distance_ratio,
        0.0, // Prevents oversized near-field symbols in pitched/overzoomed tiles
        4.0);

    if (!drawable.is_offset) {
        size *= perspective_ratio;
    }

    const float fontScale = drawable.is_text_prop ? size / 24.0 : size;

    float symbol_rotation = 0.0;
    if (drawable.rotate_symbol) {
        // Point labels with 'rotation-alignment: map' are horizontal with respect to tile units
        // To figure out that angle in projected space, we draw a short horizontal line in tile
        // space, project it, and measure its angle in projected space.
        const float4 offsetProjectedPoint = drawable.matrix * float4(a_pos + float2(1, 0), ele, 1);

        const float2 a = projectedPoint.xy / projectedPoint.w;
        const float2 b = offsetProjectedPoint.xy / offsetProjectedPoint.w;

        symbol_rotation = atan2((b.y - a.y) / paintParams.aspect_ratio, b.x - a.x);
    }

    const float angle_sin = sin(segment_angle + symbol_rotation);
    const float angle_cos = cos(segment_angle + symbol_rotation);
    const auto rotation_matrix = float2x2(angle_cos, -1.0 * angle_sin, angle_sin, angle_cos);
    const float4 projected_pos = drawable.label_plane_matrix * float4(dynamic.projected_pos[0], dynamic.projected_pos[1], ele, 1.0);
    const float z = float(drawable.pitch_with_map) * projected_pos.z / projected_pos.w;
    const float2 pos_rot = a_offset / 32.0 * fontScale + a_pxoffset;
    const float2 pos0 = projected_pos.xy / projected_pos.w + rotation_matrix * pos_rot;
    const float4 position = drawable.coord_matrix * float4(pos0, z, 1.0);
    // Fade out symbols hidden behind the terrain (see calculate_visibility)
    // and symbols over ground the distance haze has taken (see haze_visibility)
    const half vis = half(calculate_visibility(projectedPoint, depthTexture, depthSampler, drawable.depth_enabled, paintParams.units_to_pixels.y) *
                          haze_visibility(projectedPoint.w, drawable.haze_alpha, drawable.haze_ramp));

    return {
        .position     = position,
#if !defined(HAS_UNIFORM_u_fill_color)
        .fill_color   = half4(unpack_mix_color(data.fill_color, drawable.fill_color_t)),
#endif
#if !defined(HAS_UNIFORM_u_halo_color)
        .halo_color   = half4(unpack_mix_color(data.halo_color, drawable.halo_color_t)),
#endif
#if !defined(HAS_UNIFORM_u_halo_width)
        .halo_width   = half(unpack_mix_float(data.halo_width, drawable.halo_width_t)),
#endif
#if !defined(HAS_UNIFORM_u_halo_blur)
        .halo_blur    = half(unpack_mix_float(data.halo_blur, drawable.halo_blur_t)),
#endif
#if !defined(HAS_UNIFORM_u_opacity)
        .opacity      = half(unpack_mix_float(data.opacity, drawable.opacity_t)),
#endif
        .tex          = half2(a_tex / drawable.texsize),
        .gamma_scale  = half(position.w),
        .fontScale    = half(fontScale),
        .fade_opacity = fo * vis,
    };
}

half4 fragment fragmentMain(FragmentStage in [[stage_in]],
                            device const uint32_t& uboIndex [[buffer(idGlobalUBOIndex)]],
                            device const SymbolTilePropsUBO* tilePropsVector [[buffer(idSymbolTilePropsUBO)]],
                            device const SymbolEvaluatedPropsUBO& props [[buffer(idSymbolEvaluatedPropsUBO)]],
                            texture2d<float, access::sample> image [[texture(0)]],
                            sampler image_sampler [[sampler(0)]]) {
#if defined(OVERDRAW_INSPECTOR)
    return half4(1.0);
#endif

    device const SymbolTilePropsUBO& tileProps = tilePropsVector[uboIndex];

#if defined(HAS_UNIFORM_u_fill_color)
    const half4 fill_color = half4(tileProps.is_text ? props.text_fill_color : props.icon_fill_color);
#else
    const half4 fill_color = in.fill_color;
#endif
#if defined(HAS_UNIFORM_u_halo_color)
    const half4 halo_color = half4(tileProps.is_text ? props.text_halo_color : props.icon_halo_color);
#else
    const half4 halo_color = in.halo_color;
#endif
#if defined(HAS_UNIFORM_u_opacity)
    const float opacity = tileProps.is_text ? props.text_opacity : props.icon_opacity;
#else
    const float opacity = in.opacity;
#endif
#if defined(HAS_UNIFORM_u_halo_width)
    const float halo_width = tileProps.is_text ? props.text_halo_width : props.icon_halo_width;
#else
    const float halo_width = in.halo_width;
#endif
#if defined(HAS_UNIFORM_u_halo_blur)
    const float halo_blur = tileProps.is_text ? props.text_halo_blur : props.icon_halo_blur;
#else
    const float halo_blur = in.halo_blur;
#endif

    const float EDGE_GAMMA = 0.105 / DEVICE_PIXEL_RATIO;
    const float fontGamma = in.fontScale * tileProps.gamma_scale;
    const float fillGamma = EDGE_GAMMA / fontGamma;
    const float haloGamma = (halo_blur * 1.19 / SDF_PX + EDGE_GAMMA) / fontGamma;
    const float gamma = tileProps.is_halo ? haloGamma : fillGamma;
    const float gammaScaled = gamma * in.gamma_scale;
    const half4 color = tileProps.is_halo ? halo_color : fill_color;
    const float fillInnerEdge = (256.0 - 64.0) / 256.0;
    const float haloInnerEdge = fillInnerEdge + haloGamma * tileProps.gamma_scale;
    const float innerEdge = tileProps.is_halo ? haloInnerEdge : fillInnerEdge;
    const float dist = image.sample(image_sampler, float2(in.tex)).a;

    float alpha = smoothstep(innerEdge - gammaScaled, innerEdge + gammaScaled, dist);
    if (tileProps.is_halo) {
        // When drawing halos, if the fill is translucent we want the inside of the halo to be translucent as well
        const float haloEdge = (6.0 - halo_width / in.fontScale) / SDF_PX;
        alpha = min(smoothstep(haloEdge - gammaScaled, haloEdge + gammaScaled, dist), 1.0 - alpha);
    }

    return half4(color * (alpha * opacity * in.fade_opacity));
}
)";
};

template <>
struct ShaderSource<BuiltIn::SymbolTextAndIconShader, gfx::Backend::Type::Metal> {
    static constexpr auto name = "SymbolTextAndIconShader";
    static constexpr auto vertexMainFunction = "vertexMain";
    static constexpr auto fragmentMainFunction = "fragmentMain";

    static const std::array<AttributeInfo, 1> attributes;
    static const std::array<AttributeInfo, 14> instanceAttributes;
    static const std::array<TextureInfo, 4> textures;

    static constexpr auto prelude = symbolShaderPrelude;
    static constexpr auto source = R"(

#define SDF 1.0
#define ICON 0.0

struct VertexStage {
    float2 pos [[attribute(0)]];

#if !defined(HAS_UNIFORM_u_sorted_instance)
    ushort sorted_instance [[attribute(1)]];
#endif
};

struct SymbolInstance {
    short2 pos_scale[2];
    short2 offset_tltr[2];
    short2 offset_blbr[2];
    ushort2 texture_rect[2];
    short2 pixeloffset[2];
    ushort2 size_sdf;
    float height_offset; // `symbol-height-offset`, in meters
};

struct DynamicInstance {
    float projected_pos[3];
};

struct OpacityInstance {
    float fade_opacity;
};

struct DataInstance {
#if !defined(HAS_UNIFORM_u_opacity)
    float opacity[2];
#endif
#if !defined(HAS_UNIFORM_u_fill_color)
    float fill_color[4];
#endif
#if !defined(HAS_UNIFORM_u_halo_color)
    float halo_color[4];
#endif
#if !defined(HAS_UNIFORM_u_halo_width)
    float halo_width[2];
#endif
#if !defined(HAS_UNIFORM_u_halo_blur)
    float halo_blur[2];
#endif
};

struct FragmentStage {
    float4 position [[position, invariant]];

#if !defined(HAS_UNIFORM_u_fill_color)
    half4 fill_color;
#endif
#if !defined(HAS_UNIFORM_u_halo_color)
    half4 halo_color;
#endif

    half2 tex;

#if !defined(HAS_UNIFORM_u_opacity)
    half opacity;
#endif
#if !defined(HAS_UNIFORM_u_halo_width)
    half halo_width;
#endif
#if !defined(HAS_UNIFORM_u_halo_blur)
    half halo_blur;
#endif

    half gamma_scale;
    half fontScale;
    half fade_opacity;
    bool is_icon;
};

FragmentStage vertex vertexMain(thread const VertexStage vertx [[stage_in]],
                                device const GlobalPaintParamsUBO& paintParams [[buffer(idGlobalPaintParamsUBO)]],
                                device const uint32_t& uboIndex [[buffer(idGlobalUBOIndex)]],
                                device const SymbolDrawableUBO* drawableVector [[buffer(idSymbolDrawableUBO)]],
                                uint instanceID [[ instance_id ]],
                                device const SymbolInstance* symbolInstances [[buffer(symbolUBOCount + 2)]],
                                device const DynamicInstance* dynamicInstances [[buffer(symbolUBOCount + 3)]],
                                device const OpacityInstance* opacityInstances [[buffer(symbolUBOCount + 4)]],
                                device const DataInstance* dataInstances [[buffer(symbolUBOCount + 5)]],
                                texture2d<float, access::sample> demTexture [[texture(1)]],
                                sampler demSampler [[sampler(1)]],
                                texture2d<float, access::sample> depthTexture [[texture(2)]],
                                sampler depthSampler [[sampler(2)]]) {

#if defined(HAS_UNIFORM_u_sorted_instance)
    const uint instance = instanceID;
#else
    const uint instance = vertx.sorted_instance;
#endif

    device const SymbolDrawableUBO& drawable = drawableVector[uboIndex];
    device const SymbolInstance& symbol = symbolInstances[instance];
    device const DynamicInstance& dynamic = dynamicInstances[instance];
    device const OpacityInstance& opacity = opacityInstances[instance];
    device const DataInstance& data = dataInstances[instance];

    const float2 fade_opacity = unpack_opacity(opacity.fade_opacity);
    const float fade_change = (fade_opacity[1] > 0.5) ? paintParams.symbol_fade_change : -paintParams.symbol_fade_change;
    const half fo = half(max(0.0, min(1.0, fade_opacity[0] + fade_change)));

    // This will check to see if the opacity is zero and push the triangle offscreen if it is
    // so the GPU will cull the vertex and never send it to the fragment shader
    if (fo == 0.0) {
        return {
            .position     = float4(c_offscreen_degenerate_triangle_location,
                                                c_offscreen_degenerate_triangle_location,
                                                c_offscreen_degenerate_triangle_location, 1.0),
        };
    }

    const float2 a_pos = float2(symbol.pos_scale[0]);
    const float2 a_offset = float2(select(symbol.offset_tltr[uint(vertx.pos.x)], symbol.offset_blbr[uint(vertx.pos.x)], uint(vertx.pos.y)));

    const float2 a_tex = float2(symbol.texture_rect[0]) + vertx.pos * float2(symbol.texture_rect[1]);
    const float2 a_size = float2(symbol.size_sdf);

    const float a_size_min = floor(a_size[0] * 0.5);
    const float is_sdf = a_size[0] - 2.0 * a_size_min;

    const float segment_angle = -dynamic.projected_pos[2];

    float size;
    if (!drawable.is_size_zoom_constant && !drawable.is_size_feature_constant) {
        size = mix(a_size_min, a_size[1], drawable.size_t) / 128.0;
    } else if (drawable.is_size_zoom_constant && !drawable.is_size_feature_constant) {
        size = a_size_min / 128.0;
    } else {
        size = drawable.size;
    }

    const float ele = get_elevation(
        a_pos, demTexture, demSampler, drawable.dem_coords, drawable.dem_unpack, drawable.dem_dim, drawable.dem_exaggeration, drawable.dem_enabled) +
        symbol.height_offset;
    const float4 projectedPoint = drawable.matrix * float4(a_pos, ele, 1);
    const float camera_to_anchor_distance = projectedPoint.w;
    // If the label is pitched with the map, layout is done in pitched space,
    // which makes labels in the distance smaller relative to viewport space.
    // We counteract part of that effect by multiplying by the perspective ratio.
    // If the label isn't pitched with the map, we do layout in viewport space,
    // which makes labels in the distance larger relative to the features around
    // them. We counteract part of that effect by dividing by the perspective ratio.
    const float distance_ratio = drawable.pitch_with_map ?
        camera_to_anchor_distance / paintParams.camera_to_center_distance :
        paintParams.camera_to_center_distance / camera_to_anchor_distance;
    const float perspective_ratio = clamp(
        0.5 + 0.5 * distance_ratio,
        0.0, // Prevents oversized near-field symbols in pitched/overzoomed tiles
        4.0);

    if (!drawable.is_offset) {
        size *= perspective_ratio;
    }

    const float fontScale = size / 24.0;

    float symbol_rotation = 0.0;
    if (drawable.rotate_symbol) {
        // Point labels with 'rotation-alignment: map' are horizontal with respect to tile units
        // To figure out that angle in projected space, we draw a short horizontal line in tile
        // space, project it, and measure its angle in projected space.
        const float4 offsetProjectedPoint = drawable.matrix * float4(a_pos + float2(1, 0), ele, 1);

        const float2 a = projectedPoint.xy / projectedPoint.w;
        const float2 b = offsetProjectedPoint.xy / offsetProjectedPoint.w;

        symbol_rotation = atan2((b.y - a.y) / paintParams.aspect_ratio, b.x - a.x);
    }

    const float angle_sin = sin(segment_angle + symbol_rotation);
    const float angle_cos = cos(segment_angle + symbol_rotation);
    const float2x2 rotation_matrix = float2x2(angle_cos, -1.0 * angle_sin, angle_sin, angle_cos);

    const float4 projected_pos = drawable.label_plane_matrix * float4(dynamic.projected_pos[0], dynamic.projected_pos[1], ele, 1.0);
    const float z = float(drawable.pitch_with_map) * projected_pos.z / projected_pos.w;
    const float2 pos_rot = a_offset / 32.0 * fontScale;
    const float2 pos0 = projected_pos.xy / projected_pos.w + rotation_matrix * pos_rot;
    const float4 position = drawable.coord_matrix * float4(pos0, z, 1.0);
    const float gamma_scale = position.w;
    const bool is_icon = (is_sdf == ICON);
    // Fade out symbols hidden behind the terrain (see calculate_visibility)
    // and symbols over ground the distance haze has taken (see haze_visibility)
    const half vis = half(calculate_visibility(projectedPoint, depthTexture, depthSampler, drawable.depth_enabled, paintParams.units_to_pixels.y) *
                          haze_visibility(projectedPoint.w, drawable.haze_alpha, drawable.haze_ramp));

    return {
        .position     = position,
        .tex          = half2(a_tex / (is_icon ? drawable.texsize_icon : drawable.texsize)),
        .gamma_scale  = half(gamma_scale),
        .fontScale    = half(fontScale),
        .fade_opacity = fo * vis,
        .is_icon      = is_icon,

#if !defined(HAS_UNIFORM_u_fill_color)
        .fill_color = half(unpack_mix_color(data.fill_color, drawable.fill_color_t));
#endif
#if !defined(HAS_UNIFORM_u_halo_color)
        .halo_color = half(unpack_mix_color(data.halo_color, drawable.halo_color_t));
#endif
#if !defined(HAS_UNIFORM_u_opacity)
        .opacity    = half(unpack_mix_float(data.opacity, drawable.opacity_t));
#endif
#if !defined(HAS_UNIFORM_u_halo_width)
        .halo_width = half(unpack_mix_float(data.halo_width, drawable.halo_width_t));
#endif
#if !defined(HAS_UNIFORM_u_halo_blur)
        .halo_blur  = half(unpack_mix_float(data.halo_blur, drawable.halo_blur_t));
#endif
    };
}

half4 fragment fragmentMain(FragmentStage in [[stage_in]],
                            device const uint32_t& uboIndex [[buffer(idGlobalUBOIndex)]],
                            device const SymbolTilePropsUBO* tilePropsVector [[buffer(idSymbolTilePropsUBO)]],
                            device const SymbolEvaluatedPropsUBO& props [[buffer(idSymbolEvaluatedPropsUBO)]],
                            texture2d<float, access::sample> glyph_image [[texture(0)]],
                            texture2d<float, access::sample> icon_image [[texture(1)]],
                            sampler glyph_sampler [[sampler(0)]],
                            sampler icon_sampler [[sampler(1)]]) {
#if defined(OVERDRAW_INSPECTOR)
    return half4(1.0);
#endif

    device const SymbolTilePropsUBO& tileProps = tilePropsVector[uboIndex];

#if defined(HAS_UNIFORM_u_fill_color)
    const half4 fill_color = half4(tileProps.is_text ? props.text_fill_color : props.icon_fill_color);
#else
    const half4 fill_color = in.fill_color;
#endif
#if defined(HAS_UNIFORM_u_halo_color)
    const half4 halo_color = half4(tileProps.is_text ? props.text_halo_color : props.icon_halo_color);
#else
    const half4 halo_color = in.halo_color;
#endif
#if defined(HAS_UNIFORM_u_opacity)
    const half opacity = half(tileProps.is_text ? props.text_opacity : props.icon_opacity);
#else
    const half opacity = in.opacity;
#endif
#if defined(HAS_UNIFORM_u_halo_width)
    const half halo_width = half(tileProps.is_text ? props.text_halo_width : props.icon_halo_width);
#else
    const half halo_width = in.halo_width;
#endif
#if defined(HAS_UNIFORM_u_halo_blur)
    const half halo_blur = half(tileProps.is_text ? props.text_halo_blur : props.icon_halo_blur);
#else
    const half halo_blur = in.halo_blur;
#endif

    if (in.is_icon) {
        const float alpha = opacity * in.fade_opacity;
        return half4(icon_image.sample(icon_sampler, float2(in.tex)) * alpha);
    }

    const float EDGE_GAMMA = 0.105 / DEVICE_PIXEL_RATIO;
    const float fontGamma = in.fontScale * tileProps.gamma_scale;
    const float fillGamma = EDGE_GAMMA / fontGamma;
    const float haloGamma = (halo_blur * 1.19 / SDF_PX + EDGE_GAMMA) / fontGamma;
    const float gamma = tileProps.is_halo ? haloGamma : fillGamma;
    const float gammaScaled = gamma * in.gamma_scale;
    const half4 color = tileProps.is_halo ? halo_color : fill_color;
    const float fillInnerEdge = (256.0 - 64.0) / 256.0;
    const float haloInnerEdge = fillInnerEdge + haloGamma * tileProps.gamma_scale;
    const float innerEdge = tileProps.is_halo ? haloInnerEdge : fillInnerEdge;
    const float dist = glyph_image.sample(glyph_sampler, float2(in.tex)).a;

    float alpha = smoothstep(innerEdge - gammaScaled, innerEdge + gammaScaled, dist);
    if (tileProps.is_halo) {
        // When drawing halos, if the fill is translucent we want the inside of the halo to be translucent as well
        const float haloEdge = (6.0 - halo_width / in.fontScale) / SDF_PX;
        alpha = min(smoothstep(haloEdge - gammaScaled, haloEdge + gammaScaled, dist), 1.0 - alpha);
    }

    return half4(color * (alpha * opacity * in.fade_opacity));
}
)";
};

} // namespace shaders
} // namespace mln
