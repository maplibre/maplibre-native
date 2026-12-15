package org.maplibre.plugins.android

import org.maplibre.android.camera.CameraPosition
import org.maplibre.android.maps.Style
import org.maplibre.plugins.gltflayer.GltfLayerPlugin
import org.maplibre.plugins.ngonlayer.NgonLayerPlugin

/** A plugin demo: its style at a camera. To show another plugin, add an entry to [all]. */
class Demo(
    val id: String,
    val displayName: String,
    val style: String,
    val camera: CameraPosition,
    /** Registers the plugin's layer types. Returns false when the active renderer does not implement the plugin. */
    val register: () -> Boolean,
    /** Fills in the demo's style once it has loaded, and adds its controls to the screen. */
    val setUp: ((DemoScreen, Style) -> Unit)? = null,
) {
    companion object {
        val all = listOf(
            Demo(
                id = "ngon-layer",
                displayName = "N-gons",
                // plugins/demo/assets/styles/ngons.json, see app/build.gradle.kts.
                style = "asset://ngons.json",
                camera = CameraPosition.Builder().target(NgonDemo.center).zoom(15.9).tilt(40.0).bearing(0.0).build(),
                register = NgonLayerPlugin::register,
                setUp = NgonDemo::setUp,
            ),
            Demo(
                id = "gltf-layer",
                displayName = "glTF models",
                // plugins/demo/assets/styles/gltf.json, see app/build.gradle.kts.
                style = "asset://gltf.json",
                camera = CameraPosition.Builder().target(GltfDemo.center).zoom(17.3).tilt(60.0).bearing(20.0).build(),
                register = GltfLayerPlugin::register,
                setUp = GltfDemo::setUp,
            ),
        )

        fun find(id: String): Demo? = all.firstOrNull { it.id == id }
    }
}
