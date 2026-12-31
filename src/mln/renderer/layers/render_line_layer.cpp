#include <mln/renderer/layers/render_line_layer.hpp>

#include <mln/geometry/feature_index.hpp>
#include <mln/geometry/line_atlas.hpp>
#include <mln/gfx/cull_face_mode.hpp>
#include <mln/gfx/drawable_atlases_tweaker.hpp>
#include <mln/gfx/drawable_builder.hpp>
#include <mln/gfx/line_drawable_data.hpp>
#include <mln/gfx/shader_registry.hpp>
#include <mln/renderer/buckets/line_bucket.hpp>
#include <mln/renderer/image_manager.hpp>
#include <mln/renderer/change_request.hpp>
#include <mln/renderer/layer_group.hpp>
#include <mln/renderer/layers/layer_composite_tweaker.hpp>
#include <mln/renderer/layers/line_layer_tweaker.hpp>
#include <mln/renderer/paint_parameters.hpp>
#include <mln/renderer/render_source.hpp>
#include <mln/renderer/render_static_data.hpp>
#include <mln/renderer/render_target.hpp>
#include <mln/renderer/render_tile.hpp>
#include <mln/renderer/render_tree.hpp>
#include <mln/renderer/tile_render_data.hpp>
#include <mln/renderer/update_parameters.hpp>
#include <mln/renderer/upload_parameters.hpp>
#include <mln/shaders/line_layer_ubo.hpp>
#include <mln/shaders/shader_program_base.hpp>
#include <mln/style/expression/image.hpp>
#include <mln/style/layers/line_layer_impl.hpp>
#include <mln/tile/geometry_tile.hpp>
#include <mln/tile/tile.hpp>
#include <mln/util/convert.hpp>
#include <mln/util/intersection_tests.hpp>
#include <mln/util/logging.hpp>
#include <mln/util/math.hpp>

