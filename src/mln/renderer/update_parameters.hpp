#pragma once

#include <mln/map/mode.hpp>
#include <mln/map/rendered_feature_properties.hpp>
#include <mln/util/subdivision_granularity.hpp>
#include <mln/map/transform_state.hpp>
#include <mln/style/light.hpp>
#include <mln/style/sky.hpp>
#include <mln/style/image.hpp>
#include <mln/style/source.hpp>
#include <mln/style/layer.hpp>
#include <mln/text/glyph.hpp>
#include <mln/util/chrono.hpp>
#include <mln/util/feature.hpp>
#include <mln/util/immutable.hpp>

#include <numbers>
#include <optional>
#include <vector>

#include <mapbox/std/weak.hpp>

namespace mln {

class AnnotationManager;
class FileSource;

class UpdateParameters {
public:
    const bool styleLoaded;
    const MapMode mode;
    const float pixelRatio;
    const MapDebugOptions debugOptions;
    const TimePoint timePoint;
    const TransformState transformState;

    const std::string glyphURL;
    std::shared_ptr<FontFaces> fontFaces;
    const bool spriteLoaded;
    const style::TransitionOptions transitionOptions;
    const Immutable<style::Light::Impl> light;
    const std::optional<Immutable<style::Sky::Impl>> sky;
    const Immutable<std::vector<Immutable<style::Image::Impl>>> images;
    const Immutable<std::vector<Immutable<style::Source::Impl>>> sources;
    const Immutable<std::vector<Immutable<style::Layer::Impl>>> layers;

    // The style's global state, used by "global-state" expressions.
    const std::shared_ptr<const GlobalStateMap> globalState;

    mapbox::base::WeakPtr<AnnotationManager> annotationManager;
    std::shared_ptr<FileSource> fileSource;

    const uint8_t prefetchZoomDelta;

    // For still image requests, render requested
    const bool stillImageRequest;

    const bool crossSourceCollisions;

    const bool fastPFOREnabled = false;

    const bool captureRenderedFeatures = false;
    const RenderedFeatureProperties renderedFeatureProperties = RenderedFeatureProperties::all();

    double tileLodMinRadius = 3;
    double tileLodScale = 1;
    double tileLodPitchThreshold = (60.0 / 180.0) * std::numbers::pi;
    double tileLodZoomShift = 0;
    TileLodMode tileLodMode = TileLodMode::Default;

    SubdivisionGranularitySetting subdivisionGranularity = SubdivisionGranularitySetting::none();
};

} // namespace mln
