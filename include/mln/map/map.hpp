#pragma once

#include <mln/annotation/annotation.hpp>
#include <mln/map/bound_options.hpp>
#include <mln/map/camera.hpp>
#include <mln/map/map_observer.hpp>
#include <mln/map/map_options.hpp>
#include <mln/map/mode.hpp>
#include <mln/map/projection_mode.hpp>
#include <mln/map/rendered_feature_properties.hpp>
#include <mln/storage/resource_options.hpp>
#include <mln/util/action_journal_options.hpp>
#include <mln/util/chrono.hpp>
#include <mln/util/client_options.hpp>
#include <mln/util/geometry.hpp>
#include <mln/util/noncopyable.hpp>
#include <mln/util/size.hpp>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace mln {

class RendererFrontend;
class TransformState;

namespace style {
class Image;
class Style;
} // namespace style

namespace util {
class ActionJournal;
} // namespace util

class Map : private util::noncopyable {
public:
    explicit Map(RendererFrontend&,
                 MapObserver&,
                 const MapOptions&,
                 const ResourceOptions&,
                 const ClientOptions& = ClientOptions(),
                 const util::ActionJournalOptions& = util::ActionJournalOptions());
    ~Map();

    /// Register a callback that will get called (on the render thread) when all
    /// resources have been loaded and a complete render occurs.
    using StillImageCallback = std::function<void(std::exception_ptr)>;
    void renderStill(StillImageCallback);
    void renderStill(const CameraOptions&, MapDebugOptions, StillImageCallback);

    /// Triggers a repaint.
    void triggerRepaint();

    style::Style& getStyle();
    const style::Style& getStyle() const;

    void setStyle(std::unique_ptr<style::Style>);

    // Transition
    void cancelTransitions();
    void setGestureInProgress(bool);
    bool isGestureInProgress() const;
    bool isRotating() const;
    bool isScaling() const;
    bool isPanning() const;

    // Camera
    CameraOptions getCameraOptions(const std::optional<EdgeInsets>& = std::nullopt) const;
    void jumpTo(const CameraOptions&);
    void easeTo(const CameraOptions&, const AnimationOptions&);
    void flyTo(const CameraOptions&, const AnimationOptions&);
    void moveBy(const ScreenCoordinate&, const AnimationOptions& = {});
    void scaleBy(double scale, const std::optional<ScreenCoordinate>& anchor, const AnimationOptions& animation = {});
    void pitchBy(double pitch, const AnimationOptions& animation = {});
    void rotateBy(const ScreenCoordinate& first, const ScreenCoordinate& second, const AnimationOptions& = {});
    CameraOptions cameraForLatLngBounds(const LatLngBounds&,
                                        const EdgeInsets&,
                                        const std::optional<double>& bearing = std::nullopt,
                                        const std::optional<double>& pitch = std::nullopt) const;
    CameraOptions cameraForLatLngs(const std::vector<LatLng>&,
                                   const EdgeInsets&,
                                   const std::optional<double>& bearing = std::nullopt,
                                   const std::optional<double>& pitch = std::nullopt) const;
    CameraOptions cameraForGeometry(const Geometry<double>&,
                                    const EdgeInsets&,
                                    const std::optional<double>& bearing = std::nullopt,
                                    const std::optional<double>& pitch = std::nullopt) const;
    LatLngBounds latLngBoundsForCamera(const CameraOptions&) const;
    LatLngBounds latLngBoundsForCameraUnwrapped(const CameraOptions&) const;

    /// @name Bounds
    /// @{

    void setBounds(const BoundOptions& options);

    /// Returns the current map bound options. All optional fields in BoundOptions are set.
    BoundOptions getBounds() const;

    /// @}

    // Map Options
    void setNorthOrientation(NorthOrientation);
    void setConstrainMode(ConstrainMode);
    void setViewportMode(ViewportMode);
    void setSize(Size);
    void setFrustumOffset(const EdgeInsets&);
    EdgeInsets getFrustumOffset();
    MapOptions getMapOptions() const;

