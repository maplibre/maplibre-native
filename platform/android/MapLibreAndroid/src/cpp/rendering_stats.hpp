#pragma once

#include <mln/gfx/rendering_stats.hpp>

#include "java/util.hpp"

#include <jni.h>
#include <jni/jni.hpp>

namespace mln {
namespace android {

struct RenderingStats {
    static constexpr auto Name() { return "org/maplibre/android/maps/RenderingStats"; }

    static void registerNative(jni::JNIEnv& env);

    static jni::Local<jni::Object<RenderingStats>> Create(jni::JNIEnv&);
    static void Update(jni::JNIEnv&, jni::Object<RenderingStats>&, const gfx::RenderingStats&);

    /// `RenderingStats.SourceLayerID` to a list of `RenderingStats.FeatureInfo`.
    static jni::Local<jni::Object<java::util::Map>> makeRenderedFeatures(
        jni::JNIEnv&, const gfx::RenderingStats::FrameRenderedFeaturesMap&);
};

} // namespace android
} // namespace mln
