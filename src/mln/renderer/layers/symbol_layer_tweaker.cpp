#include <mln/renderer/layers/symbol_layer_tweaker.hpp>

#include <mln/gfx/context.hpp>
#include <mln/gfx/drawable.hpp>
#include <mln/gfx/renderable.hpp>
#include <mln/gfx/renderer_backend.hpp>
#include <mln/gfx/symbol_drawable_data.hpp>
#include <mln/layout/symbol_projection.hpp>
#include <mln/renderer/buckets/symbol_bucket.hpp>
#include <mln/renderer/layer_group.hpp>
#include <mln/renderer/layers/render_symbol_layer.hpp>
#include <mln/renderer/paint_parameters.hpp>
#include <mln/renderer/paint_property_binder.hpp>
#include <mln/renderer/render_terrain.hpp>
#include <mln/renderer/render_tree.hpp>
#include <mln/shaders/shader_program_base.hpp>
#include <mln/shaders/symbol_layer_ubo.hpp>
#include <mln/style/layers/symbol_layer_properties.hpp>
#include <mln/util/convert.hpp>
#include <mln/util/std.hpp>

#if MLN_RENDER_BACKEND_METAL
#include <mln/shaders/mtl/symbol.hpp>
#endif // MLN_RENDER_BACKEND_METAL

