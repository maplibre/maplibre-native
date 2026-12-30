#pragma once

#include <mln/actor/scheduler.hpp>
#include <mln/map/mode.hpp>
#include <mln/map/rendered_feature_properties.hpp>
#include <mln/util/feature.hpp>
#include <mln/util/subdivision_granularity.hpp>

#include <memory>
#include <numbers>

#include <mapbox/std/weak.hpp>

namespace mln {

class TransformState;
class FileSource;
class AnnotationManager;
class ImageManager;
class GlyphManager;
class LayoutResourceManager;

namespace gfx {
class DynamicTextureAtlas;
using DynamicTextureAtlasPtr = std::shared_ptr<gfx::DynamicTextureAtlas>;
} // namespace gfx

class TileParameters {
public:
    const float pixelRatio;
    const MapDebugOptions debugOptions;
    const TransformState& transformState;
    std::shared_ptr<FileSource> fileSource;
    const MapMode mode;
    mapbox::base::WeakPtr<AnnotationManager> annotationManager;
    std::shared_ptr<ImageManager> imageManager;
    std::shared_ptr<GlyphManager> glyphManager;
    const uint8_t prefetchZoomDelta;
    TaggedScheduler threadPool;
    double tileLodMinRadius = 3;
    double tileLodScale = 1;
    double tileLodPitchThreshold = (60.0 / 180.0) * std::numbers::pi;
    double tileLodZoomShift = 0;
    TileLodMode tileLodMode = TileLodMode::Default;
    SubdivisionGranularitySetting subdivisionGranularity = SubdivisionGranularitySetting::none();
    gfx::DynamicTextureAtlasPtr dynamicTextureAtlas;
    std::shared_ptr<const GlobalStateMap> globalState = nullptr;
    bool isUpdateSynchronous = false;
    bool captureRenderedFeatures = false;
    RenderedFeatureProperties renderedFeatureProperties = RenderedFeatureProperties::all();
    // Shared by the tiles of a map. A tile without one makes its own.
    std::shared_ptr<LayoutResourceManager> layoutResourceManager = nullptr;
};

} // namespace mln
