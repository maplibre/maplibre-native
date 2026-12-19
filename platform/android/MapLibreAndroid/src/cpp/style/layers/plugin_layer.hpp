#pragma once

#include "layer.hpp"

#include <jni/jni.hpp>

#include <memory>

namespace mln {
namespace android {

/**
 * The Java peer of a layer whose type a plugin registered at runtime. Such a
 * type has no generated peer class, so this one peer serves them all through
 * the common Layer interface and properties set by name.
 */
class PluginLayer : public Layer {
public:
    using SuperTag = Layer;
    static constexpr auto Name() { return "org/maplibre/android/style/layers/PluginLayer"; };

    static void registerNative(jni::JNIEnv&);

    static jni::Local<jni::Object<Layer>> createJavaPeer(jni::JNIEnv&, mln::style::Layer&);
    static jni::Local<jni::Object<Layer>> createJavaPeer(jni::JNIEnv&, std::unique_ptr<mln::style::Layer>);

    PluginLayer(jni::JNIEnv&, jni::String& layerId, jni::String& type, jni::Object<>& options);

    explicit PluginLayer(mln::style::Layer&);

    explicit PluginLayer(std::unique_ptr<mln::style::Layer>);

    ~PluginLayer() override;

    jni::Local<jni::String> getType(jni::JNIEnv&);

    jni::Local<jni::Object<gson::JsonElement>> getProperty(jni::JNIEnv&, const jni::String& name);
}; // class PluginLayer

} // namespace android
} // namespace mln
