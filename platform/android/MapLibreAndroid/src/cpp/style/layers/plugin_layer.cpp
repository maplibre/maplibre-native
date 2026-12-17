#include "plugin_layer.hpp"

#include "layer_manager.hpp"
#include "../android_conversion.hpp"

#include <mln/layermanager/layer_manager.hpp>
#include <mln/style/conversion_impl.hpp>
#include <mln/style/style_property.hpp>

#include <string>

namespace mln {
namespace android {

namespace {

std::unique_ptr<mln::style::Layer> createCoreLayer(jni::JNIEnv& env,
                                                   const jni::String& jLayerId,
                                                   const jni::String& jType,
                                                   const jni::Object<>& options) {
    const auto layerId = jni::Make<std::string>(env, jLayerId);
    const auto type = jni::Make<std::string>(env, jType);

    auto* manager = LayerManagerAndroid::get();
    if (!manager->isPluginLayerType(type)) {
        // A type the manager knows but no plugin registered is a built-in one.
        const std::string message = manager->hasLayerType(type)
                                        ? "\"" + type + "\" is a built-in layer type; use its Layer class instead"
                                        : "No plugin registered the layer type \"" + type + "\"";
        jni::ThrowNew(env, jni::FindClass(env, "java/lang/IllegalArgumentException"), message.c_str());
    }

    mln::style::conversion::Error error;
    auto layer = manager->createLayer(type, layerId, mln::style::conversion::Convertible(Value(env, options)), error);
    if (!layer) {
        jni::ThrowNew(env, jni::FindClass(env, "java/lang/IllegalArgumentException"), error.message.c_str());
    }
    return layer;
}

} // namespace

/**
 * Creates an owning peer object (for layers not attached to the map) from the JVM side
 */
PluginLayer::PluginLayer(jni::JNIEnv& env, jni::String& layerId, jni::String& type, jni::Object<>& options)
    : Layer(createCoreLayer(env, layerId, type, options)) {}

/**
 * Creates a non-owning peer object (for layers currently attached to the map)
 */
PluginLayer::PluginLayer(mln::style::Layer& coreLayer)
    : Layer(coreLayer) {}

/**
 * Creates an owning peer object (for layers not attached to the map)
 */
PluginLayer::PluginLayer(std::unique_ptr<mln::style::Layer> coreLayer)
    : Layer(std::move(coreLayer)) {}

PluginLayer::~PluginLayer() = default;

jni::Local<jni::String> PluginLayer::getType(jni::JNIEnv& env) {
    auto layer = layerPtr.get();
    if (!layer) {
        return jni::Make<jni::String>(env, "");
    }
    return jni::Make<jni::String>(env, layer->getTypeInfo()->type);
}

jni::Local<jni::Object<gson::JsonElement>> PluginLayer::getProperty(jni::JNIEnv& env, const jni::String& name) {
    auto layer = layerPtr.get();
    if (!layer) {
        return jni::Local<jni::Object<gson::JsonElement>>(env, nullptr);
    }

    const mln::style::StyleProperty property = layer->getProperty(jni::Make<std::string>(env, name));
    if (property.getKind() == mln::style::StyleProperty::Kind::Undefined) {
        return jni::Local<jni::Object<gson::JsonElement>>(env, nullptr);
    }
    return gson::JsonElement::New(env, property.getValue());
}

namespace {
jni::Local<jni::Object<Layer>> newJavaPeer(jni::JNIEnv& env, Layer* layer) {
    static auto& javaClass = jni::Class<PluginLayer>::Singleton(env);
    static auto constructor = javaClass.GetConstructor<jni::jlong>(env);
    return javaClass.New(env, constructor, reinterpret_cast<jni::jlong>(layer));
}
} // namespace

jni::Local<jni::Object<Layer>> PluginLayer::createJavaPeer(jni::JNIEnv& env, mln::style::Layer& layer) {
    return newJavaPeer(env, new PluginLayer(layer));
}

jni::Local<jni::Object<Layer>> PluginLayer::createJavaPeer(jni::JNIEnv& env, std::unique_ptr<mln::style::Layer> layer) {
    return newJavaPeer(env, new PluginLayer(std::move(layer)));
}

void PluginLayer::registerNative(jni::JNIEnv& env) {
    // Lookup the class
    static auto& javaClass = jni::Class<PluginLayer>::Singleton(env);

#define METHOD(MethodPtr, name) jni::MakeNativePeerMethod<decltype(MethodPtr), (MethodPtr)>(name)

    // Register the peer
    jni::RegisterNativePeer<PluginLayer>(env,
                                         javaClass,
                                         "nativePtr",
                                         jni::MakePeer<PluginLayer, jni::String&, jni::String&, jni::Object<>&>,
                                         "initialize",
                                         "finalize",
                                         METHOD(&PluginLayer::getType, "nativeGetType"),
                                         METHOD(&PluginLayer::getProperty, "nativeGetProperty"));
}

} // namespace android
} // namespace mln
