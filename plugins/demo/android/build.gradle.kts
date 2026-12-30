plugins {
    id("com.android.library") version "9.1.1" apply false
    id("com.android.application") version "9.1.1" apply false
}

// With -Pmaplibre.sdkVersion=<version>, such as 13.9.0, the modules build against that release of the SDK with the
// plugin API from Maven Central instead of the SDK in platform/android, see plugins/tools/build-android-aar.sh. Every
// flavor with the plugin API ships the same plugin API header and Java API.
providers.gradleProperty("maplibre.sdkVersion").orNull?.let { sdkVersion ->
    subprojects {
        configurations.configureEach {
            resolutionStrategy.dependencySubstitution {
                substitute(module("org.maplibre.gl:android-sdk"))
                    .using(module("org.maplibre.gl:android-sdk-vulkan-opengl-with-plugin-api:$sdkVersion"))
            }
        }
    }
}
