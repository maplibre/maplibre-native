package org.maplibre.plugins.android

import android.widget.Switch
import org.maplibre.android.geometry.LatLng
import org.maplibre.android.maps.Style
import org.maplibre.geojson.Feature
import org.maplibre.geojson.FeatureCollection
import org.maplibre.geojson.Point
import kotlin.math.PI
import kotlin.math.cos
import kotlin.math.sin

/**
 * The `gltf` layer: a 3D model drawn at each point feature, as in the iOS demo. Which model a feature is drawn as is
 * its `model-url` layout property, here read from the feature, so the boxes around the building alternate between two
 * models. The heading, size and opacity are paint properties. Whether the building hides the models behind it is the
 * `model-occlusion` paint property, which is the same for a whole layer, so gltf.json has a layer of each kind and a
 * feature's `occluded` property filters it into one of them. The blue boxes have an unlit top and lit walls, which
 * `model-material-colors` shades down to the shade floor.
 */
object GltfDemo {
    /** The middle of the building in gltf.json. */
    val center = LatLng(52.3731, 4.8922)

    private val urls = listOf("asset://box-red.glb", "asset://box-shaded.glb")

    /** The shaded box's own blue, in sRGB, which the top and the walls keep while the floor changes. */
    private const val SHADED_COLOR = "[0.349,0.584,0.955]"

    /** The models stand in a ring around the building, so that some of them are behind it. */
    private val positions: List<Point> = (0 until 8).map { index ->
        val angle = index / 8.0 * 2 * PI
        val meters = 40.0
        val metersPerDegree = 111_320.0
        Point.fromLngLat(
            center.longitude + meters * sin(angle) / (metersPerDegree * cos(center.latitude * PI / 180)),
            center.latitude + meters * cos(angle) / metersPerDegree,
        )
    }

    /** The feature properties of the models, which the layer's expressions read. */
    private class Models {
        var heading = 0.0 // degrees
        var scale = 8.0 // meters, the boxes being one unit on every side
        var opacity = 1.0
        var occlusion = true
        var shadeFloor = 0.32 // the layer's default

        /** The `model-material-colors` of the shaded box. The red box's material is unnamed, so it is left alone. */
        private fun materials(): String =
            """{"top":{"color":$SHADED_COLOR},"side":{"color":$SHADED_COLOR,"floor":$shadeFloor}}"""

        fun features(): FeatureCollection = FeatureCollection.fromFeatures(
            positions.mapIndexed { index, position ->
                Feature.fromGeometry(position).apply {
                    addStringProperty("model", urls[index % urls.size])
                    addNumberProperty("heading", heading)
                    addNumberProperty("scale", scale)
                    addNumberProperty("opacity", opacity)
                    addBooleanProperty("occluded", occlusion)
                    addStringProperty("materials", materials())
                }
            },
        )
    }

    /** Draws the models into the loaded style, with the controls that change them. */
    fun setUp(screen: DemoScreen, style: Style) {
        val context = screen.context
        val models = Models()
        val source = style.demoSource("models", screen)
        val sync = { source?.setGeoJson(models.features()) }
        sync()

        val occlusion = Switch(context).apply {
            text = "Hidden behind the building"
            isChecked = models.occlusion
            setOnCheckedChangeListener { _, checked ->
                models.occlusion = checked
                sync()
            }
        }
        val slider = { title: String, minimum: Double, maximum: Double, initial: Double, set: (Double) -> Unit ->
            DemoSlider(context, title, minimum, maximum) {
                set(it)
                sync()
            }.apply { value = initial }
        }
        screen.setControls(
            controlBar(
                context,
                occlusion,
                slider("Heading", 0.0, 360.0, models.heading) { models.heading = it },
                slider("Size", 2.0, 20.0, models.scale) { models.scale = it },
                slider("Opacity", 0.1, 1.0, models.opacity) { models.opacity = it },
                slider("Shading", 0.0, 1.0, models.shadeFloor) { models.shadeFloor = it },
            ),
        )
    }
}
