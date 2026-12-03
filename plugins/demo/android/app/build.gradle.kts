plugins {
    id("com.android.application")
}

android {
    namespace = "org.maplibre.plugins.android"
    compileSdk = 35

    defaultConfig {
        applicationId = "org.maplibre.plugindemo"
        minSdk = 23
        targetSdk = 35
        versionCode = 1
        versionName = "1.0"
    }

    flavorDimensions += "renderer"
    productFlavors {
        listOf("opengl", "vulkan", "multiBackend").forEach { renderer ->
            // Select the SDK flavor that exports the plugin API.
            create("${renderer}WithPluginApi") {
                dimension = "renderer"
                applicationIdSuffix = ".${renderer.lowercase()}"
                buildConfigField("boolean", "MULTI_BACKEND", (renderer == "multiBackend").toString())
            }
        }
    }

    sourceSets.getByName("main") {
        // The styles of the demos, which the iOS app bundles too, and the models of the glTF demo, which its style
        // names as asset://<file>.
        assets.srcDir("../../assets/styles")
        assets.srcDir("../../assets/models")
    }

    buildFeatures {
        buildConfig = true
    }
    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }
}

kotlin {
    jvmToolchain(17)
}

dependencies {
    // The generated wrapper of every plugin: settings.gradle.kts includes all of them.
    rootProject.subprojects.filter { it.path != project.path }.forEach { implementation(project(it.path)) }
    // Substituted with the local SDK by settings.gradle.kts, preserving renderer variants.
    implementation("org.maplibre.gl:android-sdk:0.0.0-local")
}
