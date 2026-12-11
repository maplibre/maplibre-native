#include <mln/annotation/annotation_manager.hpp>
#include <mln/layermanager/layer_manager.hpp>
#include <mln/map/camera.hpp>
#include <mln/map/map.hpp>
#include <mln/map/map_impl.hpp>
#include <mln/map/transform.hpp>
#include <mln/map/vertical_perspective_projection.hpp>
#include <mln/math/angles.hpp>
#include <mln/math/log2.hpp>
#include <mln/renderer/renderer_frontend.hpp>
#include <mln/renderer/renderer_observer.hpp>
#include <mln/renderer/update_parameters.hpp>
#include <mln/storage/file_source_manager.hpp>
#include <mln/storage/resource.hpp>
#include <mln/storage/response.hpp>
#include <mln/style/observer.hpp>
#include <mln/style/projection_definition.hpp>
#include <mln/style/style_impl.hpp>
#include <mln/util/constants.hpp>
#include <mln/util/exception.hpp>
#include <mln/util/logging.hpp>
#include <mln/util/mapbox.hpp>
#include <mln/util/math.hpp>
#include <mln/util/tile_coordinate.hpp>
#include <mln/util/action_journal.hpp>

#include <array>
#include <limits>
#include <optional>
#include <utility>

namespace mln {

using namespace style;

Map::Map(RendererFrontend& frontend,
         MapObserver& observer,
         const MapOptions& mapOptions,
         const ResourceOptions& resourceOptions,
         const ClientOptions& clientOptions,
         const util::ActionJournalOptions& actionJournalOptions)
    : impl(std::make_unique<Impl>(frontend,
                                  observer,
                                  FileSourceManager::get()
                                      ? std::shared_ptr<FileSource>(FileSourceManager::get()->getFileSource(
                                            ResourceLoader, resourceOptions, clientOptions))
                                      : nullptr,
                                  mapOptions)) {
    if (actionJournalOptions.enabled()) {
        impl->actionJournal = std::make_unique<util::ActionJournal>(*this, actionJournalOptions);
    }
}

Map::Map(std::unique_ptr<Impl> impl_, const util::ActionJournalOptions& actionJournalOptions)
    : impl(std::move(impl_)) {
    if (actionJournalOptions.enabled()) {
        impl->actionJournal = std::make_unique<util::ActionJournal>(*this, actionJournalOptions);
    }
}

Map::~Map() {
    impl->actionJournal.reset();
}

void Map::renderStill(StillImageCallback callback) {
    if (!callback) {
        Log::Error(Event::General, "StillImageCallback not set");
        return;
    }

    if (impl->mode != MapMode::Static && impl->mode != MapMode::Tile) {
        callback(std::make_exception_ptr(util::MisuseException("Map is not in static or tile image render modes")));
        return;
    }

    if (impl->stillImageRequest) {
        callback(std::make_exception_ptr(util::MisuseException("Map is currently rendering an image")));
        return;
    }

    if (impl->style->impl->getLastError()) {
        callback(impl->style->impl->getLastError());
        return;
    }

    impl->stillImageRequest = std::make_unique<StillImageRequest>(std::move(callback));

    impl->onUpdate();
}

void Map::renderStill(const CameraOptions& camera, MapDebugOptions debugOptions, StillImageCallback callback) {
    impl->cameraMutated = true;
    impl->debugOptions = debugOptions;
    impl->transform.jumpTo(camera);
    renderStill(std::move(callback));
}

void Map::triggerRepaint() {
    impl->onUpdate();
}

// MARK: - Style

style::Style& Map::getStyle() {
    return *impl->style;
}

const style::Style& Map::getStyle() const {
    return *impl->style;
}

void Map::setStyle(std::unique_ptr<Style> style) {
    assert(style);
    impl->onStyleLoading();
    impl->style = std::move(style);
    if (LayerManager::annotationsEnabled) {
        impl->annotationManager.setStyle(*impl->style);
    }
}

// MARK: - Transitions

void Map::cancelTransitions() {
    impl->transform.cancelTransitions();
    impl->onUpdate();
}

void Map::setGestureInProgress(bool inProgress) {
    impl->transform.setGestureInProgress(inProgress);
    impl->onUpdate();
}

bool Map::isGestureInProgress() const {
    return impl->transform.isGestureInProgress();
}

bool Map::isRotating() const {
    return impl->transform.isRotating();
}

bool Map::isScaling() const {
    return impl->transform.isScaling();
}

bool Map::isPanning() const {
    return impl->transform.isPanning();
}

void Map::setGlobeFreeBearing(bool freeBearing) {
    impl->transform.setGlobeFreeBearing(freeBearing);
}

bool Map::isGlobeFreeBearing() const {
    return impl->transform.isGlobeFreeBearing();
}

// MARK: -

CameraOptions Map::getCameraOptions(const std::optional<EdgeInsets>& padding) const {
    return impl->transform.getCameraOptions(padding);
}

void Map::jumpTo(const CameraOptions& camera) {
    impl->jumpTo(camera);
}

void Map::easeTo(const CameraOptions& camera, const AnimationOptions& animation) {
    impl->cameraMutated = true;
    impl->transform.easeTo(camera, animation);
    impl->onUpdate();
}

void Map::flyTo(const CameraOptions& camera, const AnimationOptions& animation) {
    impl->cameraMutated = true;
    impl->transform.flyTo(camera, animation);
    impl->onUpdate();
}

void Map::moveBy(const ScreenCoordinate& point, const AnimationOptions& animation) {
    impl->cameraMutated = true;
    impl->transform.moveBy(point, animation);
    impl->onUpdate();
}

void Map::moveBy(const ScreenCoordinate& offset,
                 const std::optional<ScreenCoordinate>& anchor,
                 const AnimationOptions& animation) {
    impl->cameraMutated = true;
    impl->transform.moveBy(offset, anchor, animation);
    impl->onUpdate();
}

void Map::pitchBy(double pitch, const AnimationOptions& animation) {
    easeTo(CameraOptions().withPitch(util::rad2deg(impl->transform.getPitch()) - pitch), animation);
}

void Map::scaleBy(double scale, const std::optional<ScreenCoordinate>& anchor, const AnimationOptions& animation) {
    const double zoom = impl->transform.getZoom() + impl->transform.getState().scaleZoom(scale);
    easeTo(CameraOptions().withZoom(zoom).withAnchor(anchor), animation);
}

void Map::rotateBy(const ScreenCoordinate& first, const ScreenCoordinate& second, const AnimationOptions& animation) {
    impl->cameraMutated = true;
    impl->transform.rotateBy(first, second, animation);
    impl->onUpdate();
}

CameraOptions Map::cameraForLatLngBounds(const LatLngBounds& bounds,
                                         const EdgeInsets& padding,
                                         const std::optional<double>& bearing,
                                         const std::optional<double>& pitch) const {
    return cameraForLatLngs(
        {
            bounds.northwest(),
            bounds.southwest(),
            bounds.southeast(),
            bounds.northeast(),
        },
        padding,
        bearing,
        pitch);
}

namespace {

CameraOptions cameraForLatLngsOnScreen(const std::vector<LatLng>& latLngs,
                                       const Transform& transform,
                                       const EdgeInsets& padding) {
    Size size = transform.getState().getSize();
    // Calculate the bounds of the possibly rotated shape with respect to the viewport.
    ScreenCoordinate nePixel = {-INFINITY, -INFINITY};
    ScreenCoordinate swPixel = {INFINITY, INFINITY};
    for (LatLng latLng : latLngs) {
        ScreenCoordinate pixel = transform.latLngToScreenCoordinate(latLng);
        swPixel.x = std::min(swPixel.x, pixel.x);
        nePixel.x = std::max(nePixel.x, pixel.x);
        swPixel.y = std::min(swPixel.y, pixel.y);
        nePixel.y = std::max(nePixel.y, pixel.y);
    }
    double width = nePixel.x - swPixel.x;
    double height = nePixel.y - swPixel.y;

    // Calculate the zoom level.
    double minScale = INFINITY;
    if (width > 0 || height > 0) {
        double scaleX = static_cast<double>(size.width) / width;
        double scaleY = static_cast<double>(size.height) / height;
        scaleX -= (padding.left() + padding.right()) / width;
        scaleY -= (padding.top() + padding.bottom()) / height;
        minScale = util::min(scaleX, scaleY);
    }

    double zoom = transform.getZoom();
    if (minScale > 0) {
        zoom = util::clamp(
            zoom + util::log2(minScale), transform.getState().getMinZoom(), transform.getState().getMaxZoom());
    } else {
        Log::Error(Event::General,
                   "Unable to calculate appropriate zoom level for bounds. Vertical "
                   "or horizontal padding is greater "
                   "than map's height or width.");
    }

    // Calculate the center point of a virtual bounds that is extended in all directions by padding.
    ScreenCoordinate centerPixel = nePixel + swPixel;
    centerPixel /= 2.0;

    return CameraOptions()
        .withCenter(transform.screenCoordinateToLatLng(centerPixel))
        .withPadding(padding)
        .withZoom(zoom);
}

// GL JS `solveVectorScale`: how much to scale the globe for a surface point to land on `target` along one clip
// axis, or nothing when the equation degenerates. Zooming out also moves the camera along `toCenter`, so the point
// solved for is `vector * t + toCenter * (1 - t)`.
std::optional<double> globeScaleForClipTarget(
    const vec3& vector, const vec3& toCenter, const mat4& projection, bool xAxis, double target) {
    const std::array<double, 4> column =
        xAxis ? std::array<double, 4>{projection[0], projection[4], projection[8], projection[12]}
              : std::array<double, 4>{projection[1], projection[5], projection[9], projection[13]};
    const std::array<double, 4> columnZ = {projection[3], projection[7], projection[11], projection[15]};

    const double vectorDot = vector[0] * column[0] + vector[1] * column[1] + vector[2] * column[2];
    const double vectorDotZ = vector[0] * columnZ[0] + vector[1] * columnZ[1] + vector[2] * columnZ[2];
    const double toCenterDot = toCenter[0] * column[0] + toCenter[1] * column[1] + toCenter[2] * column[2];
    const double toCenterDotZ = toCenter[0] * columnZ[0] + toCenter[1] * columnZ[1] + toCenter[2] * columnZ[2];

    if (toCenterDot + target * vectorDotZ == vectorDot + target * toCenterDotZ ||
        columnZ[3] * (vectorDot - toCenterDot) + column[3] * (toCenterDotZ - vectorDotZ) + vectorDot * toCenterDotZ ==
            toCenterDot * vectorDotZ) {
        return std::nullopt;
    }
    return (toCenterDot + column[3] - target * toCenterDotZ - target * columnZ[3]) /
           (toCenterDot - vectorDot - target * toCenterDotZ + target * vectorDotZ);
}

void keepSmallestScale(double& smallest, const std::optional<double>& candidate) {
    if (candidate && *candidate >= 0 && *candidate < smallest) {
        smallest = *candidate;
    }
}

// GL JS `VerticalPerspectiveCameraHelper.cameraForBoxAndBearing`: fit the flat world first, then scale the globe
// until every corner and edge midpoint of the bounds is inside the padded viewport, with no pitch.
CameraOptions cameraForLatLngsOnGlobe(const std::vector<LatLng>& latLngs,
                                      const Transform& transform,
                                      const EdgeInsets& padding) {
    Transform flat(transform.getState());
    flat.setProjectionDefinition(ProjectionDefinition(ProjectionType::Mercator));
    flat.jumpTo(CameraOptions().withPitch(0.0).withRoll(0.0));
    CameraOptions fit = cameraForLatLngsOnScreen(latLngs, flat, padding);
    if (!fit.center || !fit.zoom) {
        return fit;
    }

    // Solve with the padding the returned camera is shown with.
    Transform globe(transform.getState());
    globe.jumpTo(
        CameraOptions().withCenter(fit.center).withZoom(fit.zoom).withPadding(padding).withPitch(0.0).withRoll(0.0));
    const TransformState& state = globe.getState();
    const mat4& matrix = state.getGlobeViewProjectionMatrix();
    const Size size = state.getSize();
    const double left = padding.left() / size.width * 2.0 - 1.0;
    const double right = (size.width - padding.right()) / size.width * 2.0 - 1.0;
    const double top = padding.top() / size.height * -2.0 + 1.0;
    const double bottom = (size.height - padding.bottom()) / size.height * -2.0 + 1.0;

    LatLngBounds bounds = LatLngBounds::empty();
    for (const LatLng& latLng : latLngs) {
        bounds.extend(latLng);
    }
    const double west = bounds.west();
    const double east = bounds.east();
    const double north = bounds.north();
    const double south = bounds.south();
    const double midLongitude = west + VerticalPerspectiveProjection::differenceOfAnglesDegrees(west, east) * 0.5;
    const double midLatitude = north + VerticalPerspectiveProjection::differenceOfAnglesDegrees(north, south) * 0.5;
    const std::array<LatLng, 8> samples = {LatLng{north, west},
                                           LatLng{north, east},
                                           LatLng{south, west},
                                           LatLng{south, east},
                                           LatLng{midLatitude, east},
                                           LatLng{midLatitude, west},
                                           LatLng{north, midLongitude},
                                           LatLng{south, midLongitude}};
    const vec3 toCenter = VerticalPerspectiveProjection::surfaceVector(*fit.center);

    double smallest = std::numeric_limits<double>::infinity();
    for (const LatLng& sample : samples) {
        const vec3 vector = VerticalPerspectiveProjection::surfaceVector(sample);
        if (left < 0) {
            keepSmallestScale(smallest, globeScaleForClipTarget(vector, toCenter, matrix, true, left));
        }
        if (right > 0) {
            keepSmallestScale(smallest, globeScaleForClipTarget(vector, toCenter, matrix, true, right));
        }
        if (top > 0) {
            keepSmallestScale(smallest, globeScaleForClipTarget(vector, toCenter, matrix, false, top));
        }
        if (bottom < 0) {
            keepSmallestScale(smallest, globeScaleForClipTarget(vector, toCenter, matrix, false, bottom));
        }
    }
    if (!std::isfinite(smallest) || smallest == 0) {
        Log::Warning(Event::General, "Unable to fit the bounds on the globe; keeping the flat fit.");
        return fit;
    }
    return fit.withZoom(std::min(globe.getZoom() + state.scaleZoom(smallest), state.getMaxZoom()));
}

} // namespace

CameraOptions cameraForLatLngs(const std::vector<LatLng>& latLngs,
                               const Transform& transform,
                               const EdgeInsets& padding) {
    if (latLngs.empty()) {
        return {};
    }
    return transform.getState().isGlobeRendering() ? cameraForLatLngsOnGlobe(latLngs, transform, padding)
                                                   : cameraForLatLngsOnScreen(latLngs, transform, padding);
}

CameraOptions Map::cameraForLatLngs(const std::vector<LatLng>& latLngs,
                                    const EdgeInsets& padding,
                                    const std::optional<double>& bearing,
                                    const std::optional<double>& pitch) const {
    if (!bearing && !pitch) {
        return mln::cameraForLatLngs(latLngs, impl->transform, padding);
    }

    Transform transform(impl->transform.getState());

    if (bearing || pitch) {
        transform.jumpTo(CameraOptions().withBearing(bearing).withPitch(pitch));
    }

    return mln::cameraForLatLngs(latLngs, transform, padding)
        .withBearing(util::rad2deg(-transform.getBearing()))
        .withPitch(util::rad2deg(transform.getPitch()));
}

CameraOptions Map::cameraForGeometry(const Geometry<double>& geometry,
                                     const EdgeInsets& padding,
                                     const std::optional<double>& bearing,
                                     const std::optional<double>& pitch) const {
    std::vector<LatLng> latLngs;
    forEachPoint(geometry, [&](const Point<double>& pt) { latLngs.emplace_back(pt.y, pt.x); });
    return cameraForLatLngs(latLngs, padding, bearing, pitch);
}

namespace {
/// GL JS's globe bounds: the farthest of eight edge points on each side of the center, where points off the planet
/// fall on its horizon, widened to every longitude when a pole is on screen.
LatLngBounds globeBounds(const Transform& transform) {
    const auto width = static_cast<double>(transform.getState().getSize().width);
    const auto height = static_cast<double>(transform.getState().getSize().height);
    const LatLng center = transform.getLatLng();
    double west = 0;
    double east = 0;
    double south = 0;
    double north = 0;
    for (const ScreenCoordinate& point : std::array<ScreenCoordinate, 8>{{{0, 0},
                                                                          {width / 2, 0},
                                                                          {width, 0},
                                                                          {width, height / 2},
                                                                          {width, height},
                                                                          {width / 2, height},
                                                                          {0, height},
                                                                          {0, height / 2}}}) {
        const LatLng latLng = transform.screenCoordinateToLatLng(point);
        const double longitude = VerticalPerspectiveProjection::differenceOfAnglesDegrees(center.longitude(),
                                                                                          latLng.longitude());
        const double latitude = VerticalPerspectiveProjection::differenceOfAnglesDegrees(center.latitude(),
                                                                                         latLng.latitude());
        west = std::min(west, longitude);
        east = std::max(east, longitude);
        south = std::min(south, latitude);
        north = std::max(north, latitude);
    }
    west += center.longitude();
    east += center.longitude();
    south += center.latitude();
    north += center.latitude();

    const auto onScreen = [&](const LatLng& pole) {
        // In front of the camera and inside its depth range, as GL JS's isSurfacePointOnScreen asks.
        vec4 clip;
        VerticalPerspectiveProjection::latLngToScreenCoordinate(transform.getState(), pole, clip);
        if (clip[3] <= 0 || std::abs(clip[2] / clip[3]) >= 1) {
            return false;
        }
        const ScreenCoordinate point = transform.latLngToScreenCoordinate(pole);
        return !transform.getState().isLocationOccluded(pole) && point.x > 0 && point.x < width && point.y > 0 &&
               point.y < height;
    };
    if (onScreen({90, 0})) {
        north = 90;
        west = -180;
        east = 180;
    }
    if (onScreen({-90, 0})) {
        south = -90;
        west = -180;
        east = 180;
    }
    return LatLngBounds::hull({south, west}, {north, east});
}
} // namespace

LatLngBounds Map::latLngBoundsForCamera(const CameraOptions& camera) const {
    Transform shallow{impl->transform.getState()};
    Size size = shallow.getState().getSize();

    shallow.jumpTo(camera);
    if (shallow.getState().isGlobeRendering()) {
        return globeBounds(shallow);
    }
    return LatLngBounds::hull(
        shallow.screenCoordinateToLatLng({}),
        shallow.screenCoordinateToLatLng({static_cast<double>(size.width), static_cast<double>(size.height)}));
}

LatLngBounds Map::latLngBoundsForCameraUnwrapped(const CameraOptions& camera) const {
    Transform shallow{impl->transform.getState()};
    Size size = shallow.getState().getSize();

    shallow.jumpTo(camera);
    if (shallow.getState().isGlobeRendering()) {
        return globeBounds(shallow);
    }
    LatLng nw = shallow.screenCoordinateToLatLng({});
    LatLng se = shallow.screenCoordinateToLatLng({static_cast<double>(size.width), static_cast<double>(size.height)});
    LatLng ne = shallow.screenCoordinateToLatLng({static_cast<double>(size.width), 0.0});
    LatLng sw = shallow.screenCoordinateToLatLng({0.0, static_cast<double>(size.height)});
    LatLng center = shallow.screenCoordinateToLatLng(
        {static_cast<double>(size.width) / 2, static_cast<double>(size.height) / 2});
    nw.unwrapForShortestPath(center);
    se.unwrapForShortestPath(center);
    ne.unwrapForShortestPath(center);
    sw.unwrapForShortestPath(center);
    LatLngBounds bounds = LatLngBounds::hull(nw, se);
    bounds.extend(ne);
    bounds.extend(sw);
    bounds.extend(center);
    return bounds;
}

// MARK: - Bounds

void Map::setBounds(const BoundOptions& options) {
    bool changeCamera = false;
    CameraOptions cameraOptions;

    if (options.bounds) {
        changeCamera = true;
        impl->transform.setLatLngBounds(*options.bounds);
    }

    if (options.minZoom) {
        impl->transform.setMinZoom(*options.minZoom);
        // On the globe the lowest zoom falls with latitude; on Mercator it is the minimum.
        const TransformState& state = impl->transform.getState();
        const double latitudeTerm = state.getMinZoomAtLatitude(state.getLatLng().latitude()) - state.getMinZoom();
        const double minZoom = *options.minZoom + latitudeTerm;
        if (impl->transform.getZoom() < minZoom) {
            changeCamera = true;
            cameraOptions.withZoom(minZoom);
        }
    }

    if (options.maxZoom) {
        impl->transform.setMaxZoom(*options.maxZoom);
        if (impl->transform.getZoom() > *options.maxZoom) {
            changeCamera = true;
            cameraOptions.withZoom(options.maxZoom);
        }
    }

    if (options.maxPitch) {
        impl->transform.setMaxPitch(*options.maxPitch);
        if (impl->transform.getPitch() > impl->transform.getState().getMaxPitch()) {
            changeCamera = true;
            cameraOptions.withPitch(options.maxPitch);
        }
    }

    if (options.minPitch) {
        impl->transform.setMinPitch(*options.minPitch);
        if (impl->transform.getPitch() < impl->transform.getState().getMinPitch()) {
            changeCamera = true;
            cameraOptions.withPitch(options.minPitch);
        }
    }

    if (changeCamera) {
        jumpTo(cameraOptions);
    }
}

BoundOptions Map::getBounds() const {
    return BoundOptions()
        .withLatLngBounds(impl->transform.getState().getLatLngBounds())
        .withMinZoom(impl->transform.getState().getMinZoom())
        .withMaxZoom(impl->transform.getState().getMaxZoom())
        .withMinPitch(util::rad2deg(impl->transform.getState().getMinPitch()))
        .withMaxPitch(util::rad2deg(impl->transform.getState().getMaxPitch()));
}

// MARK: - Map options

void Map::setSize(const Size size) {
    impl->transform.resize(size);
    impl->onUpdate();
}

void Map::setFrustumOffset(const EdgeInsets& frustumOffset) {
    impl->transform.setFrustumOffset(frustumOffset);
    impl->onUpdate();
}

EdgeInsets Map::getFrustumOffset() {
    return impl->transform.getFrustumOffset();
}

void Map::setNorthOrientation(NorthOrientation orientation) {
    impl->transform.setNorthOrientation(orientation);
    impl->onUpdate();
}

void Map::setConstrainMode(mln::ConstrainMode mode) {
    impl->transform.setConstrainMode(mode);
    impl->onUpdate();
}

void Map::setViewportMode(mln::ViewportMode mode) {
    impl->transform.setViewportMode(mode);
    impl->onUpdate();
}

MapOptions Map::getMapOptions() const {
    return std::move(MapOptions()
                         .withMapMode(impl->mode)
                         .withConstrainMode(impl->transform.getConstrainMode())
                         .withViewportMode(impl->transform.getViewportMode())
                         .withCrossSourceCollisions(impl->crossSourceCollisions)
                         .withNorthOrientation(impl->transform.getNorthOrientation())
                         .withSize(impl->transform.getState().getSize())
                         .withPixelRatio(impl->pixelRatio));
}

// MARK: - Projection mode

void Map::setProjectionMode(const ProjectionMode& options) {
    impl->transform.setProjectionMode(options);
    impl->onUpdate();
}

ProjectionMode Map::getProjectionMode() const {
    return impl->transform.getProjectionMode();
}

// MARK: - Projection

ScreenCoordinate Map::pixelForLatLng(const LatLng& latLng) const {
    return impl->transform.latLngToScreenCoordinate(impl->transform.getState().latLngNearCenter(latLng));
}

LatLng Map::latLngForPixel(const ScreenCoordinate& pixel, LatLng::WrapMode wrapMode) const {
    return impl->transform.screenCoordinateToLatLng(pixel, wrapMode);
}

bool Map::isLocationOccluded(const LatLng& latLng) const {
    return impl->transform.isLocationOccluded(latLng);
}

bool Map::isGlobeRendering() const {
    return impl->transform.getState().isGlobeRendering();
}

std::vector<ScreenCoordinate> Map::pixelsForLatLngs(const std::vector<LatLng>& latLngs) const {
    std::vector<ScreenCoordinate> ret;
    ret.reserve(latLngs.size());
    for (const auto& latLng : latLngs) {
        ret.emplace_back(pixelForLatLng(latLng));
    }
    return ret;
}

std::vector<LatLng> Map::latLngsForPixels(const std::vector<ScreenCoordinate>& screenCoords,
                                          LatLng::WrapMode wrapMode) const {
    std::vector<LatLng> ret;
    ret.reserve(screenCoords.size());
    for (const auto& point : screenCoords) {
        ret.emplace_back(latLngForPixel(point, wrapMode));
    }
    return ret;
}

// MARK: - Transform

TransformState Map::getTransformState() const {
    return impl->transform.getState();
}
TransformState Map::getTransfromState() const {
    return getTransformState();
}

// MARK: - Annotations

void Map::addAnnotationImage(std::unique_ptr<style::Image> image) {
    if (LayerManager::annotationsEnabled) {
        impl->annotationManager.addImage(std::move(image));
    }
}

void Map::removeAnnotationImage(const std::string& id) {
    if (LayerManager::annotationsEnabled) {
        impl->annotationManager.removeImage(id);
    }
}

double Map::getTopOffsetPixelsForAnnotationImage(const std::string& id) {
    if (LayerManager::annotationsEnabled) {
        return impl->annotationManager.getTopOffsetPixelsForImage(id);
    }
    return 0.0;
}

AnnotationID Map::addAnnotation(const Annotation& annotation) {
    if (LayerManager::annotationsEnabled) {
        auto result = impl->annotationManager.addAnnotation(annotation);
        impl->onUpdate();
        return result;
    }
    return 0;
}

void Map::updateAnnotation(AnnotationID id, const Annotation& annotation) {
    if (LayerManager::annotationsEnabled) {
        if (impl->annotationManager.updateAnnotation(id, annotation)) {
            impl->onUpdate();
        }
    }
}

void Map::removeAnnotation(AnnotationID annotation) {
    if (LayerManager::annotationsEnabled) {
        impl->annotationManager.removeAnnotation(annotation);
        impl->onUpdate();
    }
}

// MARK: - Toggles

void Map::setDebug(MapDebugOptions debugOptions) {
    impl->debugOptions = debugOptions;
    impl->onUpdate();
}

MapDebugOptions Map::getDebug() const {
    return impl->debugOptions;
}

bool Map::isRenderingStatsViewEnabled() const {
    return impl->isRenderingStatsViewEnabled();
}

void Map::enableRenderingStatsView(bool value) {
    impl->enableRenderingStatsView(value);
}

void Map::setPrefetchZoomDelta(uint8_t delta) {
    if (impl->prefetchZoomDelta == delta) return;
    impl->prefetchZoomDelta = delta;
    impl->onUpdate();
}

uint8_t Map::getPrefetchZoomDelta() const {
    return impl->prefetchZoomDelta;
}

bool Map::isFullyLoaded() const {
    return impl->style->impl->isLoaded() && impl->rendererFullyLoaded;
}

void Map::dumpDebugLogs() const {
    Log::Info(Event::General,
              "----------------------------------------------------------------------"
              "----------");
    impl->style->impl->dumpDebugLogs();
    Log::Info(Event::General,
              "----------------------------------------------------------------------"
              "----------");
}

void Map::setFreeCameraOptions(const FreeCameraOptions& camera) {
    impl->transform.setFreeCameraOptions(camera);
    impl->cameraMutated = true;
    impl->onUpdate();
}

FreeCameraOptions Map::getFreeCameraOptions() const {
    return impl->transform.getFreeCameraOptions();
}

void Map::setTileLodMinRadius(double radius) {
    if (impl->tileLodMinRadius == radius) return;
    impl->tileLodMinRadius = radius;
    impl->onUpdate();
}

double Map::getTileLodMinRadius() const {
    return impl->tileLodMinRadius;
}

void Map::setTileLodScale(double scale) {
    if (impl->tileLodScale == scale) return;
    impl->tileLodScale = scale;
    impl->onUpdate();
}

double Map::getTileLodScale() const {
    return impl->tileLodScale;
}

void Map::setTileLodPitchThreshold(double threshold) {
    if (impl->tileLodPitchThreshold == threshold) return;
    impl->tileLodPitchThreshold = threshold;
    impl->onUpdate();
}

double Map::getTileLodPitchThreshold() const {
    return impl->tileLodPitchThreshold;
}

void Map::setTileLodZoomShift(double shift) {
    if (impl->tileLodZoomShift == shift) return;
    impl->tileLodZoomShift = shift;
    impl->onUpdate();
}

double Map::getTileLodZoomShift() const {
    return impl->tileLodZoomShift;
}

void Map::setTileLodMode(TileLodMode mode) {
    if (impl->tileLodMode == mode) return;
    impl->tileLodMode = mode;
    impl->onUpdate();
}

TileLodMode Map::getTileLodMode() const {
    return impl->tileLodMode;
}

ClientOptions Map::getClientOptions() const {
    return impl->fileSource ? impl->fileSource->getClientOptions() : ClientOptions();
}

const std::unique_ptr<util::ActionJournal>& Map::getActionJournal() {
    return impl->actionJournal;
}

void Map::setCaptureRenderedFeatureInfo(bool capture) {
    impl->captureRenderedFeatures = capture;
}

bool Map::captureRenderedFeatureInfo() const {
    return impl->captureRenderedFeatures;
}

void Map::setCaptureRenderedFeatureProperties(RenderedFeatureProperties properties) {
    impl->renderedFeatureProperties = std::move(properties);
}

RenderedFeatureProperties Map::getCaptureRenderedFeatureProperties() const {
    return impl->renderedFeatureProperties;
}

void Map::getRenderedFeatures(const std::optional<std::string>& featureId,
                              const std::optional<std::string>& layerId,
                              const std::optional<std::string>& sourceId,
                              const std::function<bool(const std::string&, const FeatureInfo&)>& result) const {
    const auto stats = impl->lastFrameStats;
    if (!stats || stats->frameRenderedFeatures.empty()) {
        return;
    }

    const auto& features = stats->frameRenderedFeatures;

    using LayerFeaturesMap = gfx::RenderingStats::LayerFeaturesMap;
    const auto searchFeatures = [&](const LayerFeaturesMap& features_) {
        for (const auto& [fId, fInfo] : features_) {
            if ((!featureId || fId == *featureId) && !result(fId, fInfo)) {
                return false;
            }
        }
        return true;
    };

    if (sourceId && layerId) {
        // Both source and layer are specified, look for an exact match
        if (auto it = features.find({.sourceID = *sourceId, .layerID = *layerId}); it != features.end()) {
            searchFeatures(it->second);
        }
    } else {
        // Linear search for matching items
        for (const auto& [sourceLayerId, layerFeaturesMap] : features) {
            if ((!sourceId || sourceLayerId.sourceID == *sourceId) && (!layerId || sourceLayerId.layerID == *layerId)) {
                if (!searchFeatures(layerFeaturesMap)) {
                    break;
                }
            }
        }
    }
}

std::size_t Map::getRenderedFeatureCount(const std::optional<std::string>& featureId,
                                         const std::optional<std::string>& layerId,
                                         const std::optional<std::string>& sourceId,
                                         std::size_t limit) const {
    std::size_t count = 0;
    getRenderedFeatures(
        featureId, layerId, sourceId, [&](const std::string&, const FeatureInfo&) { return (++count < limit); });
    return count;
}

const Map::FrameRenderedFeaturesMap& Map::getRenderedFeatures() const {
    static const Map::FrameRenderedFeaturesMap emptyFeatures{};
    return impl->lastFrameStats ? impl->lastFrameStats->frameRenderedFeatures : emptyFeatures;
}

} // namespace mln