    // Projection Mode
    void setProjectionMode(const ProjectionMode&);
    ProjectionMode getProjectionMode() const;

    // Projection
    ScreenCoordinate pixelForLatLng(const LatLng&) const;
    LatLng latLngForPixel(const ScreenCoordinate&, LatLng::WrapMode = LatLng::Wrapped) const;
    std::vector<ScreenCoordinate> pixelsForLatLngs(const std::vector<LatLng>&) const;
    std::vector<LatLng> latLngsForPixels(const std::vector<ScreenCoordinate>&,
                                         LatLng::WrapMode = LatLng::Wrapped) const;

    // Transform
    TransformState getTransformState() const;
    [[deprecated("Use getTransformState()")]] TransformState getTransfromState() const;

    // Annotations
    void addAnnotationImage(std::unique_ptr<style::Image>);
    void removeAnnotationImage(const std::string&);
    double getTopOffsetPixelsForAnnotationImage(const std::string&);

    AnnotationID addAnnotation(const Annotation&);
    void updateAnnotation(AnnotationID, const Annotation&);
    void removeAnnotation(AnnotationID);

    // Tile prefetching
    //
    /// When loading a map, if `PrefetchZoomDelta` is set to any number greater
    /// than 0, the map will first request a tile for `zoom - delta` in a
    /// attempt to display a full map at lower resolution as quick as possible.
    /// It will get clamped at the tile source minimum zoom. The default `delta`
    /// is 4.
    void setPrefetchZoomDelta(uint8_t delta);
    uint8_t getPrefetchZoomDelta() const;

    // Cached tile fallback
    //
    /// When enabled, a tile that is still loading is replaced on screen by the
    /// tiles closest in zoom that already sit in the in-memory tile cache for
    /// the same area: cached child tiles up to `maxChildZoomDelta` levels below,
    /// and under them the nearest cached parent tile up to `maxParentZoomDelta`
    /// levels above. The loading tile replaces them once it can be drawn. This
    /// avoids empty areas after a camera jump to a place or zoom seen before.
    /// Cached tiles are never requested from the network for this. Only applies
    /// in `MapMode::Continuous`. Off by default; `style::Source` can override
    /// `enabled` per source.
    void setCachedTileFallbackOptions(const CachedTileFallbackOptions& options);
    CachedTileFallbackOptions getCachedTileFallbackOptions() const;

    // Debug
    void setDebug(MapDebugOptions);
    MapDebugOptions getDebug() const;

    bool isRenderingStatsViewEnabled() const;
    void enableRenderingStatsView(bool value);

    bool isFullyLoaded() const;
    void dumpDebugLogs() const;

    /// FreeCameraOptions provides more direct access to the underlying camera
    /// entity. For backwards compatibility the state set using this API must be
    /// representable with `CameraOptions` as well. Parameters are clamped to a
    /// valid range or discarded as invalid if the conversion to the pitch and
    /// bearing presentation is ambiguous. For example orientation can be
    /// invalid if it leads to the camera being upside down or the quaternion
    /// has zero length.
    void setFreeCameraOptions(const FreeCameraOptions& camera);
    FreeCameraOptions getFreeCameraOptions() const;

