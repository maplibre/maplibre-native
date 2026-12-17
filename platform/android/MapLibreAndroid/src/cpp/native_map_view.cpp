#include "native_map_view.hpp"

#include <mln/map/map_options.hpp>
#include <mln/map/map.hpp>
#include <mln/math/minmax.hpp>
#include <mln/renderer/query.hpp>
#include <mln/style/filter.hpp>
#include <mln/style/image.hpp>
#include <mln/style/style.hpp>
#include <mln/style/terrain.hpp>
#include <mln/util/action_journal.hpp>
#include <mln/util/constants.hpp>
#include <mln/util/event.hpp>
#include <mln/util/exception.hpp>
#include <mln/util/geo.hpp>
#include <mln/util/image.hpp>
#include <mln/util/logging.hpp>
#include <mln/util/platform.hpp>
#include <mln/util/projection.hpp>

// Java -> C++ conversion
#include <mln/style/conversion/filter.hpp>
#include <mln/style/conversion_impl.hpp>

// C++ -> Java conversion
#include "conversion/collection.hpp"
#include "style/conversion/filter.hpp"
#include "geojson/feature.hpp"
#include "gson/json_object.hpp"
#include "rendering_stats.hpp"

#include "android_renderer_frontend.hpp"
#include "attach_env.hpp"
#include "bitmap.hpp"
#include "file_source.hpp"
#include "geometry/lat_lng_bounds.hpp"
#include "jni.hpp"
#include "map_renderer.hpp"
#include "map/camera_position.hpp"
#include "map/image.hpp"
#include "style/light.hpp"
#include "tile/tile_operation.hpp"

#include <jni/jni.hpp>

#include <sys/system_properties.h>

#include <android/native_window_jni.h>

#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <ctime>
#include <limits>
#include <optional>