namespace mln {

using namespace style;
using namespace shaders;

namespace {

Size getTexSize(const gfx::Drawable& drawable, const size_t texId) {
    if (const auto& tex = drawable.getTexture(texId)) {
        return tex->getSize();
    }
    return {0, 0};
}

std::array<float, 2> toArray(const Size& s) {
    return util::cast<float>(std::array<uint32_t, 2>{s.width, s.height});
}

template <typename TText, typename TIcon>
const auto& getProperty(const SymbolBucket::PaintProperties& paintProps, bool isText) {
    return isText ? paintProps.textBinders.get<TText>() : paintProps.iconBinders.get<TIcon>();
}

template <typename TText, typename TIcon, std::size_t N>
auto getInterpFactor(const SymbolBucket::PaintProperties& paintProps, bool isText, float currentZoom) {
    return std::get<N>(getProperty<TText, TIcon>(paintProps, isText)->interpolationFactor(currentZoom));
}

} // namespace

void SymbolLayerTweaker::execute(LayerGroupBase& layerGroup, const PaintParameters& parameters) {
    if (layerGroup.empty()) {
        return;
    }

    auto& context = parameters.context;
    const auto& state = parameters.state;
    const auto& symbolLayerProperties = static_cast<const SymbolLayerProperties&>(*evaluatedProperties);
    const auto& evaluated = symbolLayerProperties.evaluated;

#if !defined(NDEBUG)
    const auto label = layerGroup.getName() + "-update-uniforms";
    const auto debugGroup = parameters.encoder->createDebugGroup(label.c_str());
#endif

    const auto zoom = static_cast<float>(state.getZoom());

    if (!evaluatedPropsUniformBuffer || propertiesUpdated) {
        const SymbolEvaluatedPropsUBO propsUBO = {.text_fill_color = constOrDefault<TextColor>(evaluated),
                                                  .text_halo_color = constOrDefault<TextHaloColor>(evaluated),
                                                  .text_opacity = constOrDefault<TextOpacity>(evaluated),
                                                  .text_halo_width = constOrDefault<TextHaloWidth>(evaluated),
                                                  .text_halo_blur = constOrDefault<TextHaloBlur>(evaluated),
                                                  .pad1 = 0,

                                                  .icon_fill_color = constOrDefault<IconColor>(evaluated),
                                                  .icon_halo_color = constOrDefault<IconHaloColor>(evaluated),
                                                  .icon_opacity = constOrDefault<IconOpacity>(evaluated),
                                                  .icon_halo_width = constOrDefault<IconHaloWidth>(evaluated),
                                                  .icon_halo_blur = constOrDefault<IconHaloBlur>(evaluated),
                                                  .pad2 = 0};
        context.emplaceOrUpdateUniformBuffer(evaluatedPropsUniformBuffer, &propsUBO);
        propertiesUpdated = false;
    }
    auto& layerUniforms = layerGroup.mutableUniformBuffers();
    layerUniforms.set(idSymbolEvaluatedPropsUBO, evaluatedPropsUniformBuffer);

#if MLN_UBO_CONSOLIDATION
    int i = 0;
    std::vector<SymbolDrawableUBO> drawableUBOVector(layerGroup.getDrawableCount());
    std::vector<SymbolTilePropsUBO> tilePropsUBOVector(layerGroup.getDrawableCount());
#endif

    const auto camDist = state.getCameraToCenterDistance();
    // The terrain's distance haze in this view, for symbols over ground it has taken.
    const RenderTerrain::Haze haze = parameters.terrain && parameters.terrain->isEnabled()
                                         ? parameters.terrain->getHaze(state)
                                         : RenderTerrain::Haze{};
    const auto screenSpaceProp = symbolLayerProperties.layerImpl().layout.get<SymbolScreenSpace>();
    const auto isScreenSpace = screenSpaceProp.isConstant() ? screenSpaceProp.asConstant()
                                                            : SymbolScreenSpace::defaultValue();

    visitLayerGroupDrawables(layerGroup, [&](gfx::Drawable& drawable) {
        if (!drawable.getTileID() || !drawable.getData()) {
            return;
        }

        const auto tileID = drawable.getTileID()->toUnwrapped();
        const auto& symbolData = static_cast<gfx::SymbolDrawableData&>(*drawable.getData());
        const auto isText = (symbolData.symbolType == SymbolType::Text);

        const auto* textBinders = isText ? static_cast<SymbolTextBinders*>(drawable.getBinders()) : nullptr;
        const auto* iconBinders = isText ? nullptr : static_cast<SymbolIconBinders*>(drawable.getBinders());

        const auto bucket = std::static_pointer_cast<SymbolBucket>(drawable.getBucket());
        const auto* tile = drawable.getRenderTile();
        if (!bucket || !tile || (!textBinders && !iconBinders)) {
            assert(false);
            return;
        }

        const auto& paintProperties = bucket->paintProperties.at(id);

        // from RenderTile::translatedMatrix
        const auto translate = isText ? evaluated.get<style::TextTranslate>() : evaluated.get<style::IconTranslate>();

        mat4 matrix;

        if (isScreenSpace) {
            matrix::ortho(matrix, 0, util::EXTENT, -util::EXTENT, 0, 0, 1);
            matrix::translate(matrix, matrix, 0, -util::EXTENT, 0);
            matrix::translate(matrix, matrix, translate[0], translate[1], 0);
        } else {
            constexpr bool nearClipped = false;
            constexpr bool inViewportPixelUnits = false;
            const auto anchor = isText ? evaluated.get<style::TextTranslateAnchor>()
                                       : evaluated.get<style::IconTranslateAnchor>();
            matrix = getTileMatrix(
                tileID, parameters, translate, anchor, nearClipped, inViewportPixelUnits, drawable, false, false);
            matrix = bucket->elevatedMatrix(matrix);
        }

        // from symbol_program, makeValues
        const auto currentZoom = static_cast<float>(parameters.state.getZoom());
        const float pixelsToTileUnits = tileID.pixelsToTileUnits(1.f, currentZoom);
        const bool pitchWithMap = symbolData.pitchAlignment == style::AlignmentType::Map;
        const bool rotateWithMap = symbolData.rotationAlignment == style::AlignmentType::Map;
        const bool alongLine = symbolData.placement != SymbolPlacementType::Point &&
                               symbolData.rotationAlignment == AlignmentType::Map;
        const bool hasVariablePlacement = symbolData.bucketVariablePlacement &&
                                          (isText || symbolData.textFit != IconTextFitType::None);
        const mat4 labelPlaneMatrix = (alongLine || hasVariablePlacement)
                                          ? matrix::identity4()
                                          : getLabelPlaneMatrix(
                                                matrix, pitchWithMap, rotateWithMap, state, pixelsToTileUnits);
        const mat4 glCoordMatrix = getGlCoordMatrix(matrix, pitchWithMap, rotateWithMap, state, pixelsToTileUnits);

        const float gammaScale = (symbolData.pitchAlignment == AlignmentType::Map
                                      ? static_cast<float>(std::cos(state.getPitch())) * camDist
                                      : 1.0f);

        // Line label rotation happens in `updateLineLabels`/`reprojectLineLabels``
        // Pitched point labels are automatically rotated by the labelPlaneMatrix projection
        // Unpitched point labels need to have their rotation applied after projection
        const bool rotateInShader = rotateWithMap && !pitchWithMap && !alongLine;

        const auto& sizeBinder = isText ? bucket->textSizeBinder : bucket->iconSizeBinder;
        const auto size = sizeBinder->evaluateForZoom(currentZoom);

        // When terrain is enabled, bind the covering DEM tile so the vertex
        // shader can displace symbol anchors by the terrain elevation
        const bool terrainEnabled = parameters.terrain && parameters.terrain->isEnabled();
        std::optional<RenderTerrain::TerrainData> terrainData;
        // With `symbol-height-anchor: absolute` the height offset is measured from sea level, so the symbol
        // does not follow the terrain; the occlusion test below still uses it.
        if (terrainEnabled && bucket->heightAnchorGround()) {
            terrainData = parameters.terrain->getTerrainData(tileID, context);
        }
        if (parameters.terrain) {
            drawable.setTexture(
                terrainData ? terrainData->demTexture : parameters.terrain->getPlaceholderDEMTexture(context),
                idSymbolDEMTexture);
            // Packed terrain depth for occlusion (calculate_visibility)
            drawable.setTexture(parameters.terrain->getDepthTexture(context), idSymbolDepthTexture);
        }

        // The terrain surface writes depth so its skirts get occluded; symbols
        // must not depth-test against it (their occlusion behind terrain comes
        // from the depth texture / calculate_visibility above), or a label would
        // be culled by the very surface it labels. Depth stays on without terrain.
        drawable.setEnableDepth(!terrainEnabled);

#if MLN_UBO_CONSOLIDATION
        drawableUBOVector[i] = {
#else
        const SymbolDrawableUBO drawableUBO = {
#endif
            .matrix = util::cast<float>(matrix),
            .label_plane_matrix = util::cast<float>(labelPlaneMatrix),
            .coord_matrix = util::cast<float>(glCoordMatrix),

            .texsize = toArray(getTexSize(drawable, idSymbolImageTexture)),
            .texsize_icon = toArray(getTexSize(drawable, idSymbolImageIconTexture)),

            .is_text_prop = isText,
            .rotate_symbol = rotateInShader,
            .pitch_with_map = (symbolData.pitchAlignment == style::AlignmentType::Map),
            .is_size_zoom_constant = size.isZoomConstant,
            .is_size_feature_constant = size.isFeatureConstant,
            .is_offset = symbolData.isOffset,

            .size_t = size.sizeT,
            .size = size.size,

            .fill_color_t = getInterpFactor<TextColor, IconColor, 0>(paintProperties, isText, zoom),
            .halo_color_t = getInterpFactor<TextHaloColor, IconHaloColor, 0>(paintProperties, isText, zoom),
            .opacity_t = getInterpFactor<TextOpacity, IconOpacity, 0>(paintProperties, isText, zoom),
            .halo_width_t = getInterpFactor<TextHaloWidth, IconHaloWidth, 0>(paintProperties, isText, zoom),
            .halo_blur_t = getInterpFactor<TextHaloBlur, IconHaloBlur, 0>(paintProperties, isText, zoom),
            .haze_alpha = haze.color.a,
            .haze_ramp = haze.ramp,

            .dem_coords = terrainData ? terrainData->demCoords : std::array<float, 4>{{0, 0, 0, 0}},
            .dem_unpack = parameters.terrain ? parameters.terrain->getDEMUnpackVector()
                                             : std::array<float, 4>{{0, 0, 0, 0}},
            .dem_dim = terrainData ? terrainData->demDim : 0.0f,
            .dem_exaggeration = parameters.terrain ? parameters.terrain->getExaggeration() : 0.0f,
            .dem_enabled = terrainData ? 1.0f : 0.0f,
            .depth_enabled = terrainEnabled ? 1.0f : 0.0f,
        };

#if MLN_UBO_CONSOLIDATION
        tilePropsUBOVector[i] = {
#else
        const SymbolTilePropsUBO tilePropsUBO = {
#endif
            .is_text = isText,
            .is_halo = symbolData.isHalo,
            .gamma_scale = gammaScale,
            .pad1 = 0,
        };

#if MLN_UBO_CONSOLIDATION
        drawable.setUBOIndex(i++);
#else
        auto& drawableUniforms = drawable.mutableUniformBuffers();
        drawableUniforms.createOrUpdate(idSymbolDrawableUBO, &drawableUBO, context);
        drawableUniforms.createOrUpdate(idSymbolTilePropsUBO, &tilePropsUBO, context);
#endif
    });

#if MLN_UBO_CONSOLIDATION
    const size_t drawableUBOVectorSize = sizeof(SymbolDrawableUBO) * drawableUBOVector.size();
    if (!drawableUniformBuffer || drawableUniformBuffer->getSize() < drawableUBOVectorSize) {
        drawableUniformBuffer = context.createUniformBuffer(
            drawableUBOVector.data(), drawableUBOVectorSize, false, true);
    } else {
        drawableUniformBuffer->update(drawableUBOVector.data(), drawableUBOVectorSize);
    }

    const size_t tilePropsUBOVectorSize = sizeof(SymbolTilePropsUBO) * tilePropsUBOVector.size();
    if (!tilePropsUniformBuffer || tilePropsUniformBuffer->getSize() < tilePropsUBOVectorSize) {
        tilePropsUniformBuffer = context.createUniformBuffer(
            tilePropsUBOVector.data(), tilePropsUBOVectorSize, false, true);
    } else {
        tilePropsUniformBuffer->update(tilePropsUBOVector.data(), tilePropsUBOVectorSize);
    }

    layerUniforms.set(idSymbolDrawableUBO, drawableUniformBuffer);
    layerUniforms.set(idSymbolTilePropsUBO, tilePropsUniformBuffer);
#endif
}

} // namespace mln