namespace mln {

using namespace style;
using namespace shaders;

namespace {

inline const LineLayer::Impl& impl_cast(const Immutable<style::Layer::Impl>& impl) {
    assert(impl->getTypeInfo() == LineLayer::Impl::staticTypeInfo());
    return static_cast<const LineLayer::Impl&>(*impl);
}

const auto posNormalAttribName = "a_pos_normal";

} // namespace

RenderLineLayer::RenderLineLayer(Immutable<style::LineLayer::Impl> _impl)
    : RenderLayer(makeMutable<LineLayerProperties>(std::move(_impl))),
      unevaluated(impl_cast(baseImpl).paint.untransitioned()),
      colorRamp(std::make_shared<PremultipliedImage>(Size(256, 1))) {
    styleDependencies = unevaluated.getDependencies();
}

RenderLineLayer::~RenderLineLayer() = default;

void RenderLineLayer::transition(const TransitionParameters& parameters) {
    unevaluated = impl_cast(baseImpl).paint.transitioned(parameters, std::move(unevaluated));
    styleDependencies = unevaluated.getDependencies();
    updateColorRamp();

#if MLN_RENDER_BACKEND_METAL
    if (auto* tweaker = static_cast<LineLayerTweaker*>(layerTweaker.get())) {
        tweaker->updateGPUExpressions(unevaluated, parameters.now);
    }
#endif // MLN_RENDER_BACKEND_METAL
}

void RenderLineLayer::evaluate(const PropertyEvaluationParameters& parameters) {
    if (colorRampGlobalState != parameters.globalState) {
        const auto& rampValue = unevaluated.get<LineGradient>().getValue();
        const bool rampAffected = (rampValue.getDependencies() & style::expression::Dependency::GlobalState) &&
                                  style::expression::globalStateRefsIntersect(rampValue.getGlobalStateRefs(),
                                                                              parameters.changedGlobalStateKeys.get());
        colorRampGlobalState = parameters.globalState;
        if (rampAffected) {
            updateColorRamp();
        }
    }

    const auto previousProperties = staticImmutableCast<LineLayerProperties>(evaluatedProperties);
    auto properties = makeMutable<LineLayerProperties>(staticImmutableCast<LineLayer::Impl>(baseImpl),
                                                       parameters.getCrossfadeParameters(),
                                                       unevaluated.evaluate(parameters, previousProperties->evaluated));
    auto& evaluated = properties->evaluated;

    layerOpacity = evaluated.get<style::LineLayerOpacity>();
    passes = (layerOpacity > 0 && evaluated.get<style::LineOpacity>().constantOr(1.0) > 0 &&
              evaluated.get<style::LineColor>().constantOr(Color::black()).a > 0 &&
              evaluated.get<style::LineWidth>().constantOr(1.0) > 0)
                 ? RenderPass::Translucent
                 : RenderPass::None;
    properties->renderPasses = mln::underlying_type(passes);
    evaluatedProperties = std::move(properties);

    if (auto* tweaker = static_cast<LineLayerTweaker*>(layerTweaker.get())) {
        tweaker->updateProperties(evaluatedProperties);
#if MLN_RENDER_BACKEND_METAL
        tweaker->updateGPUExpressions(unevaluated, parameters.now);
#endif // MLN_RENDER_BACKEND_METAL
    }
}

bool RenderLineLayer::hasTransition() const {
    return unevaluated.hasTransition();
}

bool RenderLineLayer::hasCrossfade() const {
    return getCrossfade<LineLayerProperties>(evaluatedProperties).t != 1;
}

void RenderLineLayer::prepare(const LayerPrepareParameters& params) {
    RenderLayer::prepare(params);
    for (const RenderTile& tile : *renderTiles) {
        const LayerRenderData* renderData = tile.getLayerRenderData(*baseImpl);
        if (!renderData) continue;

        const auto& evaluated = getEvaluated<LineLayerProperties>(renderData->layerProperties);
        if (evaluated.get<LineDasharray>().from.empty()) continue;

        const auto& bucket = static_cast<const LineBucket&>(*renderData->bucket);
        const LinePatternCap cap = bucket.layout.get<LineCap>() == LineCapType::Round ? LinePatternCap::Round
                                                                                      : LinePatternCap::Square;
        // Ensures that the dash data gets added to the atlas.
        params.lineAtlas.getDashPatternTexture(
            evaluated.get<LineDasharray>().from, evaluated.get<LineDasharray>().to, cap);
    }
}

namespace {

GeometryCollection offsetLine(const GeometryCollection& rings, double offset) {
    assert(offset != 0.0f);
    assert(!rings.empty());

    GeometryCollection newRings;
    newRings.reserve(rings.size());

    const Point<double> zero(0, 0);
    for (const auto& ring : rings) {
        newRings.emplace_back();
        auto& newRing = newRings.back();
        newRing.reserve(ring.size());

        for (auto i = ring.begin(); i != ring.end(); ++i) {
            auto& p = *i;

            Point<double> aToB = i == ring.begin() ? zero : util::perp(util::unit(convertPoint<double>(p - *(i - 1))));
            // At the last vertex, use the incoming normal so the endpoint receives the full offset.
            Point<double> bToC = i + 1 == ring.end() ? aToB
                                                     : util::perp(util::unit(convertPoint<double>(*(i + 1) - p)));
            Point<double> extrude = util::unit(aToB + bToC);

            const double cosHalfAngle = extrude.x * bToC.x + extrude.y * bToC.y;
            extrude *= (cosHalfAngle != 0) ? (1.0 / cosHalfAngle) : 0;

            newRing.emplace_back(convertPoint<int16_t>(extrude * offset) + p);
        }
    }

    return newRings;
}

} // namespace

void RenderLineLayer::captureRenderedFeatures(const LineBucket& bucket,
                                              const RenderTile& tile,
                                              const LineBinders& binders,
                                              const style::LinePaintProperties::PossiblyEvaluated& evaluated,
                                              const TransformState& state,
                                              const TransformParameters& transformParams) {
    const auto& tileID = tile.getOverscaledTileID();

    const bool alphaIsConstant = evaluated.template get<LineOpacity>().isConstant();
    const auto& alphaBinder = binders.template get<LineOpacity>();
    if (alphaIsConstant && std::get<0>(alphaBinder->uniformValue(evaluated.get<LineOpacity>())) == 0) {
        return;
    }

    const bool colorIsConstant = evaluated.template get<LineColor>().isConstant();
    const auto& colorBinder = binders.template get<LineColor>();
    if (colorIsConstant && std::get<0>(colorBinder->uniformValue(evaluated.get<LineColor>())).a == 0) {
        return;
    }

    constexpr bool inViewportPixelUnits = false; // from RenderTile::translatedMatrix
    constexpr bool nearClipped = false;
    constexpr bool aligned = false;
    const auto translation = evaluated.get<LineTranslate>();
    const auto translationAnchor = evaluated.get<LineTranslateAnchor>();
    const std::optional<mln::Point<double>> origin = std::nullopt;
    const auto zoomFraction = state.getZoomFraction();
    std::optional<mat4> tileMatrix;

    const auto& features = bucket.getRetainedFeatures();
    stats.renderedFeatures.reserve(features.size());

    for (std::size_t i = 0; i < features.size(); ++i) {
        const auto& featureEntry = features[i];
        const auto& featureID = featureEntry.featureId;
        assert(!featureID.empty());

        // Consider only the value for the first vertex of this feature, for now.
        const auto vertexOffset = featureEntry.vertexOffset;

        if (!alphaIsConstant) {
            const auto& [vertex] = alphaBinder->getVertexValue(vertexOffset);
            if (mln::util::interpolate(vertex.a1[0], vertex.a1[1], zoomFraction) == 0) {
                continue;
            }
        }
        if (!colorIsConstant) {
            const auto& [vertex] = colorBinder->getVertexValue(vertexOffset);
            if (unpack_mix_alpha(vertex.a1, zoomFraction) == 0) {
                continue;
            }
        }

        // Compute the tile matrix once
        if (!tileMatrix.has_value()) {
            tileMatrix = LayerTweaker::getTileMatrix(tileID.toUnwrapped(),
                                                     state,
                                                     transformParams,
                                                     translation,
                                                     translationAnchor,
                                                     origin,
                                                     nearClipped,
                                                     inViewportPixelUnits,
                                                     aligned);
        }

        const auto getVertex = [&bucket, vertexOffset](std::size_t vi) {
            // Not considering line width yet
            const auto& vertex = bucket.vertices.at(vertexOffset + vi).a1;
            return vec3{vertex[0] / 2.0, vertex[1] / 2.0, 0};
        };

        if (const auto bound = computeFeatureNDCBound(featureEntry.vertexCount, *tileMatrix, getVertex)) {
            stats.addRenderedFeature(featureID, *bound, {tileID}, featureEntry.properties);
        }
    }
}

bool RenderLineLayer::queryIntersectsFeature(const GeometryCoordinates& queryGeometry,
                                             const GeometryTileFeature& feature,
                                             const float zoom,
                                             const TransformState& transformState,
                                             const float pixelsToTileUnits,
                                             const mat4&,
                                             const FeatureState& featureState) const {
    const auto& evaluated = static_cast<const LineLayerProperties&>(*evaluatedProperties).evaluated;
    // Translate query geometry
    auto translatedQueryGeometry = FeatureIndex::translateQueryGeometry(queryGeometry,
                                                                        evaluated.get<style::LineTranslate>(),
                                                                        evaluated.get<style::LineTranslateAnchor>(),
                                                                        static_cast<float>(transformState.getBearing()),
                                                                        pixelsToTileUnits);

    // Evaluate function
    auto offset = evaluated.get<style::LineOffset>().evaluate(
                      feature, zoom, featureState, style::LineOffset::defaultValue()) *
                  pixelsToTileUnits;
    // Test intersection
    const auto halfWidth = static_cast<float>(getLineWidth(feature, zoom, featureState) / 2.0 * pixelsToTileUnits);

    // Apply offset to geometry
    if (offset != 0.0f && !feature.getGeometries().empty()) {
        return util::polygonIntersectsBufferedMultiLine(
            translatedQueryGeometry.value_or(queryGeometry), offsetLine(feature.getGeometries(), offset), halfWidth);
    }

    return util::polygonIntersectsBufferedMultiLine(
        translatedQueryGeometry.value_or(queryGeometry), feature.getGeometries(), halfWidth);
}

void RenderLineLayer::updateColorRamp() {
    const style::ColorRampPropertyValue colorValue = unevaluated.get<LineGradient>().getValue();
    if (!colorRamp || !applyColorRamp(colorValue, *colorRamp, colorRampGlobalState.get())) {
        return;
    }

    if (colorRampTexture2D) {
        colorRampTexture2D.reset();

        // delete all gradient drawables
        if (lineLayerGroup) {
            stats.drawablesRemoved += lineLayerGroup->getDrawableCount();
            lineLayerGroup->clearDrawables();
        }
    }
}

float RenderLineLayer::getLineWidth(const GeometryTileFeature& feature,
                                    const float zoom,
                                    const FeatureState& featureState) const {
    const auto& evaluated = static_cast<const LineLayerProperties&>(*evaluatedProperties).evaluated;
    float lineWidth = evaluated.get<style::LineWidth>().evaluate(
        feature, zoom, featureState, style::LineWidth::defaultValue());
    float gapWidth = evaluated.get<style::LineGapWidth>().evaluate(
        feature, zoom, featureState, style::LineGapWidth::defaultValue());
    if (gapWidth) {
        return gapWidth + 2 * lineWidth;
    } else {
        return lineWidth;
    }
}

namespace {

inline void setSegments(std::unique_ptr<gfx::DrawableBuilder>& builder, const LineBucket& bucket) {
    builder->setSegments(gfx::Triangles(), bucket.sharedTriangles, bucket.segments.data(), bucket.segments.size());
}

} // namespace

void RenderLineLayer::update(gfx::ShaderRegistry& shaders,
                             gfx::Context& context,
                             const TransformState& state,
                             [[maybe_unused]] const std::shared_ptr<UpdateParameters>& parameters,
                             [[maybe_unused]] const PaintParameters& paintParameters,
                             const RenderTree& renderTree,
                             UniqueChangeRequestVec& changes) {
    stats.renderedFeatures.clear();

    if (!renderTiles || renderTiles->empty()) {
        removeAllDrawables();
        removeLayerOpacityTarget(changes);
        return;
    }

    if (!lineLayerGroup) {
        lineLayerGroup = context.createTileLayerGroup(layerIndex, /*initialCapacity=*/64, getID());
        if (!lineLayerGroup) {
            return;
        }
    }
    if (!updateLayerComposite(shaders, context, paintParameters, changes)) {
        return;
    }
    auto* tileLayerGroup = static_cast<TileLayerGroup*>(lineLayerGroup.get());

    if (!layerTweaker) {
        auto tweaker = std::make_shared<LineLayerTweaker>(getID(), evaluatedProperties);
#if MLN_RENDER_BACKEND_METAL
        tweaker->updateGPUExpressions(unevaluated, parameters->timePoint);
#endif // MLN_RENDER_BACKEND_METAL

        layerTweaker = std::move(tweaker);
        lineLayerGroup->addLayerTweaker(layerTweaker);
    }

    const RenderPass renderPass = static_cast<RenderPass>(evaluatedProperties->renderPasses &
                                                          ~mln::underlying_type(RenderPass::Opaque));

    stats.drawablesRemoved += tileLayerGroup->removeDrawablesIf([&](gfx::Drawable& drawable) {
        // If the render pass has changed or the tile has  dropped out of the cover set, remove it.
        const auto& tileID = drawable.getTileID();
        return drawable.getRenderPass() != passes || (tileID && !hasRenderTile(*tileID));
    });

    auto createLineBuilder = [&](const std::string& name,
                                 gfx::ShaderPtr shader) -> std::unique_ptr<gfx::DrawableBuilder> {
        std::unique_ptr<gfx::DrawableBuilder> builder = context.createDrawableBuilder(name);
        builder->setShader(std::static_pointer_cast<gfx::ShaderProgramBase>(shader));
        builder->setRenderPass(renderPass);
        builder->setSubLayerIndex(0);
        builder->setDepthType(gfx::DepthMaskType::ReadOnly);
        builder->setColorMode(renderPass == RenderPass::Translucent ? gfx::ColorMode::alphaBlended()
                                                                    : gfx::ColorMode::unblended());
        builder->setCullFaceMode(gfx::CullFaceMode::disabled());
        builder->setEnableStencil(true);

        return builder;
    };

    auto addAttributes =
        [&](gfx::DrawableBuilder& builder, const LineBucket& bucket, gfx::VertexAttributeArrayPtr&& vertexAttrs) {
            const auto vertexCount = bucket.vertices.elements();
            builder.setRawVertices({}, vertexCount, gfx::AttributeDataType::Short4);

            if (const auto& attr = vertexAttrs->set(idLinePosNormalVertexAttribute)) {
                attr->setSharedRawData(bucket.sharedVertices,
                                       offsetof(LineLayoutVertex, a1),
                                       /*vertexOffset=*/0,
                                       sizeof(LineLayoutVertex),
                                       gfx::AttributeDataType::Short2);
            }

            if (const auto& attr = vertexAttrs->set(idLineDataVertexAttribute)) {
                attr->setSharedRawData(bucket.sharedVertices,
                                       offsetof(LineLayoutVertex, a2),
                                       /*vertexOffset=*/0,
                                       sizeof(LineLayoutVertex),
                                       gfx::AttributeDataType::UByte4);
            }

            builder.setVertexAttributes(std::move(vertexAttrs));
        };

    tileLayerGroup->setStencilTiles(renderTiles);

    // The ramp texture is shared by every tile of the layer.
    const auto ensureColorRampTexture = [&] {
        if (!colorRampTexture2D && colorRamp->valid()) {
            colorRampTexture2D = context.createTexture2D();
            colorRampTexture2D->setImage(colorRamp);
            colorRampTexture2D->setSamplerConfiguration({.filter = gfx::TextureFilterType::Linear,
                                                         .wrapU = gfx::TextureWrapType::Clamp,
                                                         .wrapV = gfx::TextureWrapType::Clamp});
        }
    };

    StringIDSetsPair propertiesAsUniforms;
    for (const RenderTile& tile : *renderTiles) {
        const auto& tileID = tile.getOverscaledTileID();

        const LayerRenderData* renderData = getRenderDataForPass(tile, renderPass);
        if (!renderData) {
            removeTile(renderPass, tileID);
            continue;
        }

        auto& bucket = static_cast<LineBucket&>(*renderData->bucket);
        if (!bucket.sharedTriangles->elements()) {
            removeTile(renderPass, tileID);
            continue;
        }

        auto& paintPropertyBinders = bucket.paintPropertyBinders.at(getID());
        const auto& evaluated = getEvaluated<LineLayerProperties>(renderData->layerProperties);

        if (bucket.retainsFeaturesById()) {
            const auto& params = renderTree.getParameters().transformParams;
            captureRenderedFeatures(bucket, tile, paintPropertyBinders, evaluated, state, params);
        }

        const auto prevBucketID = getRenderTileBucketID(tileID);
        if (prevBucketID != util::SimpleIdentity::Empty && prevBucketID != bucket.getID()) {
            // This tile was previously set up from a different bucket, drop and re-create any drawables for it.
            removeTile(renderPass, tileID);
        }
        setRenderTileBucketID(tileID, bucket.getID());

        auto updateExisting = [&](gfx::Drawable& drawable) {
            // A drawable produced on a previous style/bucket should not be updated.
            return drawable.getLayerTweaker() == layerTweaker;
        };
        if (updateTile(tileLayerGroup, renderPass, tileID, std::move(updateExisting))) {
            continue;
        }

        const auto addDrawable = [&](std::unique_ptr<gfx::Drawable>&& drawable, LineLayerTweaker::LineType type) {
            drawable->setTileID(tileID);
            drawable->setType(mln::underlying_type(type));
            drawable->setLayerTweaker(layerTweaker);
            drawable->setRenderTile(renderTilesOwner, &tile);
            drawable->setBinders(renderData->bucket, &paintPropertyBinders);

            const bool roundCap = bucket.layout.get<LineCap>() == LineCapType::Round;
            const auto capType = roundCap ? LinePatternCap::Round : LinePatternCap::Square;
            drawable->setData(std::make_unique<gfx::LineDrawableData>(capType));

            tileLayerGroup->addDrawable(renderPass, tileID, std::move(drawable));
            ++stats.drawablesAdded;
        };

        propertiesAsUniforms.first.clear();
        propertiesAsUniforms.second.clear();

        auto vertexAttrs = context.createVertexAttributeArray();
        vertexAttrs->readDataDrivenPaintProperties<LineColor,
                                                   LineBlur,
                                                   LineOpacity,
                                                   LineGapWidth,
                                                   LineOffset,
                                                   LineWidth,
                                                   LineFloorWidth,
                                                   LinePattern>(
            paintPropertyBinders, evaluated, propertiesAsUniforms, idLineColorVertexAttribute);

        if (!evaluated.get<LineDasharray>().from.empty() && !unevaluated.get<LineGradient>().getValue().isUndefined()) {
            // dash array over a gradient
            if (!lineGradientSDFShaderGroup) {
                lineGradientSDFShaderGroup = shaders.getShaderGroup("LineGradientSDFShader");
                if (!lineGradientSDFShaderGroup) {
                    continue;
                }
            }

            auto shader = lineGradientSDFShaderGroup->getOrCreateShader(
                context, propertiesAsUniforms, posNormalAttribName);
            if (!shader) {
                continue;
            }

            auto builder = createLineBuilder("lineGradientSDF", std::move(shader));

            // vertices and attributes
            addAttributes(*builder, bucket, std::move(vertexAttrs));

            ensureColorRampTexture();
            if (colorRampTexture2D) {
                builder->setTexture(colorRampTexture2D, idLineImageTexture);

                setSegments(builder, bucket);

                builder->flush(context);
                for (auto& drawable : builder->clearDrawables()) {
                    addDrawable(std::move(drawable), LineLayerTweaker::LineType::GradientSDF);
                }
            }
        } else if (!evaluated.get<LineDasharray>().from.empty()) {
            // dash array line (SDF)
            if (!lineSDFShaderGroup) {
                lineSDFShaderGroup = shaders.getShaderGroup("LineSDFShader");
                if (!lineSDFShaderGroup) {
                    continue;
                }
            }

            auto shader = lineSDFShaderGroup->getOrCreateShader(context, propertiesAsUniforms, posNormalAttribName);
            if (!shader) {
                continue;
            }

            auto builder = createLineBuilder("lineSDF", std::move(shader));

            // vertices, attributes and segments
            addAttributes(*builder, bucket, std::move(vertexAttrs));
            setSegments(builder, bucket);

            builder->flush(context);
            for (auto& drawable : builder->clearDrawables()) {
                addDrawable(std::move(drawable), LineLayerTweaker::LineType::SDF);
            }
        } else if (!unevaluated.get<LinePattern>().isUndefined()) {
            // pattern line
            if (!linePatternShaderGroup) {
                linePatternShaderGroup = shaders.getShaderGroup("LinePatternShader");
                if (!linePatternShaderGroup) {
                    continue;
                }
            }

            auto shader = linePatternShaderGroup->getOrCreateShader(context, propertiesAsUniforms, posNormalAttribName);
            if (!shader) {
                continue;
            }

            auto builder = createLineBuilder("linePattern", std::move(shader));

            // vertices and attributes
            addAttributes(*builder, bucket, std::move(vertexAttrs));

            // texture
            if (const auto& atlases = tile.getAtlasTextures(); atlases && atlases->icon) {
                auto iconTweaker = std::make_shared<gfx::DrawableAtlasesTweaker>(
                    atlases,
                    std::nullopt,
                    idLineImageTexture,
                    /*isText*/ false,
                    /*sdfIcons*/ true, // to force linear filter
                    /*rotationAlignment_*/ AlignmentType::Auto,
                    /*iconScaled*/ false,
                    /*textSizeIsZoomConstant_*/ false);

                builder->addTweaker(std::move(iconTweaker));

                setSegments(builder, bucket);

                builder->flush(context);
                for (auto& drawable : builder->clearDrawables()) {
                    addDrawable(std::move(drawable), LineLayerTweaker::LineType::Pattern);
                }
            }
        } else if (!unevaluated.get<LineGradient>().getValue().isUndefined()) {
            // gradient line
            if (!lineGradientShaderGroup) {
                lineGradientShaderGroup = shaders.getShaderGroup("LineGradientShader");
                if (!lineGradientShaderGroup) {
                    continue;
                }
            }

            auto shader = lineGradientShaderGroup->getOrCreateShader(
                context, propertiesAsUniforms, posNormalAttribName);
            if (!shader) {
                continue;
            }

            auto builder = createLineBuilder("lineGradient", std::move(shader));

            // vertices and attributes
            addAttributes(*builder, bucket, std::move(vertexAttrs));

            ensureColorRampTexture();
            if (colorRampTexture2D) {
                builder->setTexture(colorRampTexture2D, idLineImageTexture);

                setSegments(builder, bucket);

                builder->flush(context);
                for (auto& drawable : builder->clearDrawables()) {
                    addDrawable(std::move(drawable), LineLayerTweaker::LineType::Gradient);
                }
            }
        } else {
            // simple line
            if (!lineShaderGroup) {
                lineShaderGroup = shaders.getShaderGroup("LineShader");
                if (!lineShaderGroup) {
                    continue;
                }
            }

            auto shader = lineShaderGroup->getOrCreateShader(context, propertiesAsUniforms, posNormalAttribName);
            if (!shader) {
                continue;
            }

            auto builder = createLineBuilder("line", std::move(shader));

            // vertices, attributes and segments
            addAttributes(*builder, bucket, std::move(vertexAttrs));
            setSegments(builder, bucket);

            builder->flush(context);
            for (auto& drawable : builder->clearDrawables()) {
                addDrawable(std::move(drawable), LineLayerTweaker::LineType::Simple);
            }
        }
    }
}

bool RenderLineLayer::updateLayerComposite(gfx::ShaderRegistry& shaders,
                                           gfx::Context& context,
                                           const PaintParameters& paintParameters,
                                           UniqueChangeRequestVec& changes) {
    if (layerOpacity >= 1.0f || passes == RenderPass::None) {
        removeLayerOpacityTarget(changes);
        if (compositeLayerGroup) {
            stats.drawablesRemoved += compositeLayerGroup->getDrawableCount();
            compositeLayerGroup->clearDrawables();
        }
        if (layerGroup != lineLayerGroup) {
            setLayerGroup(lineLayerGroup, changes);
        }
        return true;
    }

    const Size size = paintParameters.renderableSize;
    if (!layerOpacityTarget || layerOpacityTarget->getTexture()->getSize() != size) {
        removeLayerOpacityTarget(changes);
        layerOpacityTarget = context.createRenderTarget(
            size, gfx::TextureChannelDataType::UnsignedByte, /*depthStencil=*/true);
        if (!layerOpacityTarget) {
            return false;
        }
        layerOpacityTarget->setClearColor(Color{0.0f, 0.0f, 0.0f, 0.0f});
        layerOpacityTarget->getTexture()->setSamplerConfiguration({.filter = gfx::TextureFilterType::Nearest,
                                                                   .wrapU = gfx::TextureWrapType::Clamp,
                                                                   .wrapV = gfx::TextureWrapType::Clamp});
        layerOpacityTarget->addLayerGroup(lineLayerGroup, /*replace=*/true);
        if (isRenderable) {
            changes.emplace_back(std::make_unique<AddRenderTargetRequest>(layerOpacityTarget));
        }
        if (compositeLayerGroup) {
            stats.drawablesRemoved += compositeLayerGroup->getDrawableCount();
            compositeLayerGroup->clearDrawables();
        }
    }

    if (!compositeLayerGroup) {
        compositeLayerGroup = context.createLayerGroup(layerIndex, /*initialCapacity=*/1, getID());
        if (!compositeLayerGroup) {
            return false;
        }
        compositeTweaker = std::make_shared<LayerCompositeTweaker>(getID(), evaluatedProperties);
        compositeLayerGroup->addLayerTweaker(compositeTweaker);
    }
    compositeTweaker->setOpacity(layerOpacity);
    if (layerGroup != compositeLayerGroup) {
        setLayerGroup(compositeLayerGroup, changes);
    }

    if (!compositeLayerGroup->empty()) {
        return true;
    }

    if (!compositeShader) {
        compositeShader = context.getGenericShader(shaders, "LayerCompositeShader");
        if (!compositeShader) {
            return false;
        }
    }
    if (!compositeVertices) {
        compositeVertices = std::make_shared<gfx::VertexVector<HeatmapTextureLayoutVertex>>(
            RenderStaticData::heatmapTextureVertices());
        compositeSegments = RenderStaticData::heatmapTextureSegments();
    }

    auto vertexAttrs = context.createVertexAttributeArray();
    if (const auto& attr = vertexAttrs->set(idLayerCompositePosVertexAttribute)) {
        attr->setSharedRawData(compositeVertices,
                               offsetof(HeatmapTextureLayoutVertex, a1),
                               /*vertexOffset=*/0,
                               sizeof(HeatmapTextureLayoutVertex),
                               gfx::AttributeDataType::Short2);
    }

    auto builder = context.createDrawableBuilder("lineLayerComposite");
    builder->setShader(compositeShader);
    builder->setRenderPass(RenderPass::Translucent);
    builder->setSubLayerIndex(0);
    builder->setDepthType(gfx::DepthMaskType::ReadOnly);
    builder->setColorMode(gfx::ColorMode::alphaBlended());
    builder->setCullFaceMode(gfx::CullFaceMode::disabled());
    builder->setVertexAttributes(std::move(vertexAttrs));
    builder->setRawVertices({}, compositeVertices->elements(), gfx::AttributeDataType::Short2);
    builder->setSegments(gfx::Triangles(),
                         RenderStaticData::quadTriangleIndices().vector(),
                         compositeSegments.data(),
                         compositeSegments.size());
    builder->setTexture(layerOpacityTarget->getTexture(), idLayerCompositeImageTexture);
    builder->flush(context);

    auto* group = static_cast<LayerGroup*>(compositeLayerGroup.get());
    for (auto& drawable : builder->clearDrawables()) {
        drawable->setLayerTweaker(compositeTweaker);
        group->addDrawable(std::move(drawable));
        ++stats.drawablesAdded;
    }
    return true;
}

void RenderLineLayer::removeLayerOpacityTarget(UniqueChangeRequestVec& changes) {
    if (layerOpacityTarget) {
        changes.emplace_back(std::make_unique<RemoveRenderTargetRequest>(std::move(layerOpacityTarget)));
        layerOpacityTarget.reset();
    }
}

void RenderLineLayer::layerRemoved(UniqueChangeRequestVec& changes) {
    RenderLayer::layerRemoved(changes);
    removeLayerOpacityTarget(changes);
}

void RenderLineLayer::layerIndexChanged(int32_t newLayerIndex, UniqueChangeRequestVec& changes) {
    RenderLayer::layerIndexChanged(newLayerIndex, changes);
    changeLayerIndex(layerGroup == lineLayerGroup ? compositeLayerGroup : lineLayerGroup, newLayerIndex, changes);
}

void RenderLineLayer::markLayerRenderable(bool willRender, UniqueChangeRequestVec& changes) {
    RenderLayer::markLayerRenderable(willRender, changes);
    if (willRender) {
        if (layerOpacityTarget) {
            changes.emplace_back(std::make_unique<AddRenderTargetRequest>(layerOpacityTarget));
        }
        return;
    }
    removeLayerOpacityTarget(changes);
    if (compositeLayerGroup) {
        stats.drawablesRemoved += compositeLayerGroup->getDrawableCount();
        compositeLayerGroup->clearDrawables();
    }
}

std::size_t RenderLineLayer::removeAllDrawables() {
    std::size_t removed = 0;
    for (const auto& group : {lineLayerGroup, compositeLayerGroup}) {
        if (group) {
            removed += group->getDrawableCount();
            group->clearDrawables();
        }
    }
    stats.drawablesRemoved += removed;
    return removed;
}

std::size_t RenderLineLayer::removeTile(RenderPass renderPass, const OverscaledTileID& tileID) {
    if (auto* tileLayerGroup = static_cast<TileLayerGroup*>(lineLayerGroup.get())) {
        const auto count = tileLayerGroup->removeDrawables(renderPass, tileID).size();
        stats.drawablesRemoved += count;
        return count;
    }
    return 0;
}

} // namespace mln