namespace mln::android {

namespace {
template <typename TReturn>
TReturn withNativePeer(
    jni::WeakReference<jni::Object<NativeMapView>>& weakPeer,
    TReturn defaultValue,
    std::function<TReturn(jni::JNIEnv&, const jni::Class<NativeMapView>&, const jni::Object<NativeMapView>&)> f) {
    auto env = android::AttachEnv();
    if (const auto peer = weakPeer.get(*env)) {
        return f(*env, jni::Class<NativeMapView>::Singleton(*env), peer);
    }
    return defaultValue;
}
void withNativePeer(
    jni::WeakReference<jni::Object<NativeMapView>>& weakPeer,
    std::function<void(jni::JNIEnv&, const jni::Class<NativeMapView>&, const jni::Object<NativeMapView>&)> f) {
    auto env = android::AttachEnv();
    if (const auto peer = weakPeer.get(*env)) {
        f(*env, jni::Class<NativeMapView>::Singleton(*env), peer);
    }
}
} // namespace

NativeMapView::NativeMapView(jni::JNIEnv& _env,
                             const jni::Object<NativeMapView>& _obj,
                             const jni::Object<FileSource>& jFileSource,
                             const jni::Object<MapRenderer>& jMapRenderer,
                             const jni::Object<NativeMapOptions>& jNativeMapOptions)
    : javaPeer(_env, _obj),
      mapRenderer(MapRenderer::getNativePeer(_env, jMapRenderer)),
      pixelRatio(NativeMapOptions::pixelRatio(_env, jNativeMapOptions)) {
    // Get a reference to the JavaVM for callbacks
    if (_env.GetJavaVM(&vm) < 0) {
        _env.ExceptionDescribe();
        return;
    }

    mapRenderer.SetAsyncRendererCleanup(NativeMapOptions::asyncRendererCleanup(_env, jNativeMapOptions));

    // Create a renderer frontend
    rendererFrontend = AndroidRendererFrontend::create(_env, jMapRenderer);

    // Create Map options
    MapOptions options;
    options.withMapMode(MapMode::Continuous)
        .withSize(mln::Size{static_cast<uint32_t>(width), static_cast<uint32_t>(height)})
        .withPixelRatio(pixelRatio)
        .withConstrainMode(ConstrainMode::HeightOnly)
        .withViewportMode(ViewportMode::Default)
        .withCrossSourceCollisions(NativeMapOptions::crossSourceCollisions(_env, jNativeMapOptions))
        .withFastPFOREnabled(NativeMapOptions::fastPFOREnabled(_env, jNativeMapOptions));

    // Create the core map
    map = std::make_unique<mln::Map>(*rendererFrontend,
                                     *this,
                                     options,
                                     mln::android::FileSource::getSharedResourceOptions(_env, jFileSource),
                                     mln::android::FileSource::getSharedClientOptions(_env, jFileSource),
                                     mln::android::NativeMapOptions::getActionJournalOptions(_env, jNativeMapOptions));
}

/**
 * Called through NativeMapView#destroy()
 */
NativeMapView::~NativeMapView() {
    map.reset();
    vm = nullptr;
}

void NativeMapView::onCameraWillChange(MapObserver::CameraChangeMode mode) {
    assert(vm != nullptr);
    withNativePeer(javaPeer, [=](auto& env, const jni::Class<NativeMapView>& cls, const auto& peer) {
        static const auto onCameraWillChange = cls.GetMethod<void(jboolean)>(env, "onCameraWillChange");
        peer.Call(env, onCameraWillChange, static_cast<jboolean>(mode != MapObserver::CameraChangeMode::Immediate));
    });
}

void NativeMapView::onCameraIsChanging() {
    assert(vm != nullptr);
    withNativePeer(javaPeer, [](auto& env, const jni::Class<NativeMapView>& cls, const auto& peer) {
        static const auto onCameraIsChanging = cls.GetMethod<void()>(env, "onCameraIsChanging");
        peer.Call(env, onCameraIsChanging);
    });
}

void NativeMapView::onCameraDidChange(MapObserver::CameraChangeMode mode) {
    assert(vm != nullptr);
    withNativePeer(javaPeer, [=](auto& env, const jni::Class<NativeMapView>& cls, const auto& peer) {
        static const auto onCameraDidChange = cls.GetMethod<void(jboolean)>(env, "onCameraDidChange");
        peer.Call(env, onCameraDidChange, static_cast<jboolean>(mode != MapObserver::CameraChangeMode::Immediate));
    });
}

void NativeMapView::onWillStartLoadingMap() {
    assert(vm != nullptr);
    withNativePeer(javaPeer, [](auto& env, const jni::Class<NativeMapView>& cls, const auto& peer) {
        static const auto onWillStartLoadingMap = cls.GetMethod<void()>(env, "onWillStartLoadingMap");
        peer.Call(env, onWillStartLoadingMap);
    });
}

void NativeMapView::onDidFinishLoadingMap() {
    assert(vm != nullptr);
    withNativePeer(javaPeer, [](auto& env, const jni::Class<NativeMapView>& cls, const auto& peer) {
        static const auto onDidFinishLoadingMap = cls.GetMethod<void()>(env, "onDidFinishLoadingMap");
        peer.Call(env, onDidFinishLoadingMap);
    });
}

void NativeMapView::onDidFailLoadingMap(MapLoadError, const std::string& error) {
    assert(vm != nullptr);
    withNativePeer(javaPeer, [&](auto& env, const jni::Class<NativeMapView>& cls, const auto& peer) {
        static const auto onDidFailLoadingMap = cls.GetMethod<void(jni::String)>(env, "onDidFailLoadingMap");
        peer.Call(env, onDidFailLoadingMap, jni::Make<jni::String>(env, error));
    });
}

void NativeMapView::onWillStartRenderingFrame() {
    assert(vm != nullptr);
    withNativePeer(javaPeer, [](auto& env, const jni::Class<NativeMapView>& cls, const auto& peer) {
        static const auto onWillStartRenderingFrame = cls.GetMethod<void()>(env, "onWillStartRenderingFrame");
        peer.Call(env, onWillStartRenderingFrame);
    });
}

void NativeMapView::onDidFinishRenderingFrame(const MapObserver::RenderFrameStatus& status) {
    assert(vm != nullptr);
    withNativePeer(javaPeer, [&](auto& env, const jni::Class<NativeMapView>& cls, const auto& peer) {
        static const auto onDidFinishRenderingFrame = cls.GetMethod<void(jboolean, jni::Object<RenderingStats>)>(
            env, "onDidFinishRenderingFrame");
        if (!renderingStats) {
            renderingStats = jni::NewGlobal(env, RenderingStats::Create(env));
            if (!renderingStats) {
                return;
            }
        }

        RenderingStats::Update(env, renderingStats, *status.renderingStats);

        peer.Call(env,
                  onDidFinishRenderingFrame,
                  static_cast<jboolean>(status.mode != MapObserver::RenderMode::Partial),
                  renderingStats);
    });
}

void NativeMapView::onWillStartRenderingMap() {
    assert(vm != nullptr);
    withNativePeer(javaPeer, [](auto& env, const jni::Class<NativeMapView>& cls, const auto& peer) {
        static const auto onWillStartRenderingMap = cls.GetMethod<void()>(env, "onWillStartRenderingMap");
        peer.Call(env, onWillStartRenderingMap);
    });
}

void NativeMapView::onDidFinishRenderingMap(MapObserver::RenderMode mode) {
    assert(vm != nullptr);
    withNativePeer(javaPeer, [=](auto& env, const jni::Class<NativeMapView>& cls, const auto& peer) {
        static const auto onDidFinishRenderingMap = cls.GetMethod<void(jboolean)>(env, "onDidFinishRenderingMap");
        peer.Call(env, onDidFinishRenderingMap, static_cast<jboolean>(mode != MapObserver::RenderMode::Partial));
    });
}

void NativeMapView::onDidBecomeIdle() {
    assert(vm != nullptr);
    withNativePeer(javaPeer, [=](auto& env, const jni::Class<NativeMapView>& cls, const auto& peer) {
        static const auto onDidBecomeIdle = cls.GetMethod<void()>(env, "onDidBecomeIdle");
        peer.Call(env, onDidBecomeIdle);
    });
}

void NativeMapView::onDidFinishLoadingStyle() {
    assert(vm != nullptr);
    withNativePeer(javaPeer, [=](auto& env, const jni::Class<NativeMapView>& cls, const auto& peer) {
        static const auto onDidFinishLoadingStyle = cls.GetMethod<void()>(env, "onDidFinishLoadingStyle");
        peer.Call(env, onDidFinishLoadingStyle);
    });
}

void NativeMapView::onSourceChanged(mln::style::Source& source) {
    assert(vm != nullptr);
    withNativePeer(javaPeer, [&](auto& env, const jni::Class<NativeMapView>& cls, const auto& peer) {
        static const auto onSourceChanged = cls.GetMethod<void(jni::String)>(env, "onSourceChanged");
        peer.Call(env, onSourceChanged, jni::Make<jni::String>(env, source.getID()));
    });
}

void NativeMapView::onStyleImageMissing(const std::string& imageId) {
    assert(vm != nullptr);
    withNativePeer(javaPeer, [&](auto& env, const jni::Class<NativeMapView>& cls, const auto& peer) {
        static const auto onStyleImageMissing = cls.GetMethod<void(jni::String)>(env, "onStyleImageMissing");
        peer.Call(env, onStyleImageMissing, jni::Make<jni::String>(env, imageId));
    });
}

bool NativeMapView::onCanRemoveUnusedStyleImage(const std::string& imageId) {
    assert(vm != nullptr);
    return withNativePeer<bool>(javaPeer, true, [&](auto& env, const jni::Class<NativeMapView>& cls, const auto& peer) {
        static const auto onCanRemoveUnusedStyleImage = cls.GetMethod<jboolean(jni::String)>(
            env, "onCanRemoveUnusedStyleImage");
        return peer.Call(env, onCanRemoveUnusedStyleImage, jni::Make<jni::String>(env, imageId));
    });
}

// JNI Methods //

void NativeMapView::resizeView(jni::JNIEnv&, int w, int h) {
    width = util::max(64, w);
    height = util::max(64, h);
    map->setSize({static_cast<uint32_t>(width), static_cast<uint32_t>(height)});
}

jni::Local<jni::String> NativeMapView::getStyleUrl(jni::JNIEnv& env) {
    return jni::Make<jni::String>(env, map->getStyle().getURL());
}

void NativeMapView::setStyleUrl(jni::JNIEnv& env, const jni::String& url) {
    map->getStyle().loadURL(jni::Make<std::string>(env, url));
}

jni::Local<jni::String> NativeMapView::getStyleJson(jni::JNIEnv& env) {
    return jni::Make<jni::String>(env, map->getStyle().getJSON());
}

void NativeMapView::setStyleJson(jni::JNIEnv& env, const jni::String& json) {
    map->getStyle().loadJSON(jni::Make<std::string>(env, json));
}

void NativeMapView::setLatLngBounds(jni::JNIEnv& env, const jni::Object<mln::android::LatLngBounds>& jBounds) {
    mln::BoundOptions bounds;
    if (jBounds) {
        bounds.withLatLngBounds(mln::android::LatLngBounds::getLatLngBounds(env, jBounds));
    } else {
        bounds.withLatLngBounds(mln::LatLngBounds());
    }
    map->setBounds(bounds);
}

void NativeMapView::cancelTransitions(jni::JNIEnv&) {
    map->cancelTransitions();
}

void NativeMapView::setGestureInProgress(jni::JNIEnv&, jni::jboolean inProgress) {
    map->setGestureInProgress(inProgress);
}

void NativeMapView::moveBy(jni::JNIEnv&, jni::jdouble dx, jni::jdouble dy, jni::jlong duration) {
    mln::AnimationOptions animationOptions;
    if (duration > 0) {
        animationOptions.duration.emplace(mln::Milliseconds(duration));
        animationOptions.easing.emplace(mln::util::UnitBezier{0.1, 0.4, 0.35, 1.0});
    }
    map->moveBy({dx, dy}, animationOptions);
}

void NativeMapView::jumpTo(jni::JNIEnv& env,
                           jni::jdouble bearing,
                           jni::jdouble latitude,
                           jni::jdouble longitude,
                           jni::jdouble pitch,
                           jni::jdouble zoom,
                           const jni::Array<jni::jdouble>& padding) {
    mln::CameraOptions options;
    if (bearing != -1) {
        options.bearing = bearing;
    }
    options.center = mln::LatLng(latitude, longitude);
    if (padding) {
        assert(padding.Length(env) == 4);
        options.padding = mln::EdgeInsets{
            padding.Get(env, 0), padding.Get(env, 1), padding.Get(env, 2), padding.Get(env, 3)};
    }
    if (pitch != -1) {
        options.pitch = pitch;
    }
    if (zoom != -1) {
        options.zoom = zoom;
    }

    map->jumpTo(options);
}

void NativeMapView::easeTo(jni::JNIEnv& env,
                           jni::jdouble bearing,
                           jni::jdouble latitude,
                           jni::jdouble longitude,
                           jni::jlong duration,
                           jni::jdouble pitch,
                           jni::jdouble zoom,
                           const jni::Array<jni::jdouble>& padding,
                           jni::jboolean easing) {
    mln::CameraOptions cameraOptions;
    if (bearing != -1) {
        cameraOptions.bearing = bearing;
    }
    cameraOptions.center = mln::LatLng(latitude, longitude);
    if (padding) {
        assert(padding.Length(env) == 4);
        cameraOptions.padding = mln::EdgeInsets{
            padding.Get(env, 0), padding.Get(env, 1), padding.Get(env, 2), padding.Get(env, 3)};
    }
    if (pitch != -1) {
        cameraOptions.pitch = pitch;
    }
    if (zoom != -1) {
        cameraOptions.zoom = zoom;
    }

    mln::AnimationOptions animationOptions;
    animationOptions.duration.emplace(mln::Milliseconds(duration));
    if (!easing) {
        // add a linear interpolator instead of easing
        animationOptions.easing.emplace(mln::util::UnitBezier{0, 0, 1, 1});
    }

    map->easeTo(cameraOptions, animationOptions);
}

void NativeMapView::flyTo(jni::JNIEnv& env,
                          jni::jdouble bearing,
                          jni::jdouble latitude,
                          jni::jdouble longitude,
                          jni::jlong duration,
                          jni::jdouble pitch,
                          jni::jdouble zoom,
                          const jni::Array<jni::jdouble>& padding) {
    mln::CameraOptions cameraOptions;
    if (bearing != -1) {
        cameraOptions.bearing = bearing;
    }
    cameraOptions.center = mln::LatLng(latitude, longitude);
    if (padding) {
        assert(padding.Length(env) == 4);
        cameraOptions.padding = mln::EdgeInsets{
            padding.Get(env, 0), padding.Get(env, 1), padding.Get(env, 2), padding.Get(env, 3)};
    }
    if (pitch != -1) {
        cameraOptions.pitch = pitch;
    }
    if (zoom != -1) {
        cameraOptions.zoom = zoom;
    }

    mln::AnimationOptions animationOptions;
    animationOptions.duration.emplace(mln::Milliseconds(duration));
    map->flyTo(cameraOptions, animationOptions);
}

jni::Local<jni::Object<LatLng>> NativeMapView::getLatLng(JNIEnv& env) {
    return LatLng::New(env, *map->getCameraOptions(std::nullopt).center);
}

void NativeMapView::setLatLng(jni::JNIEnv& env,
                              jni::jdouble latitude,
                              jni::jdouble longitude,
                              const jni::Array<jni::jdouble>& padding,
                              jni::jlong duration) {
    mln::CameraOptions cameraOptions;
    cameraOptions.center = mln::LatLng(latitude, longitude);
    if (padding) {
        assert(padding.Length(env) == 4);
        cameraOptions.padding = mln::EdgeInsets{
            padding.Get(env, 0), padding.Get(env, 1), padding.Get(env, 2), padding.Get(env, 3)};
    }
    map->easeTo(cameraOptions, mln::AnimationOptions{mln::Milliseconds(duration)});
}

jni::Local<jni::Object<CameraPosition>> NativeMapView::getCameraForLatLngBounds(
    jni::JNIEnv& env,
    const jni::Object<LatLngBounds>& jBounds,
    double top,
    double left,
    double bottom,
    double right,
    double bearing,
    double tilt) {
    mln::EdgeInsets padding = {top, left, bottom, right};
    return CameraPosition::New(
        env,
        map->cameraForLatLngBounds(mln::android::LatLngBounds::getLatLngBounds(env, jBounds), padding, bearing, tilt),
        pixelRatio);
}

jni::Local<jni::Object<CameraPosition>> NativeMapView::getCameraForGeometry(
    jni::JNIEnv& env,
    const jni::Object<geojson::Geometry>& jGeometry,
    double top,
    double left,
    double bottom,
    double right,
    double bearing,
    double tilt) {
    auto geometry = geojson::Geometry::convert(env, jGeometry);
    mln::EdgeInsets padding = {top, left, bottom, right};
    return CameraPosition::New(env, map->cameraForGeometry(geometry, padding, bearing, tilt), pixelRatio);
}

void NativeMapView::setReachability(jni::JNIEnv&, jni::jboolean reachable) {
    if (reachable) {
        mln::NetworkStatus::Reachable();
    }
}

void NativeMapView::resetPosition(jni::JNIEnv&) {
    map->jumpTo(mln::CameraOptions().withCenter(mln::LatLng{}).withZoom(0.0).withBearing(0.0).withPitch(0.0));
}

jni::jdouble NativeMapView::getPitch(jni::JNIEnv&) {
    return *map->getCameraOptions().pitch;
}

void NativeMapView::setPitch(jni::JNIEnv&, jni::jdouble pitch, jni::jlong duration) {
    map->easeTo(mln::CameraOptions().withPitch(pitch), mln::AnimationOptions{mln::Milliseconds(duration)});
}

void NativeMapView::setZoom(jni::JNIEnv&, jni::jdouble zoom, jni::jdouble x, jni::jdouble y, jni::jlong duration) {
    map->easeTo(mln::CameraOptions().withZoom(zoom).withAnchor(mln::ScreenCoordinate{x, y}),
                mln::AnimationOptions{mln::Milliseconds(duration)});
}

jni::jdouble NativeMapView::getZoom(jni::JNIEnv&) {
    return *map->getCameraOptions().zoom;
}

void NativeMapView::resetZoom(jni::JNIEnv&) {
    map->jumpTo(mln::CameraOptions().withZoom(0.0));
}

void NativeMapView::setMinZoom(jni::JNIEnv&, jni::jdouble zoom) {
    map->setBounds(BoundOptions().withMinZoom(zoom));
}

jni::jdouble NativeMapView::getMinZoom(jni::JNIEnv&) {
    return *map->getBounds().minZoom;
}

void NativeMapView::setMaxZoom(jni::JNIEnv&, jni::jdouble zoom) {
    map->setBounds(BoundOptions().withMaxZoom(zoom));
}

jni::jdouble NativeMapView::getMaxZoom(jni::JNIEnv&) {
    return *map->getBounds().maxZoom;
}

void NativeMapView::setMinPitch(jni::JNIEnv&, jni::jdouble pitch) {
    map->setBounds(BoundOptions().withMinPitch(pitch));
}

jni::jdouble NativeMapView::getMinPitch(jni::JNIEnv&) {
    return *map->getBounds().minPitch;
}

void NativeMapView::setMaxPitch(jni::JNIEnv&, jni::jdouble pitch) {
    map->setBounds(BoundOptions().withMaxPitch(pitch));
}

jni::jdouble NativeMapView::getMaxPitch(jni::JNIEnv&) {
    return *map->getBounds().maxPitch;
}

void NativeMapView::rotateBy(
    jni::JNIEnv&, jni::jdouble sx, jni::jdouble sy, jni::jdouble ex, jni::jdouble ey, jni::jlong duration) {
    mln::ScreenCoordinate first(sx, sy);
    mln::ScreenCoordinate second(ex, ey);
    map->rotateBy(first, second, mln::AnimationOptions{mln::Milliseconds(duration)});
}

void NativeMapView::setBearing(jni::JNIEnv&, jni::jdouble degrees, jni::jlong duration) {
    map->easeTo(mln::CameraOptions().withBearing(degrees), mln::AnimationOptions{mln::Milliseconds(duration)});
}

void NativeMapView::setBearingXY(
    jni::JNIEnv&, jni::jdouble degrees, jni::jdouble cx, jni::jdouble cy, jni::jlong duration) {
    mln::ScreenCoordinate anchor(cx, cy);
    map->easeTo(mln::CameraOptions().withBearing(degrees).withAnchor(anchor),
                mln::AnimationOptions{mln::Milliseconds(duration)});
}

jni::jdouble NativeMapView::getBearing(jni::JNIEnv&) {
    return *map->getCameraOptions().bearing;
}

void NativeMapView::resetNorth(jni::JNIEnv&) {
    map->easeTo(mln::CameraOptions().withBearing(0.0), mln::AnimationOptions{{mln::Milliseconds(500)}});
}

void NativeMapView::setVisibleCoordinateBounds(JNIEnv& env,
                                               const jni::Array<jni::Object<LatLng>>& coordinates,
                                               const jni::Object<RectF>& padding,
                                               jdouble direction,
                                               jni::jlong duration) {
    NullCheck(env, &coordinates);
    std::size_t count = coordinates.Length(env);

    std::vector<mln::LatLng> latLngs;
    latLngs.reserve(count);

    for (std::size_t i = 0; i < count; i++) {
        latLngs.push_back(LatLng::getLatLng(env, coordinates.Get(env, i)));
    }

    mln::EdgeInsets mbglInsets = {RectF::getTop(env, padding),
                                  RectF::getLeft(env, padding),
                                  RectF::getBottom(env, padding),
                                  RectF::getRight(env, padding)};
    mln::CameraOptions cameraOptions = map->cameraForLatLngs(latLngs, mbglInsets);
    if (direction >= 0) {
        cameraOptions.bearing = direction;
    }

    mln::AnimationOptions animationOptions;
    if (duration > 0) {
        animationOptions.duration.emplace(mln::Milliseconds(duration));
        // equivalent to kCAMediaTimingFunctionDefault in iOS
        animationOptions.easing.emplace(mln::util::UnitBezier{0.25, 0.1, 0.25, 0.1});
    }

    map->easeTo(cameraOptions, animationOptions);
}

void NativeMapView::getVisibleCoordinateBounds(JNIEnv& env, jni::Array<jdouble>& output) {
    auto latlngBounds = map->latLngBoundsForCameraUnwrapped(map->getCameraOptions(std::nullopt));

    double latNorth = latlngBounds.north();
    double lonEast = latlngBounds.east();
    double latSouth = latlngBounds.south();
    double lonWest = latlngBounds.west();

    std::vector<jdouble> buffer;
    buffer.reserve(4);

    // Order of the LatLngBounds: double latNorth, double lonEast, double latSouth, double lonWest
    buffer.push_back(latNorth);
    buffer.push_back(lonEast);
    buffer.push_back(latSouth);
    buffer.push_back(lonWest);

    output.SetRegion<std::vector<jdouble>>(env, 0, buffer);
}

void NativeMapView::scheduleSnapshot(jni::JNIEnv&) {
    mapRenderer.requestSnapshot([&](PremultipliedImage image) {
        // invoke Mapview#OnSnapshotReady
        withNativePeer(javaPeer, [&](auto& env, const jni::Class<NativeMapView>& cls, const auto& peer) {
            static auto onSnapshotReady = cls.GetMethod<void(jni::Object<Bitmap>)>(env, "onSnapshotReady");
            peer.Call(env, onSnapshotReady, Bitmap::CreateBitmap(env, std::move(image)));
        });
    });
}

jni::Local<jni::Object<CameraPosition>> NativeMapView::getCameraPosition(jni::JNIEnv& env) {
    return CameraPosition::New(env, map->getCameraOptions(std::nullopt), pixelRatio);
}

void NativeMapView::updateMarker(
    jni::JNIEnv& env, jni::jlong markerId, jni::jdouble lat, jni::jdouble lon, const jni::String& jid) {
    if (markerId == -1) {
        return;
    }

    std::string iconId = jni::Make<std::string>(env, jid);
    // Because Java only has int, not unsigned int, we need to bump the annotation id up to a long.
    map->updateAnnotation(markerId, mln::SymbolAnnotation{mln::Point<double>(lon, lat), iconId});
}

jni::Local<jni::Array<jni::jlong>> NativeMapView::addMarkers(jni::JNIEnv& env,
                                                             const jni::Array<jni::Object<Marker>>& jmarkers) {
    jni::NullCheck(env, &jmarkers);
    std::size_t len = jmarkers.Length(env);

    std::vector<jni::jlong> ids;
    ids.reserve(len);

    for (std::size_t i = 0; i < len; i++) {
        auto marker = jmarkers.Get(env, i);
        ids.push_back(map->addAnnotation(
            mln::SymbolAnnotation{Marker::getPosition(env, marker), Marker::getIconId(env, marker)}));
    }

    auto result = jni::Array<jni::jlong>::New(env, len);
    result.SetRegion<std::vector<jni::jlong>>(env, 0, ids);

    return result;
}

void NativeMapView::onLowMemory(JNIEnv&) {
    rendererFrontend->reduceMemoryUse();
}

using DebugOptions = mln::MapDebugOptions;

void NativeMapView::setDebug(JNIEnv&, jni::jboolean debug) {
    DebugOptions debugOptions = debug ? DebugOptions::TileBorders | DebugOptions::ParseStatus | DebugOptions::Collision
                                      : DebugOptions::NoDebug;
    map->setDebug(debugOptions);
}

jni::jboolean NativeMapView::getDebug(JNIEnv&) {
    return map->getDebug() != DebugOptions::NoDebug;
}

jni::Local<jni::Array<jni::String>> NativeMapView::getActionJournalLogFiles(JNIEnv& env) {
    const auto& actionJournal = map->getActionJournal();
    if (!actionJournal) {
        return jni::Local<jni::Array<jni::String>>();
    }

    const auto& files = actionJournal->getLogFiles();
    auto jFiles = jni::Array<jni::String>::New(env, files.size());

    uint32_t index = 0;
    for (const auto& file : files) {
        jFiles.Set(env, index++, jni::Make<jni::String>(env, file));
    }

    return jFiles;
}

jni::Local<jni::Array<jni::String>> NativeMapView::getActionJournalLog(JNIEnv& env) {
    const auto& actionJournal = map->getActionJournal();
    if (!actionJournal) {
        return jni::Local<jni::Array<jni::String>>();
    }

    const auto& events = actionJournal->getLog();
    auto jEvents = jni::Array<jni::String>::New(env, events.size());

    uint32_t index = 0;
    for (const auto& event : events) {
        jEvents.Set(env, index++, jni::Make<jni::String>(env, event));
    }

    return jEvents;
}

void NativeMapView::clearActionJournalLog(JNIEnv&) {
    const auto& actionJournal = map->getActionJournal();
    if (actionJournal) {
        actionJournal->clearLog();
    }
}

jni::jboolean NativeMapView::isFullyLoaded(JNIEnv&) {
    return map->isFullyLoaded();
}

jni::jdouble NativeMapView::getMetersPerPixelAtLatitude(JNIEnv&, jni::jdouble lat, jni::jdouble zoom) {
    return mln::Projection::getMetersPerPixelAtLatitude(lat, zoom);
}

jni::Local<jni::Object<ProjectedMeters>> NativeMapView::projectedMetersForLatLng(JNIEnv& env,
                                                                                 jni::jdouble latitude,
                                                                                 jni::jdouble longitude) {
    mln::ProjectedMeters projectedMeters = mln::Projection::projectedMetersForLatLng(mln::LatLng(latitude, longitude));
    return ProjectedMeters::New(env, projectedMeters.northing(), projectedMeters.easting());
}

jni::Local<jni::Object<LatLng>> NativeMapView::latLngForProjectedMeters(JNIEnv& env,
                                                                        jdouble northing,
                                                                        jdouble easting) {
    return LatLng::New(env, mln::Projection::latLngForProjectedMeters(mln::ProjectedMeters(northing, easting)));
}

jni::Local<jni::Object<PointF>> NativeMapView::pixelForLatLng(JNIEnv& env, jdouble latitude, jdouble longitude) {
    // With 3D terrain, onto the surface, so markers and view overlays sit on the ground they mark
    // rather than at sea level. The heights are the map's own copy (Map::getTerrainElevation):
    // no wait on the render thread.
    const mln::ScreenCoordinate pixel = map->pixelForLatLngOnTerrain(mln::LatLng(latitude, longitude));
    return PointF::New(env, static_cast<float>(pixel.x), static_cast<float>(pixel.y));
}

void NativeMapView::pixelsForLatLngs(JNIEnv& env,
                                     const jni::Array<jdouble>& input,
                                     jni::Array<jdouble>& output,
                                     jfloat pixelRatio_) {
    jni::NullCheck(env, &input);
    std::size_t len = input.Length(env);

    std::vector<mln::LatLng> latLngs;
    latLngs.reserve(len);

    for (std::size_t i = 0; i < len; i += 2) {
        auto latLng = mln::LatLng(input.Get(env, i), input.Get(env, i + 1));
        latLngs.push_back(latLng);
    }

    std::vector<jdouble> buffer;
    buffer.reserve(len);
    std::vector<ScreenCoordinate> coordinates = map->pixelsForLatLngsOnTerrain(latLngs);
    for (std::size_t i = 0; i < len / 2; i++) {
        buffer.push_back(coordinates[i].x * pixelRatio_);
        buffer.push_back(coordinates[i].y * pixelRatio_);
    }

    output.SetRegion<std::vector<jdouble>>(env, 0, buffer);
}

jni::Local<jni::Object<LatLng>> NativeMapView::latLngForPixel(JNIEnv& env, jfloat x, jfloat y) {
    // With 3D terrain, the pixel's view ray meets the surface before sea level: pick the surface
    // so taps land under the finger.
    return LatLng::New(env, map->latLngForPixelOnTerrain(mln::ScreenCoordinate(x, y)));
}

jni::Local<jni::Object<LatLng>> NativeMapView::latLngForPixelAtCenterAltitude(JNIEnv& env, jfloat x, jfloat y) {
    // For the SDK's camera code: a camera centre lies on the centre's own plane, not on the terrain
    return LatLng::New(env, map->latLngForPixelAtCenterAltitude(mln::ScreenCoordinate(x, y)));
}

void NativeMapView::latLngsForPixels(JNIEnv& env,
                                     const jni::Array<jdouble>& input,
                                     jni::Array<jdouble>& output,
                                     jfloat pixelRatio_) {
    jni::NullCheck(env, &input);
    std::size_t len = input.Length(env);

    std::vector<mln::ScreenCoordinate> coordinates;
    coordinates.reserve(len);

    for (std::size_t i = 0; i < len; i += 2) {
        auto coordinate = mln::ScreenCoordinate(input.Get(env, i) / pixelRatio_, input.Get(env, i + 1) / pixelRatio_);
        coordinates.push_back(coordinate);
    }

    std::vector<jdouble> buffer;
    buffer.reserve(len);
    std::vector<mln::LatLng> latLngs = map->latLngsForPixelsOnTerrain(coordinates);
    for (std::size_t i = 0; i < len / 2; i++) {
        buffer.push_back(latLngs[i].latitude());
        buffer.push_back(latLngs[i].longitude());
    }

    output.SetRegion<std::vector<jdouble>>(env, 0, buffer);
}

jni::Local<jni::Array<jlong>> NativeMapView::addPolylines(JNIEnv& env,
                                                          const jni::Array<jni::Object<Polyline>>& polylines) {
    NullCheck(env, &polylines);
    std::size_t len = polylines.Length(env);

    std::vector<jni::jlong> ids;
    ids.reserve(len);

    for (std::size_t i = 0; i < len; i++) {
        mln::LineAnnotation annotation = Polyline::toAnnotation(env, polylines.Get(env, i));
        ids.push_back(map->addAnnotation(annotation));
    }

    auto result = jni::Array<jni::jlong>::New(env, len);
    result.SetRegion<std::vector<jni::jlong>>(env, 0, ids);

    return result;
}

jni::Local<jni::Array<jlong>> NativeMapView::addPolygons(JNIEnv& env,
                                                         const jni::Array<jni::Object<Polygon>>& polygons) {
    NullCheck(env, &polygons);
    std::size_t len = polygons.Length(env);

    std::vector<jni::jlong> ids;
    ids.reserve(len);

    for (std::size_t i = 0; i < len; i++) {
        mln::FillAnnotation annotation = Polygon::toAnnotation(env, polygons.Get(env, i));
        ids.push_back(map->addAnnotation(annotation));
    }

    auto result = jni::Array<jni::jlong>::New(env, len);
    result.SetRegion<std::vector<jni::jlong>>(env, 0, ids);

    return result;
}

void NativeMapView::updatePolyline(JNIEnv& env, jlong polylineId, const jni::Object<Polyline>& polyline) {
    mln::LineAnnotation annotation = Polyline::toAnnotation(env, polyline);
    map->updateAnnotation(polylineId, annotation);
}

void NativeMapView::updatePolygon(JNIEnv& env, jlong polygonId, const jni::Object<Polygon>& polygon) {
    mln::FillAnnotation annotation = Polygon::toAnnotation(env, polygon);
    map->updateAnnotation(polygonId, annotation);
}

void NativeMapView::removeAnnotations(JNIEnv& env, const jni::Array<jlong>& ids) {
    NullCheck(env, &ids);
    std::size_t len = ids.Length(env);
    auto elements = jni::GetArrayElements(env, *ids);
    jlong* jids = std::get<0>(elements).get();

    for (std::size_t i = 0; i < len; i++) {
        if (jids[i] == -1L) {
            continue;
        }
        map->removeAnnotation(jids[i]);
    }
}

void NativeMapView::addAnnotationIcon(
    JNIEnv& env, const jni::String& symbol, jint w, jint h, jfloat scale, const jni::Array<jbyte>& jpixels) {
    const std::string symbolName = jni::Make<std::string>(env, symbol);

    NullCheck(env, &jpixels);
    std::size_t size = jpixels.Length(env);

    mln::PremultipliedImage premultipliedImage({static_cast<uint32_t>(w), static_cast<uint32_t>(h)});
    if (premultipliedImage.bytes() != uint32_t(size)) {
        throw mln::util::StyleImageException("Annotation icon image pixel count mismatch");
    }

    jni::GetArrayRegion(env, *jpixels, 0, size, reinterpret_cast<jbyte*>(premultipliedImage.data.get()));
    map->addAnnotationImage(
        std::make_unique<mln::style::Image>(symbolName, std::move(premultipliedImage), static_cast<float>(scale)));
}

void NativeMapView::removeAnnotationIcon(JNIEnv& env, const jni::String& symbol) {
    const std::string symbolName = jni::Make<std::string>(env, symbol);
    map->removeAnnotationImage(symbolName);
}

jdouble NativeMapView::getTopOffsetPixelsForAnnotationSymbol(JNIEnv& env, const jni::String& symbolName) {
    return map->getTopOffsetPixelsForAnnotationImage(jni::Make<std::string>(env, symbolName));
}

jni::Local<jni::Object<TransitionOptions>> NativeMapView::getTransitionOptions(JNIEnv& env) {
    const auto transitionOptions = map->getStyle().getTransitionOptions();
    const auto duration = std::chrono::duration_cast<std::chrono::milliseconds>(
                              transitionOptions.duration.value_or(mln::Duration::zero()))
                              .count();
    const auto delay = std::chrono::duration_cast<std::chrono::milliseconds>(
                           transitionOptions.delay.value_or(mln::Duration::zero()))
                           .count();
    const auto enablePlacementTransitions = (jboolean)transitionOptions.enablePlacementTransitions;
    return TransitionOptions::fromTransitionOptions(env, duration, delay, enablePlacementTransitions);
}

void NativeMapView::setTransitionOptions(JNIEnv& env, const jni::Object<TransitionOptions>& options) {
    const mln::style::TransitionOptions transitionOptions(
        Duration(mln::Milliseconds(TransitionOptions::getDuration(env, options))),
        Duration(mln::Milliseconds(TransitionOptions::getDelay(env, options))),
        TransitionOptions::isEnablePlacementTransitions(env, options));
    map->getStyle().setTransitionOptions(transitionOptions);
}

jni::Local<jni::Array<jlong>> NativeMapView::queryPointAnnotations(JNIEnv& env, const jni::Object<RectF>& rect) {
    using namespace mln::style;
    using namespace mln::style::conversion;

    // Convert input
    mln::ScreenBox box = {
        {RectF::getLeft(env, rect), RectF::getTop(env, rect)},
        {RectF::getRight(env, rect), RectF::getBottom(env, rect)},
    };

    // Assume only points for now
    mln::AnnotationIDs ids = rendererFrontend->queryPointAnnotations(box);

    // Convert result
    std::vector<jlong> longIds(ids.begin(), ids.end());
    auto result = jni::Array<jni::jlong>::New(env, ids.size());
    result.SetRegion<std::vector<jni::jlong>>(env, 0, longIds);

    return result;
}

jni::Local<jni::Array<jlong>> NativeMapView::queryShapeAnnotations(JNIEnv& env, const jni::Object<RectF>& rect) {
    using namespace mln::style;
    using namespace mln::style::conversion;

    // Convert input
    mln::ScreenBox box = {
        {RectF::getLeft(env, rect), RectF::getTop(env, rect)},
        {RectF::getRight(env, rect), RectF::getBottom(env, rect)},
    };

    mln::AnnotationIDs ids = rendererFrontend->queryShapeAnnotations(box);

    // Convert result
    std::vector<jlong> longIds(ids.begin(), ids.end());
    auto result = jni::Array<jni::jlong>::New(env, ids.size());
    result.SetRegion<std::vector<jni::jlong>>(env, 0, longIds);

    return result;
}

jni::Local<jni::Array<jni::Object<geojson::Feature>>> NativeMapView::queryRenderedFeaturesForPoint(
    JNIEnv& env,
    jni::jfloat x,
    jni::jfloat y,
    const jni::Array<jni::String>& layerIds,
    const jni::Array<jni::Object<>>& jfilter) {
    using namespace mln::android::conversion;
    using namespace mln::android::geojson;

    std::optional<std::vector<std::string>> layers;
    if (layerIds && layerIds.Length(env) > 0) {
        layers = android::conversion::toVector(env, layerIds);
    }
    mapbox::geometry::point<double> point = {x, y};

    return Feature::convert(env, rendererFrontend->queryRenderedFeatures(point, {layers, toFilter(env, jfilter)}));
}

jni::Local<jni::Array<jni::Object<geojson::Feature>>> NativeMapView::queryRenderedFeaturesForBox(
    JNIEnv& env,
    jni::jfloat left,
    jni::jfloat top,
    jni::jfloat right,
    jni::jfloat bottom,
    const jni::Array<jni::String>& layerIds,
    const jni::Array<jni::Object<>>& jfilter) {
    using namespace mln::android::conversion;
    using namespace mln::android::geojson;

    std::optional<std::vector<std::string>> layers;
    if (layerIds && layerIds.Length(env) > 0) {
        layers = toVector(env, layerIds);
    }
    mapbox::geometry::box<double> box = {mapbox::geometry::point<double>{left, top},
                                         mapbox::geometry::point<double>{right, bottom}};

    return Feature::convert(env, rendererFrontend->queryRenderedFeatures(box, {layers, toFilter(env, jfilter)}));
}

void NativeMapView::setFeatureState(JNIEnv& env,
                                    const jni::String& sourceId,
                                    const jni::String& sourceLayerId,
                                    const jni::String& featureId,
                                    const jni::Object<gson::JsonObject>& state) {
    if (!sourceId || !featureId || !state) {
        return;
    }

    rendererFrontend->setFeatureState(
        jni::Make<std::string>(env, sourceId),
        sourceLayerId ? std::optional<std::string>(jni::Make<std::string>(env, sourceLayerId)) : std::nullopt,
        jni::Make<std::string>(env, featureId),
        gson::JsonObject::convert(env, state));
    map->triggerRepaint();
}

jni::Local<jni::Object<gson::JsonObject>> NativeMapView::getFeatureState(JNIEnv& env,
                                                                         const jni::String& sourceId,
                                                                         const jni::String& sourceLayerId,
                                                                         const jni::String& featureId) {
    if (!sourceId || !featureId) {
        return jni::Local<jni::Object<gson::JsonObject>>();
    }

    const auto state = rendererFrontend->getFeatureState(
        jni::Make<std::string>(env, sourceId),
        sourceLayerId ? std::optional<std::string>(jni::Make<std::string>(env, sourceLayerId)) : std::nullopt,
        jni::Make<std::string>(env, featureId));
    if (state.empty()) {
        return jni::Local<jni::Object<gson::JsonObject>>();
    }

    return gson::JsonObject::New(env, state);
}

void NativeMapView::removeFeatureState(JNIEnv& env,
                                       const jni::String& sourceId,
                                       const jni::String& sourceLayerId,
                                       const jni::String& featureId,
                                       const jni::String& stateKey) {
    if (!sourceId) {
        return;
    }

    rendererFrontend->removeFeatureState(
        jni::Make<std::string>(env, sourceId),
        sourceLayerId ? std::optional<std::string>(jni::Make<std::string>(env, sourceLayerId)) : std::nullopt,
        featureId ? std::optional<std::string>(jni::Make<std::string>(env, featureId)) : std::nullopt,
        stateKey ? std::optional<std::string>(jni::Make<std::string>(env, stateKey)) : std::nullopt);
    map->triggerRepaint();
}

void NativeMapView::setGlobalStateProperty(JNIEnv& env,
                                           const jni::String& name,
                                           const jni::Object<gson::JsonElement>& value) {
    if (!name) {
        return;
    }

    map->getStyle().setGlobalStateProperty(jni::Make<std::string>(env, name),
                                           value ? gson::JsonElement::convert(env, value) : mln::Value());
}

jni::Local<jni::Object<gson::JsonObject>> NativeMapView::getGlobalState(JNIEnv& env) {
    return gson::JsonObject::New(env, map->getStyle().getGlobalState());
}

jni::Local<jni::Object<Light>> NativeMapView::getLight(JNIEnv& env) {
    mln::style::Light* light = map->getStyle().getLight();
    if (light) {
        return Light::createJavaLightPeer(env, *map, *light);
    } else {
        return jni::Local<jni::Object<Light>>();
    }
}

void NativeMapView::setTerrain(JNIEnv& env, const jni::String& sourceId, jni::jfloat exaggeration) {
    map->getStyle().setTerrain(
        std::make_unique<mln::style::Terrain>(jni::Make<std::string>(env, sourceId), exaggeration));
}

void NativeMapView::removeTerrain(JNIEnv&) {
    map->getStyle().setTerrain(nullptr);
}

jni::Local<jni::String> NativeMapView::getTerrainSourceId(JNIEnv& env) {
    if (const auto* terrain = map->getStyle().getTerrain()) {
        return jni::Make<jni::String>(env, terrain->getSource());
    }
    return jni::Local<jni::String>();
}

jni::jfloat NativeMapView::getTerrainExaggeration(JNIEnv&) {
    const auto* terrain = map->getStyle().getTerrain();
    return terrain ? terrain->getExaggeration() : 1.0f;
}

jni::Local<jni::Array<jni::Object<Layer>>> NativeMapView::getLayers(JNIEnv& env) {
    // Get the core layers
    std::vector<style::Layer*> layers = map->getStyle().getLayers();

    // Convert
    auto jLayers = jni::Array<jni::Object<Layer>>::New(env, layers.size());
    int index = 0;
    for (auto layer : layers) {
        jLayers.Set(env, index, LayerManagerAndroid::get()->createJavaLayerPeer(env, *layer));
        index++;
    }

    return jLayers;
}

jni::Local<jni::Object<Layer>> NativeMapView::getLayer(JNIEnv& env, const jni::String& layerId) {
    // Find the layer
    mln::style::Layer* coreLayer = map->getStyle().getLayer(jni::Make<std::string>(env, layerId));
    if (!coreLayer) {
        mln::Log::Debug(mln::Event::JNI, "No layer found");
        return jni::Local<jni::Object<Layer>>();
    }

    // Create and return the layer's native peer
    return LayerManagerAndroid::get()->createJavaLayerPeer(env, *coreLayer);
}

void NativeMapView::addLayer(JNIEnv& env, jlong nativeLayerPtr, const jni::String& before) {
    assert(nativeLayerPtr != 0);

    Layer* layer = reinterpret_cast<Layer*>(nativeLayerPtr);
    try {
        layer->addToStyle(
            map->getStyle(),
            before ? std::optional<std::string>(jni::Make<std::string>(env, before)) : std::optional<std::string>());
    } catch (const std::runtime_error& error) {
        jni::ThrowNew(
            env, jni::FindClass(env, "org/maplibre/android/style/layers/CannotAddLayerException"), error.what());
    }
}

void NativeMapView::addLayerAbove(JNIEnv& env, jlong nativeLayerPtr, const jni::String& above) {
    assert(nativeLayerPtr != 0);

    Layer* layer = reinterpret_cast<Layer*>(nativeLayerPtr);

    // Find the sibling
    auto layers = map->getStyle().getLayers();
    auto siblingId = jni::Make<std::string>(env, above);

    size_t index = 0;
    for (auto l : layers) {
        if (l->getID() == siblingId) {
            break;
        }
        index++;
    }

    // Check if we found a sibling to place before
    std::optional<std::string> before;
    if (index + 1 > layers.size()) {
        // Not found
        jni::ThrowNew(env,
                      jni::FindClass(env, "org/maplibre/android/style/layers/CannotAddLayerException"),
                      std::string("Could not find layer: ").append(siblingId).c_str());
        return;
    } else if (index + 1 < layers.size()) {
        // Place before the sibling
        before = {layers.at(index + 1)->getID()};
    }

    // Add the layer
    try {
        layer->addToStyle(map->getStyle(), before);
    } catch (const std::runtime_error& error) {
        jni::ThrowNew(
            env, jni::FindClass(env, "org/maplibre/android/style/layers/CannotAddLayerException"), error.what());
    }
}

void NativeMapView::addLayerAt(JNIEnv& env, jlong nativeLayerPtr, jni::jint index) {
    assert(nativeLayerPtr != 0);

    Layer* layer = reinterpret_cast<Layer*>(nativeLayerPtr);
    auto layers = map->getStyle().getLayers();

    // Check index
    int numLayers = layers.size() - 1;
    if (index > numLayers || index < 0) {
        Log::Error(Event::JNI, "Index out of range: " + std::to_string(index));
        jni::ThrowNew(env,
                      jni::FindClass(env, "org/maplibre/android/style/layers/CannotAddLayerException"),
                      std::string("Invalid index").c_str());
        return;
    }

    // Insert it below the current at that index
    try {
        layer->addToStyle(map->getStyle(), layers.at(index)->getID());
    } catch (const std::runtime_error& error) {
        jni::ThrowNew(
            env, jni::FindClass(env, "org/maplibre/android/style/layers/CannotAddLayerException"), error.what());
    }
}

/**
 * Remove layer at index.
 */
jni::jboolean NativeMapView::removeLayerAt(JNIEnv& env, jni::jint index) {
    auto layers = map->getStyle().getLayers();

    // Check index
    int numLayers = layers.size() - 1;
    if (index > numLayers || index < 0) {
        Log::Warning(Event::JNI, "Index out of range: " + std::to_string(index));
        return jni::jni_false;
    }

    auto coreLayer = map->getStyle().removeLayer(layers.at(index)->getID());
    if (coreLayer) {
        LayerManagerAndroid::get()->createJavaLayerPeer(env, std::move(coreLayer));
        return jni::jni_true;
    }
    return jni::jni_false;
}

/**
 * Remove with wrapper object id. Ownership is transferred back to the wrapper
 */
jni::jboolean NativeMapView::removeLayer(JNIEnv& env, jlong layerPtr) {
    if (layerPtr == 0) {
        Log::Warning(Event::JNI, "Cannot remove layer: native layer pointer is null");
        return jni::jni_false;
    }

    mln::android::Layer* layer = reinterpret_cast<mln::android::Layer*>(layerPtr);
    const auto layerId = jni::Make<std::string>(env, layer->getId(env));
    if (layerId.empty()) {
        Log::Warning(Event::JNI, "Cannot remove layer: layer reference is detached or invalid");
        return jni::jni_false;
    }

    std::unique_ptr<mln::style::Layer> coreLayer = map->getStyle().removeLayer(layerId);
    if (coreLayer) {
        layer->setLayer(std::move(coreLayer));
        return jni::jni_true;
    }
    return jni::jni_false;
}

jni::Local<jni::Array<jni::Object<Source>>> NativeMapView::getSources(JNIEnv& env) {
    // Get the core sources
    std::vector<style::Source*> sources = map->getStyle().getSources();

    // Convert
    auto jSources = jni::Array<jni::Object<Source>>::New(env, sources.size());
    int index = 0;
    for (auto source : sources) {
        jSources.Set(env, index, Source::peerForCoreSource(env, *source, *rendererFrontend, *map));
        index++;
    }

    return jSources;
}

jni::Local<jni::Object<Source>> NativeMapView::getSource(JNIEnv& env, const jni::String& sourceId) {
    // Find the source
    mln::style::Source* coreSource = map->getStyle().getSource(jni::Make<std::string>(env, sourceId));
    if (!coreSource) {
        mln::Log::Debug(mln::Event::JNI, "No source found");
        return jni::Local<jni::Object<Source>>();
    }

    // Create and return the source's native peer
    return jni::NewLocal(env, Source::peerForCoreSource(env, *coreSource, *rendererFrontend, *map));
}

void NativeMapView::addSource(JNIEnv& env, const jni::Object<Source>& obj, jlong sourcePtr) {
    assert(sourcePtr != 0);

    Source* source = reinterpret_cast<Source*>(sourcePtr);
    try {
        source->addToMap(env, obj, *map, *rendererFrontend);
    } catch (const std::runtime_error& error) {
        jni::ThrowNew(
            env, jni::FindClass(env, "org/maplibre/android/style/sources/CannotAddSourceException"), error.what());
    }
}

jni::jboolean NativeMapView::removeSource(JNIEnv& env, const jni::Object<Source>& obj, jlong sourcePtr) {
    assert(sourcePtr != 0);

    mln::android::Source* source = reinterpret_cast<mln::android::Source*>(sourcePtr);
    if (source->removeFromMap(env, obj, *map)) {
        source->releaseJavaPeer();
        return jni::jni_true;
    }

    return jni::jni_false;
}

void NativeMapView::addImage(
    JNIEnv& env, const jni::String& name, const jni::Object<Bitmap>& bitmap, jni::jfloat scale, jni::jboolean sdf) {
    jni::NullCheck(env, &bitmap);
    mln::PremultipliedImage premultipliedImage = Bitmap::GetImage(env, bitmap);

    map->getStyle().addImage(std::make_unique<mln::style::Image>(
        jni::Make<std::string>(env, name), std::move(premultipliedImage), static_cast<float>(scale), sdf));
}

void NativeMapView::addImages(JNIEnv& env, const jni::Array<jni::Object<mln::android::Image>>& jimages) {
    jni::NullCheck(env, &jimages);
    std::size_t len = jimages.Length(env);

    for (std::size_t i = 0; i < len; i++) {
        auto image = mln::android::Image::getImage(env, jimages.Get(env, i));
        map->getStyle().addImage(std::make_unique<mln::style::Image>(image));
    }
}

void NativeMapView::removeImage(JNIEnv& env, const jni::String& name) {
    map->getStyle().removeImage(jni::Make<std::string>(env, name));
}

jni::Local<jni::Object<Bitmap>> NativeMapView::getImage(JNIEnv& env, const jni::String& name) {
    if (auto image = map->getStyle().getImage(jni::Make<std::string>(env, name))) {
        return Bitmap::CreateBitmap(env, image->getImage());
    }
    return jni::Local<jni::Object<Bitmap>>();
}

void NativeMapView::setPrefetchTiles(JNIEnv&, jni::jboolean enable) {
    map->setPrefetchZoomDelta(enable ? util::DEFAULT_PREFETCH_ZOOM_DELTA : uint8_t(0));
}

jni::jboolean NativeMapView::getPrefetchTiles(JNIEnv&) {
    return jni::jboolean(map->getPrefetchZoomDelta() > 0);
}

void NativeMapView::setPrefetchZoomDelta(JNIEnv&, jni::jint delta) {
    map->setPrefetchZoomDelta(uint8_t(delta));
}

jni::jint NativeMapView::getPrefetchZoomDelta(JNIEnv&) {
    return jni::jint(map->getPrefetchZoomDelta());
}

void NativeMapView::setTileCacheEnabled(JNIEnv&, jni::jboolean enabled) {
    rendererFrontend->setTileCacheEnabled(enabled);
}

jni::jboolean NativeMapView::getTileCacheEnabled(JNIEnv&) {
    return jni::jboolean(rendererFrontend->getTileCacheEnabled());
}

void NativeMapView::setTileLodMinRadius(JNIEnv&, jni::jdouble radius) {
    map->setTileLodMinRadius(radius);
}

jni::jdouble NativeMapView::getTileLodMinRadius(JNIEnv&) {
    return jni::jdouble(map->getTileLodMinRadius());
}

void NativeMapView::setTileLodScale(JNIEnv&, jni::jdouble scale) {
    map->setTileLodScale(scale);
}

jni::jdouble NativeMapView::getTileLodScale(JNIEnv&) {
    return jni::jdouble(map->getTileLodScale());
}

void NativeMapView::setTerrainLoadMode(JNIEnv&, jni::jint mode) {
    map->setTerrainLoadMode(static_cast<mln::TerrainLoadMode>(mode));
}

jni::jint NativeMapView::getTerrainLoadMode(JNIEnv&) {
    return jni::jint(static_cast<int>(map->getTerrainLoadMode()));
}

void NativeMapView::anchorCenterOnTerrain(JNIEnv&) {
    map->anchorCenterOnTerrain();
}

jni::jboolean NativeMapView::setCenterAltitudeKeepingView(JNIEnv&, jni::jdouble altitude) {
    return jni::jboolean(map->setCenterAltitudeKeepingView(altitude));
}

jni::jdouble NativeMapView::getCenterAltitude(JNIEnv&) {
    return jni::jdouble(map->getCameraOptions().centerAltitude.value_or(0.0));
}

void NativeMapView::setFieldOfView(JNIEnv&, jni::jdouble degrees) {
    map->jumpTo(mln::CameraOptions().withFov(degrees));
}

jni::jdouble NativeMapView::getFieldOfView(JNIEnv&) {
    return jni::jdouble(map->getCameraOptions().fov.value_or(mln::util::rad2deg(mln::util::DEFAULT_FOV)));
}

void NativeMapView::setCenterFromEye(JNIEnv&,
                                     jni::jdouble centerLatitude,
                                     jni::jdouble centerLongitude,
                                     jni::jdouble centerAltitude,
                                     jni::jdouble eyeLatitude,
                                     jni::jdouble eyeLongitude,
                                     jni::jdouble eyeAltitude) {
    const mln::LatLng center{centerLatitude, centerLongitude};
    const mln::LatLng eye{eyeLatitude, eyeLongitude};
    // The camera sits `cameraToCenter` points from the center along the line of sight, and a point is
    // as many meters up as along the ground at the center's latitude. So measure the eye's offset
    // from the center in points of the world at zoom level 0, and the zoom level is the one that
    // scales that offset to `cameraToCenter`.
    const mln::Point<double> centerPoint = mln::Projection::project(center, 1.0);
    const mln::Point<double> eyePoint = mln::Projection::project(eye, 1.0);
    const double worldSize = mln::Projection::worldSize(1.0);
    double east = centerPoint.x - eyePoint.x;
    if (east > worldSize / 2) {
        east -= worldSize;
    } else if (east < -worldSize / 2) {
        east += worldSize;
    }
    const double north = eyePoint.y - centerPoint.y;
    const double along = std::hypot(east, north);
    const double up = (eyeAltitude - centerAltitude) /
                      mln::Projection::getMetersPerPixelAtLatitude(center.latitude(), 0);
    const double offset = std::hypot(along, up);
    const double fieldOfView = mln::util::deg2rad(
        map->getCameraOptions().fov.value_or(mln::util::rad2deg(mln::util::DEFAULT_FOV)));
    const double cameraToCenter = 0.5 * static_cast<double>(map->getMapOptions().size().height) /
                                  std::tan(fieldOfView / 2);
    if (!(offset > 0) || !(cameraToCenter > 0) || !std::isfinite(offset)) {
        return;
    }

    mln::CameraOptions cameraOptions;
    cameraOptions.center = center;
    cameraOptions.centerAltitude = centerAltitude;
    cameraOptions.zoom = std::log2(cameraToCenter / offset);
    cameraOptions.pitch = mln::util::rad2deg(std::atan2(along, up));
    if (along > 0) {
        cameraOptions.bearing = mln::util::rad2deg(std::atan2(east, north));
    }
    map->jumpTo(cameraOptions);
}

jni::jdouble NativeMapView::getTerrainElevation(JNIEnv&, jni::jdouble latitude, jni::jdouble longitude) {
    // The map's own copy of the terrain heights (Map::getTerrainElevation): no wait on the render
    // thread. NaN stands for "no height": terrain is off or the DEM under the coordinate has not loaded.
    const std::optional<double> elevation = map->getTerrainElevation(mln::LatLng(latitude, longitude));
    return jni::jdouble(elevation ? *elevation : std::numeric_limits<double>::quiet_NaN());
}

void NativeMapView::setTerrainSkirtLength(JNIEnv&, jni::jint length) {
    map->setTerrainSkirtLength(static_cast<mln::TerrainSkirtLength>(length));
}

jni::jint NativeMapView::getTerrainSkirtLength(JNIEnv&) {
    return jni::jint(static_cast<int>(map->getTerrainSkirtLength()));
}

void NativeMapView::setTerrainHazeColor(JNIEnv&, jni::jint argb) {
    // An Android color is non-premultiplied ARGB, and mln::Color is premultiplied.
    const auto bits = static_cast<std::uint32_t>(argb);
    const float a = static_cast<float>((bits >> 24) & 0xFF) / 255.0f;
    const float r = static_cast<float>((bits >> 16) & 0xFF) / 255.0f;
    const float g = static_cast<float>((bits >> 8) & 0xFF) / 255.0f;
    const float b = static_cast<float>(bits & 0xFF) / 255.0f;
    map->setTerrainHaze(mln::Color{r * a, g * a, b * a, a}, map->getTerrainHazeRange());
}

jni::jint NativeMapView::getTerrainHazeColor(JNIEnv&) {
    const mln::Color color = map->getTerrainHazeColor();
    // Back to non-premultiplied ARGB, rounded so a color set from an Android color reads back as set.
    const auto channel = [&](float premultiplied) {
        const float value = color.a > 0.0f ? premultiplied / color.a : premultiplied;
        return static_cast<std::uint32_t>(std::lround(std::clamp(value, 0.0f, 1.0f) * 255.0f));
    };
    const auto alpha = static_cast<std::uint32_t>(std::lround(std::clamp(color.a, 0.0f, 1.0f) * 255.0f));
    return jni::jint(static_cast<std::int32_t>((alpha << 24) | (channel(color.r) << 16) | (channel(color.g) << 8) |
                                               channel(color.b)));
}

void NativeMapView::setTerrainHazeRange(JNIEnv&, jni::jfloat range) {
    map->setTerrainHaze(map->getTerrainHazeColor(), range);
}

jni::jfloat NativeMapView::getTerrainHazeRange(JNIEnv&) {
    return jni::jfloat(map->getTerrainHazeRange());
}

void NativeMapView::setCenterClampedToGround(JNIEnv&, jni::jboolean clamped) {
    map->setCenterClampedToGround(clamped);
}

jni::jboolean NativeMapView::getCenterClampedToGround(JNIEnv&) {
    return jni::jboolean(map->getCenterClampedToGround());
}

void NativeMapView::setDebugAboveGroundLog(JNIEnv&, jni::jboolean enabled) {
    map->setDebugAboveGroundLog(enabled);
}

void NativeMapView::setTileLodPitchThreshold(JNIEnv&, jni::jdouble threshold) {
    map->setTileLodPitchThreshold(threshold);
}

jni::jdouble NativeMapView::getTileLodPitchThreshold(JNIEnv&) {
    return jni::jdouble(map->getTileLodPitchThreshold());
}

void NativeMapView::setTileLodZoomShift(JNIEnv&, jni::jdouble shift) {
    map->setTileLodZoomShift(shift);
}

jni::jdouble NativeMapView::getTileLodZoomShift(JNIEnv&) {
    return jni::jdouble(map->getTileLodZoomShift());
}

mln::Map& NativeMapView::getMap() {
    return *map;
}

void NativeMapView::triggerRepaint(JNIEnv&) {
    assert(map);
    map->triggerRepaint();
}

jni::jboolean NativeMapView::isRenderingStatsViewEnabled(JNIEnv&) {
    assert(map);
    return jni::jboolean(map->isRenderingStatsViewEnabled());
}

void NativeMapView::enableRenderingStatsView(JNIEnv&, jni::jboolean value) {
    assert(map);
    map->enableRenderingStatsView(value);
}

void NativeMapView::setFrustumOffset(JNIEnv& env, const jni::Object<RectF>& padding) {
    mln::EdgeInsets offset = {RectF::getTop(env, padding),
                              RectF::getLeft(env, padding),
                              RectF::getBottom(env, padding),
                              RectF::getRight(env, padding)};
    map->setFrustumOffset(offset);
}

int NativeMapView::getRenderedFeatureCount(JNIEnv& env,
                                           const jni::String& featureId_,
                                           const jni::String& layerId_,
                                           const jni::String& sourceId_) {
    const auto featureId = featureId_ ? jni::Make<std::string>(env, featureId_) : std::optional<std::string>{};
    const auto layerId = layerId_ ? jni::Make<std::string>(env, layerId_) : std::optional<std::string>{};
    const auto sourceId = sourceId_ ? jni::Make<std::string>(env, sourceId_) : std::optional<std::string>{};
    return map->getRenderedFeatureCount(featureId, layerId, sourceId);
}

jni::Local<jni::Object<java::util::Map>> NativeMapView::getRenderedFeatures(JNIEnv& env,
                                                                            const jni::String& featureId_,
                                                                            const jni::String& layerId_,
                                                                            const jni::String& sourceId_) {
    const auto featureId = featureId_ ? std::optional<std::string>(jni::Make<std::string>(env, featureId_))
                                      : std::nullopt;
    const auto layerId = layerId_ ? std::optional<std::string>(jni::Make<std::string>(env, layerId_)) : std::nullopt;
    const auto sourceId = sourceId_ ? std::optional<std::string>(jni::Make<std::string>(env, sourceId_)) : std::nullopt;

    const auto& rendered = map->getRenderedFeatures();
    if (!featureId && !layerId && !sourceId) {
        return RenderingStats::makeRenderedFeatures(env, rendered);
    }

    gfx::RenderingStats::FrameRenderedFeaturesMap filtered;
    for (const auto& [sourceLayer, features] : rendered) {
        if (sourceId && sourceLayer.sourceID != *sourceId) {
            continue;
        }
        if (layerId && sourceLayer.layerID != *layerId) {
            continue;
        }
        if (!featureId) {
            filtered.emplace(sourceLayer, features);
            continue;
        }
        if (const auto it = features.find(*featureId); it != features.end()) {
            gfx::RenderingStats::LayerFeaturesMap matched;
            matched.emplace(it->first, it->second);
            filtered.emplace(sourceLayer, std::move(matched));
        }
    }
    return RenderingStats::makeRenderedFeatures(env, filtered);
}

void NativeMapView::setCaptureRenderedFeatureInfo(JNIEnv&, jni::jboolean capture) {
    map->setCaptureRenderedFeatureInfo(capture);
}

jni::jboolean NativeMapView::getCaptureRenderedFeatureInfo(JNIEnv&) {
    return jni::jboolean(map->captureRenderedFeatureInfo());
}

void NativeMapView::setCaptureRenderedFeatureProperties(JNIEnv& env, const jni::Array<jni::String>& propertyNames) {
    if (!propertyNames) {
        map->setCaptureRenderedFeatureProperties(RenderedFeatureProperties::all());
        return;
    }
    auto names = android::conversion::toVector(env, propertyNames);
    if (names.empty()) {
        map->setCaptureRenderedFeatureProperties(RenderedFeatureProperties::none());
        return;
    }
    map->setCaptureRenderedFeatureProperties(RenderedFeatureProperties::named(std::move(names)));
}

jni::Local<jni::Array<jni::String>> NativeMapView::getCaptureRenderedFeatureProperties(JNIEnv& env) {
    const auto properties = map->getCaptureRenderedFeatureProperties();
    if (properties.capturesAll()) {
        return jni::Local<jni::Array<jni::String>>();
    }
    return android::conversion::toArray(env, properties.selectedNames());
}

// Static methods //

void NativeMapView::registerNative(jni::JNIEnv& env) {
    // Lookup the class
    static auto& javaClass = jni::Class<NativeMapView>::Singleton(env);

#define METHOD(MethodPtr, name) jni::MakeNativePeerMethod<decltype(MethodPtr), (MethodPtr)>(name)

    // Register the peer
    jni::RegisterNativePeer<NativeMapView>(
        env,
        javaClass,
        "nativePtr",
        jni::MakePeer<NativeMapView,
                      const jni::Object<NativeMapView>&,
                      const jni::Object<FileSource>&,
                      const jni::Object<MapRenderer>&,
                      const jni::Object<NativeMapOptions>&>,
        "nativeInitialize",
        "nativeDestroy",
        METHOD(&NativeMapView::resizeView, "nativeResizeView"),
        METHOD(&NativeMapView::getStyleUrl, "nativeGetStyleUrl"),
        METHOD(&NativeMapView::setStyleUrl, "nativeSetStyleUrl"),
        METHOD(&NativeMapView::getStyleJson, "nativeGetStyleJson"),
        METHOD(&NativeMapView::setStyleJson, "nativeSetStyleJson"),
        METHOD(&NativeMapView::cancelTransitions, "nativeCancelTransitions"),
        METHOD(&NativeMapView::setGestureInProgress, "nativeSetGestureInProgress"),
        METHOD(&NativeMapView::moveBy, "nativeMoveBy"),
        METHOD(&NativeMapView::jumpTo, "nativeJumpTo"),
        METHOD(&NativeMapView::easeTo, "nativeEaseTo"),
        METHOD(&NativeMapView::flyTo, "nativeFlyTo"),
        METHOD(&NativeMapView::getLatLng, "nativeGetLatLng"),
        METHOD(&NativeMapView::setLatLng, "nativeSetLatLng"),
        METHOD(&NativeMapView::getCameraForLatLngBounds, "nativeGetCameraForLatLngBounds"),
        METHOD(&NativeMapView::getCameraForGeometry, "nativeGetCameraForGeometry"),
        METHOD(&NativeMapView::setReachability, "nativeSetReachability"),
        METHOD(&NativeMapView::resetPosition, "nativeResetPosition"),
        METHOD(&NativeMapView::getPitch, "nativeGetPitch"),
        METHOD(&NativeMapView::setPitch, "nativeSetPitch"),
        METHOD(&NativeMapView::getZoom, "nativeGetZoom"),
        METHOD(&NativeMapView::setZoom, "nativeSetZoom"),
        METHOD(&NativeMapView::resetZoom, "nativeResetZoom"),
        METHOD(&NativeMapView::setMinZoom, "nativeSetMinZoom"),
        METHOD(&NativeMapView::getMinZoom, "nativeGetMinZoom"),
        METHOD(&NativeMapView::setMaxZoom, "nativeSetMaxZoom"),
        METHOD(&NativeMapView::getMaxZoom, "nativeGetMaxZoom"),
        METHOD(&NativeMapView::setMinPitch, "nativeSetMinPitch"),
        METHOD(&NativeMapView::getMinPitch, "nativeGetMinPitch"),
        METHOD(&NativeMapView::setMaxPitch, "nativeSetMaxPitch"),
        METHOD(&NativeMapView::getMaxPitch, "nativeGetMaxPitch"),
        METHOD(&NativeMapView::rotateBy, "nativeRotateBy"),
        METHOD(&NativeMapView::setBearing, "nativeSetBearing"),
        METHOD(&NativeMapView::setBearingXY, "nativeSetBearingXY"),
        METHOD(&NativeMapView::getBearing, "nativeGetBearing"),
        METHOD(&NativeMapView::resetNorth, "nativeResetNorth"),
        METHOD(&NativeMapView::setVisibleCoordinateBounds, "nativeSetVisibleCoordinateBounds"),
        METHOD(&NativeMapView::scheduleSnapshot, "nativeTakeSnapshot"),
        METHOD(&NativeMapView::getCameraPosition, "nativeGetCameraPosition"),
        METHOD(&NativeMapView::updateMarker, "nativeUpdateMarker"),
        METHOD(&NativeMapView::addMarkers, "nativeAddMarkers"),
        METHOD(&NativeMapView::setDebug, "nativeSetDebug"),
        METHOD(&NativeMapView::getDebug, "nativeGetDebug"),
        METHOD(&NativeMapView::getActionJournalLogFiles, "nativeGetActionJournalLogFiles"),
        METHOD(&NativeMapView::getActionJournalLog, "nativeGetActionJournalLog"),
        METHOD(&NativeMapView::clearActionJournalLog, "nativeClearActionJournalLog"),
        METHOD(&NativeMapView::isFullyLoaded, "nativeIsFullyLoaded"),
        METHOD(&NativeMapView::onLowMemory, "nativeOnLowMemory"),
        METHOD(&NativeMapView::getMetersPerPixelAtLatitude, "nativeGetMetersPerPixelAtLatitude"),
        METHOD(&NativeMapView::projectedMetersForLatLng, "nativeProjectedMetersForLatLng"),
        METHOD(&NativeMapView::pixelForLatLng, "nativePixelForLatLng"),
        METHOD(&NativeMapView::pixelsForLatLngs, "nativePixelsForLatLngs"),
        METHOD(&NativeMapView::getVisibleCoordinateBounds, "nativeGetVisibleCoordinateBounds"),
        METHOD(&NativeMapView::latLngForProjectedMeters, "nativeLatLngForProjectedMeters"),
        METHOD(&NativeMapView::latLngForPixel, "nativeLatLngForPixel"),
        METHOD(&NativeMapView::latLngForPixelAtCenterAltitude, "nativeLatLngForPixelAtCenterAltitude"),
        METHOD(&NativeMapView::latLngsForPixels, "nativeLatLngsForPixels"),
        METHOD(&NativeMapView::addPolylines, "nativeAddPolylines"),
        METHOD(&NativeMapView::addPolygons, "nativeAddPolygons"),
        METHOD(&NativeMapView::updatePolyline, "nativeUpdatePolyline"),
        METHOD(&NativeMapView::updatePolygon, "nativeUpdatePolygon"),
        METHOD(&NativeMapView::removeAnnotations, "nativeRemoveAnnotations"),
        METHOD(&NativeMapView::addAnnotationIcon, "nativeAddAnnotationIcon"),
        METHOD(&NativeMapView::removeAnnotationIcon, "nativeRemoveAnnotationIcon"),
        METHOD(&NativeMapView::getTopOffsetPixelsForAnnotationSymbol, "nativeGetTopOffsetPixelsForAnnotationSymbol"),
        METHOD(&NativeMapView::getTransitionOptions, "nativeGetTransitionOptions"),
        METHOD(&NativeMapView::setTransitionOptions, "nativeSetTransitionOptions"),
        METHOD(&NativeMapView::queryPointAnnotations, "nativeQueryPointAnnotations"),
        METHOD(&NativeMapView::queryShapeAnnotations, "nativeQueryShapeAnnotations"),
        METHOD(&NativeMapView::queryRenderedFeaturesForPoint, "nativeQueryRenderedFeaturesForPoint"),
        METHOD(&NativeMapView::queryRenderedFeaturesForBox, "nativeQueryRenderedFeaturesForBox"),
        METHOD(&NativeMapView::setFeatureState, "nativeSetFeatureState"),
        METHOD(&NativeMapView::getFeatureState, "nativeGetFeatureState"),
        METHOD(&NativeMapView::removeFeatureState, "nativeRemoveFeatureState"),
        METHOD(&NativeMapView::setGlobalStateProperty, "nativeSetGlobalStateProperty"),
        METHOD(&NativeMapView::getGlobalState, "nativeGetGlobalState"),
        METHOD(&NativeMapView::getLight, "nativeGetLight"),
        METHOD(&NativeMapView::setTerrain, "nativeSetTerrain"),
        METHOD(&NativeMapView::removeTerrain, "nativeRemoveTerrain"),
        METHOD(&NativeMapView::getTerrainSourceId, "nativeGetTerrainSourceId"),
        METHOD(&NativeMapView::getTerrainExaggeration, "nativeGetTerrainExaggeration"),
        METHOD(&NativeMapView::getLayers, "nativeGetLayers"),
        METHOD(&NativeMapView::getLayer, "nativeGetLayer"),
        METHOD(&NativeMapView::addLayer, "nativeAddLayer"),
        METHOD(&NativeMapView::addLayerAbove, "nativeAddLayerAbove"),
        METHOD(&NativeMapView::addLayerAt, "nativeAddLayerAt"),
        METHOD(&NativeMapView::removeLayerAt, "nativeRemoveLayerAt"),
        METHOD(&NativeMapView::removeLayer, "nativeRemoveLayer"),
        METHOD(&NativeMapView::getSources, "nativeGetSources"),
        METHOD(&NativeMapView::getSource, "nativeGetSource"),
        METHOD(&NativeMapView::addSource, "nativeAddSource"),
        METHOD(&NativeMapView::removeSource, "nativeRemoveSource"),
        METHOD(&NativeMapView::addImage, "nativeAddImage"),
        METHOD(&NativeMapView::addImages, "nativeAddImages"),
        METHOD(&NativeMapView::removeImage, "nativeRemoveImage"),
        METHOD(&NativeMapView::getImage, "nativeGetImage"),
        METHOD(&NativeMapView::setLatLngBounds, "nativeSetLatLngBounds"),
        METHOD(&NativeMapView::setPrefetchTiles, "nativeSetPrefetchTiles"),
        METHOD(&NativeMapView::getPrefetchTiles, "nativeGetPrefetchTiles"),
        METHOD(&NativeMapView::setPrefetchZoomDelta, "nativeSetPrefetchZoomDelta"),
        METHOD(&NativeMapView::getPrefetchZoomDelta, "nativeGetPrefetchZoomDelta"),
        METHOD(&NativeMapView::setTileCacheEnabled, "nativeSetTileCacheEnabled"),
        METHOD(&NativeMapView::getTileCacheEnabled, "nativeGetTileCacheEnabled"),
        METHOD(&NativeMapView::setTileLodMinRadius, "nativeSetTileLodMinRadius"),
        METHOD(&NativeMapView::getTileLodMinRadius, "nativeGetTileLodMinRadius"),
        METHOD(&NativeMapView::setTileLodScale, "nativeSetTileLodScale"),
        METHOD(&NativeMapView::getTileLodScale, "nativeGetTileLodScale"),
        METHOD(&NativeMapView::setTerrainLoadMode, "nativeSetTerrainLoadMode"),
        METHOD(&NativeMapView::getTerrainLoadMode, "nativeGetTerrainLoadMode"),
        METHOD(&NativeMapView::anchorCenterOnTerrain, "nativeAnchorCenterOnTerrain"),
        METHOD(&NativeMapView::setCenterAltitudeKeepingView, "nativeSetCenterAltitudeKeepingView"),
        METHOD(&NativeMapView::getCenterAltitude, "nativeGetCenterAltitude"),
        METHOD(&NativeMapView::setFieldOfView, "nativeSetFieldOfView"),
        METHOD(&NativeMapView::getFieldOfView, "nativeGetFieldOfView"),
        METHOD(&NativeMapView::setCenterFromEye, "nativeSetCenterFromEye"),
        METHOD(&NativeMapView::getTerrainElevation, "nativeGetTerrainElevation"),
        METHOD(&NativeMapView::setTerrainSkirtLength, "nativeSetTerrainSkirtLength"),
        METHOD(&NativeMapView::getTerrainSkirtLength, "nativeGetTerrainSkirtLength"),
        METHOD(&NativeMapView::setTerrainHazeColor, "nativeSetTerrainHazeColor"),
        METHOD(&NativeMapView::getTerrainHazeColor, "nativeGetTerrainHazeColor"),
        METHOD(&NativeMapView::setTerrainHazeRange, "nativeSetTerrainHazeRange"),
        METHOD(&NativeMapView::getTerrainHazeRange, "nativeGetTerrainHazeRange"),
        METHOD(&NativeMapView::setCenterClampedToGround, "nativeSetCenterClampedToGround"),
        METHOD(&NativeMapView::getCenterClampedToGround, "nativeGetCenterClampedToGround"),
        METHOD(&NativeMapView::setDebugAboveGroundLog, "nativeSetDebugAboveGroundLog"),
        METHOD(&NativeMapView::setTileLodPitchThreshold, "nativeSetTileLodPitchThreshold"),
        METHOD(&NativeMapView::getTileLodPitchThreshold, "nativeGetTileLodPitchThreshold"),
        METHOD(&NativeMapView::setTileLodZoomShift, "nativeSetTileLodZoomShift"),
        METHOD(&NativeMapView::getTileLodZoomShift, "nativeGetTileLodZoomShift"),
        METHOD(&NativeMapView::triggerRepaint, "nativeTriggerRepaint"),
        METHOD(&NativeMapView::isRenderingStatsViewEnabled, "nativeIsRenderingStatsViewEnabled"),
        METHOD(&NativeMapView::enableRenderingStatsView, "nativeEnableRenderingStatsView"),
        METHOD(&NativeMapView::setFrustumOffset, "nativeSetFrustumOffset"),
        METHOD(&NativeMapView::getRenderedFeatureCount, "nativeGetRenderedFeatureCount"),
        METHOD(&NativeMapView::getRenderedFeatures, "nativeGetRenderedFeatures"),
        METHOD(&NativeMapView::setCaptureRenderedFeatureInfo, "nativeSetCaptureRenderedFeatureInfo"),
        METHOD(&NativeMapView::getCaptureRenderedFeatureInfo, "nativeGetCaptureRenderedFeatureInfo"),
        METHOD(&NativeMapView::setCaptureRenderedFeatureProperties, "nativeSetCaptureRenderedFeatureProperties"),
        METHOD(&NativeMapView::getCaptureRenderedFeatureProperties, "nativeGetCaptureRenderedFeatureProperties"));
}

void NativeMapView::onRegisterShaders(gfx::ShaderRegistry&) {};

// Shader compilation
void NativeMapView::onPreCompileShader(shaders::BuiltIn id,
                                       gfx::Backend::Type type,
                                       const std::string& additionalDefines) {
    assert(vm != nullptr);
    withNativePeer(javaPeer, [&](auto& env, const jni::Class<NativeMapView>& cls, const auto& peer) {
        static auto onPreCompileShader = cls.GetMethod<void(jni::jint, jni::jint, jni::String)>(env,
                                                                                                "onPreCompileShader");
        peer.Call(env,
                  onPreCompileShader,
                  static_cast<jni::jint>(id),
                  static_cast<jni::jint>(type),
                  jni::Make<jni::String>(env, additionalDefines));
    });
}

void NativeMapView::onPostCompileShader(shaders::BuiltIn id,
                                        gfx::Backend::Type type,
                                        const std::string& additionalDefines) {
    assert(vm != nullptr);
    withNativePeer(javaPeer, [&](auto& env, const jni::Class<NativeMapView>& cls, const auto& peer) {
        static auto onPostCompileShader = cls.GetMethod<void(jni::jint, jni::jint, jni::String)>(env,
                                                                                                 "onPostCompileShader");
        peer.Call(env,
                  onPostCompileShader,
                  static_cast<jni::jint>(id),
                  static_cast<jni::jint>(type),
                  jni::Make<jni::String>(env, additionalDefines));
    });
}

void NativeMapView::onShaderCompileFailed(shaders::BuiltIn id,
                                          gfx::Backend::Type type,
                                          const std::string& additionalDefines) {
    assert(vm != nullptr);
    withNativePeer(javaPeer, [&](auto& env, const jni::Class<NativeMapView>& cls, const auto& peer) {
        static auto onShaderCompileFailed = cls.GetMethod<void(jni::jint, jni::jint, jni::String)>(
            env, "onShaderCompileFailed");
        peer.Call(env,
                  onShaderCompileFailed,
                  static_cast<jni::jint>(id),
                  static_cast<jni::jint>(type),
                  jni::Make<jni::String>(env, additionalDefines));
    });
}

// Glyph requests
void NativeMapView::onGlyphsLoaded(const FontStack& stack, const GlyphRange& range) {
    assert(vm != nullptr);
    withNativePeer(javaPeer, [&](auto& env, const jni::Class<NativeMapView>& cls, const auto& peer) {
        static const auto onGlyphsLoaded = cls.GetMethod<void(jni::Array<jni::String>, jni::jint, jni::jint)>(
            env, "onGlyphsLoaded");

        auto fontStack = jni::Array<jni::String>::New(env, stack.size());
        for (std::size_t i = 0; i < stack.size(); i++) {
            fontStack.Set(env, i, jni::Make<jni::String>(env, stack.at(i)));
        }

        peer.Call(env, onGlyphsLoaded, fontStack, range.first, range.second);
    });
}

void NativeMapView::onGlyphsError(const FontStack& stack, const GlyphRange& range, std::exception_ptr) {
    assert(vm != nullptr);
    withNativePeer(javaPeer, [&](auto& env, const jni::Class<NativeMapView>& cls, const auto& peer) {
        static auto onGlyphsError = cls.GetMethod<void(jni::Array<jni::String>, jni::jint, jni::jint)>(env,
                                                                                                       "onGlyphsError");

        auto fontStack = jni::Array<jni::String>::New(env, stack.size());
        for (std::size_t i = 0; i < stack.size(); i++) {
            fontStack.Set(env, i, jni::Make<jni::String>(env, stack.at(i)));
        }

        peer.Call(env, onGlyphsError, fontStack, range.first, range.second);
    });
}

void NativeMapView::onGlyphsRequested(const FontStack& stack, const GlyphRange& range) {
    assert(vm != nullptr);
    withNativePeer(javaPeer, [&](auto& env, const jni::Class<NativeMapView>& cls, const auto& peer) {
        static auto onGlyphsRequested = cls.GetMethod<void(jni::Array<jni::String>, jni::jint, jni::jint)>(
            env, "onGlyphsRequested");

        auto fontStack = jni::Array<jni::String>::New(env, stack.size());
        for (std::size_t i = 0; i < stack.size(); i++) {
            fontStack.Set(env, i, jni::Make<jni::String>(env, stack.at(i)));
        }

        peer.Call(env, onGlyphsRequested, fontStack, range.first, range.second);
    });
}

// Tile requests
void NativeMapView::onTileAction(mln::TileOperation op, const OverscaledTileID& id, const std::string& sourceID) {
    assert(vm != nullptr);
    withNativePeer(javaPeer, [&](auto& env, const jni::Class<NativeMapView>& cls, const auto& peer) {
        static auto onTileAction = cls.GetMethod<void(jni::Object<mln::android::TileOperation>,
                                                      jni::jint,
                                                      jni::jint,
                                                      jni::jint,
                                                      jni::jint,
                                                      jni::jint,
                                                      jni::String)>(env, "onTileAction");
        peer.Call(env,
                  onTileAction,
                  mln::android::TileOperation::Create(env, op),
                  static_cast<jni::jint>(id.canonical.x),
                  static_cast<jni::jint>(id.canonical.y),
                  static_cast<jni::jint>(id.canonical.z),
                  static_cast<jni::jint>(id.wrap),
                  static_cast<jni::jint>(id.overscaledZ),
                  jni::Make<jni::String>(env, sourceID));
    });
}

// Sprite requests
void NativeMapView::onSpriteLoaded(const std::optional<style::Sprite>& sprite) {
    assert(vm != nullptr);
    withNativePeer(javaPeer, [&](auto& env, const jni::Class<NativeMapView>& cls, const auto& peer) {
        static const auto onSpriteLoaded = cls.GetMethod<void(jni::String, jni::String)>(env, "onSpriteLoaded");
        if (sprite) {
            peer.Call(env,
                      onSpriteLoaded,
                      jni::Make<jni::String>(env, sprite->id),
                      jni::Make<jni::String>(env, sprite->spriteURL));
        } else {
            const auto empty = jni::Make<jni::String>(env, "");
            peer.Call(env, onSpriteLoaded, empty, empty);
        }
    });
}

void NativeMapView::onSpriteError(const std::optional<style::Sprite>& sprite, std::exception_ptr) {
    assert(vm != nullptr);
    withNativePeer(javaPeer, [&](auto& env, const jni::Class<NativeMapView>& cls, const auto& peer) {
        static auto onSpriteError = cls.GetMethod<void(jni::String, jni::String)>(env, "onSpriteError");
        const auto id = jni::Make<jni::String>(env, sprite ? sprite->id : std::string{});
        const auto url = jni::Make<jni::String>(env, sprite ? sprite->spriteURL : std::string{});
        peer.Call(env, onSpriteError, id, url);
    });
}

void NativeMapView::onSpriteRequested(const std::optional<style::Sprite>& sprite) {
    assert(vm != nullptr);
    withNativePeer(javaPeer, [&](auto& env, const jni::Class<NativeMapView>& cls, const auto& peer) {
        static const auto onSpriteRequested = cls.GetMethod<void(jni::String, jni::String)>(env, "onSpriteRequested");
        const auto id = jni::Make<jni::String>(env, sprite ? sprite->id : std::string{});
        const auto url = jni::Make<jni::String>(env, sprite ? sprite->spriteURL : std::string{});
        peer.Call(env, onSpriteRequested, id, url);
    });
}

void NativeMapView::onRenderError(std::exception_ptr error) {
    assert(vm != nullptr);
    withNativePeer(javaPeer, [&](auto& env, const jni::Class<NativeMapView>& cls, const auto& peer) {
        static auto onRenderError = cls.GetMethod<void(jni::String)>(env, "onRenderError");
        peer.Call(env, onRenderError, jni::Make<jni::String>(env, util::toString(error)));
    });
}

void NativeMapView::onSymbolError(const std::string& message) {
    assert(vm != nullptr);

    android::UniqueEnv _env = android::AttachEnv();
    static auto& javaClass = jni::Class<NativeMapView>::Singleton(*_env);
    static auto onSymbolError = javaClass.GetMethod<void(jni::String)>(*_env, "onSymbolError");
    auto weakReference = javaPeer.get(*_env);
    if (weakReference) {
        weakReference.Call(*_env, onSymbolError, jni::Make<jni::String>(*_env, message));
    }
}

} // namespace mln::android