    // Tile LOD controls
    //
    /// The number of map tile requests can be reduced by using a lower level
    /// of details (Lower zoom level) away from the camera.
    /// This can improve performance, particularly when the camera pitch is high.
    /// The LOD calculation uses a heuristic based on the distance to the camera
    /// view point. The heuristic behavior is controlled with 3 parameters:
    /// - `TileLodMinRadius` is a radius around the view point in unit of tiles
    /// in which the fine grained zoom level tiles are always used
    /// - `TileLodScale` is a scale factor for the distance to the camera view
    /// point. A value larger than 1 increases the distance to the camera view
    /// point in which case the LOD is reduced
    /// - `TileLodPitchThreshold` is the pitch angle in radians above which LOD
    /// calculation is performed.
    /// LOD calculation is always performed if `TileLodPitchThreshold` is zero.
    /// LOD calculation is never performed if `TileLodPitchThreshold` is pi.
    /// - `TileLodZoomShift` shifts the the Zoom level used for LOD calculation
    /// A value of zero (default) does not change the Zoom level
    /// A positive value increases the Zoom level and a negative value decreases
    /// the Zoom level
    /// A negative values typically improves performance but reduces quality.
    /// For instance, a value of -1 reduces the zoom level by 1 and this
    /// reduces the number of tiles by a factor of 4 for the same camera view.
    /// - `TileLodMode` selects the tile cover algorithm. The possible algorithms
    /// are "default" and "distance". When "distance" is selected, the tile LOD is
    /// based on the distance from camera to tile. This algorithm causes tiles
    /// closer to the camera to be rendered at higher LOD, in contrast with the
    /// default algorithm, which renders the highest LOD at the center of the
    /// screen. The distance based algorithm observes `TileLodScale` and
    /// `TileLodPitchThreshold` and ignores `TileLodMinRadius` and
    /// `TileLodZoomShift`.
    void setTileLodMinRadius(double radius);
    double getTileLodMinRadius() const;
    void setTileLodScale(double scale);
    double getTileLodScale() const;
    void setTileLodPitchThreshold(double threshold);
    double getTileLodPitchThreshold() const;
    void setTileLodZoomShift(double shift);
    double getTileLodZoomShift() const;
    void setTileLodMode(TileLodMode mode);
    TileLodMode getTileLodMode() const;

    ClientOptions getClientOptions() const;

    const std::unique_ptr<util::ActionJournal>& getActionJournal();

    // Configure rendered feature retention and inspect the results of the most recently completed frame.
    //
    // Enabling retention or changing which properties are retained applies only to tiles that are
    // loaded after the change. These methods do not reload or relayout loaded tiles.

    /// Retain rendered feature ids, bounds, and source properties.
    /// Feature information appears in the `RenderingStats` passed to
    /// `MapObserver::onDidFinishRenderingFrame` and in the getters below.
    void setCaptureRenderedFeatureInfo(bool capture);
    bool captureRenderedFeatureInfo() const;

    /// Source properties retained for features.  Defaults to all properties.
    void setCaptureRenderedFeatureProperties(RenderedFeatureProperties properties);
    RenderedFeatureProperties getCaptureRenderedFeatureProperties() const;

    using FeatureInfo = gfx::RenderingStats::FeatureInfo;
    using FrameRenderedFeaturesMap = gfx::RenderingStats::FrameRenderedFeaturesMap;
    const FrameRenderedFeaturesMap& getRenderedFeatures() const;

    /// Call the provided function for each matching feature rendered in the last frame
    void getRenderedFeatures(const std::optional<std::string>& featureId,
                             const std::optional<std::string>& layerId,
                             const std::optional<std::string>& sourceId,
                             const std::function<bool(const std::string&, const FeatureInfo&)>&) const;

    /// Returns the number of matching features rendered in the last frame.
    std::size_t getRenderedFeatureCount(const std::optional<std::string>& featureId = std::nullopt,
                                        const std::optional<std::string>& layerId = std::nullopt,
                                        const std::optional<std::string>& sourceId = std::nullopt,
                                        std::size_t limit = std::numeric_limits<std::size_t>::max()) const;

    /// Returns true if any matching feature was rendered in the last frame
    bool isFeatureRendered(const std::optional<std::string>& featureId = std::nullopt,
                           const std::optional<std::string>& layerId = std::nullopt,
                           const std::optional<std::string>& sourceId = std::nullopt) const {
        return 0 < getRenderedFeatureCount(featureId, layerId, sourceId, 1);
    }

protected:
    class Impl;
    const std::unique_ptr<Impl> impl;

    // For testing only.
    Map(std::unique_ptr<Impl>, const util::ActionJournalOptions& = {});
};

} // namespace mln
