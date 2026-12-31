#pragma once

#include <mln/layout/pattern_layout.hpp>
#include <mln/renderer/buckets/heatmap_bucket.hpp>
#include <mln/renderer/paint_property_binder.hpp>
#include <mln/renderer/render_layer.hpp>
#include <mln/shaders/uniforms.hpp>
#include <mln/style/image_impl.hpp>
#include <mln/style/layers/line_layer_impl.hpp>
#include <mln/style/layers/line_layer_properties.hpp>

#include <memory>

namespace mln {

namespace gfx {
class ShaderGroup;
class UniformBuffer;
using ShaderGroupPtr = std::shared_ptr<ShaderGroup>;
using UniformBufferPtr = std::shared_ptr<UniformBuffer>;
} // namespace gfx

class LineBucket;
class LineLayerTweaker;
class LayerCompositeTweaker;
using LineBinders = PaintPropertyBinders<style::LinePaintProperties::DataDrivenProperties>;
using LineLayerTweakerPtr = std::shared_ptr<LineLayerTweaker>;

class RenderLineLayer final : public RenderLayer {
public:
    explicit RenderLineLayer(Immutable<style::LineLayer::Impl>);
    ~RenderLineLayer() override;

    /// Generate any changes needed by the layer
    void update(gfx::ShaderRegistry &,
                gfx::Context &,
                const TransformState &,
                const std::shared_ptr<UpdateParameters> &,
                const PaintParameters &,
                const RenderTree &,
                UniqueChangeRequestVec &) override;

    void layerRemoved(UniqueChangeRequestVec &) override;
    void layerIndexChanged(int32_t newLayerIndex, UniqueChangeRequestVec &) override;
    void markLayerRenderable(bool willRender, UniqueChangeRequestVec &) override;
    std::size_t removeAllDrawables() override;

protected:
    std::size_t removeTile(RenderPass, const OverscaledTileID &) override;

private:
    void transition(const TransitionParameters &) override;
    void evaluate(const PropertyEvaluationParameters &) override;
    bool hasTransition() const override;
    bool hasCrossfade() const override;
    void prepare(const LayerPrepareParameters &) override;

    bool queryIntersectsFeature(const GeometryCoordinates &,
                                const GeometryTileFeature &,
                                float,
                                const TransformState &,
                                float,
                                const mat4 &,
                                const FeatureState &) const override;

    void captureRenderedFeatures(const LineBucket &,
                                 const RenderTile &,
                                 const LineBinders &,
                                 const style::LinePaintProperties::PossiblyEvaluated &,
                                 const TransformState &,
                                 const TransformParameters &);

    // Paint properties
    style::LinePaintProperties::Unevaluated unevaluated;

    float getLineWidth(const GeometryTileFeature &, float, const FeatureState &) const;
    void updateColorRamp();

    /// Draws the tile drawables straight to the map while `line-layer-opacity` is 1 or the layer draws nothing.
    /// Below 1, draws them to `layerOpacityTarget` and composites that onto the map, so the opacity applies once
    /// to the whole layer rather than to every overlapping feature.
    /// @return Whether the layer group the tile drawables belong in is ready
    bool updateLayerComposite(gfx::ShaderRegistry &, gfx::Context &, const PaintParameters &, UniqueChangeRequestVec &);

    void removeLayerOpacityTarget(UniqueChangeRequestVec &);

    /// The evaluated `line-layer-opacity`
    float layerOpacity = 1.0f;

    /// The tile drawables. The orchestrator draws this group itself, or `layerOpacityTarget` draws it.
    LayerGroupBasePtr lineLayerGroup;

    /// A target of the map's size that the tile drawables render to while `line-layer-opacity` is below 1.
    /// Released while the layer is not rendered.
    RenderTargetPtr layerOpacityTarget;

    /// Holds the drawable that composites `layerOpacityTarget` onto the map
    LayerGroupBasePtr compositeLayerGroup;
    std::shared_ptr<LayerCompositeTweaker> compositeTweaker;
    gfx::ShaderProgramBasePtr compositeShader;
    std::shared_ptr<gfx::VertexVector<HeatmapTextureLayoutVertex>> compositeVertices;
    SegmentVector compositeSegments;

    std::shared_ptr<PremultipliedImage> colorRamp;
    // The global-state snapshot used to generate the cached color ramp and detect when it needs to be rebuilt.
    std::shared_ptr<const GlobalStateMap> colorRampGlobalState;
    gfx::Texture2DPtr colorRampTexture2D;

    gfx::ShaderGroupPtr lineShaderGroup;
    gfx::ShaderGroupPtr lineGradientShaderGroup;
    gfx::ShaderGroupPtr lineSDFShaderGroup;
    gfx::ShaderGroupPtr lineGradientSDFShaderGroup;
    gfx::ShaderGroupPtr linePatternShaderGroup;
};

} // namespace mln
