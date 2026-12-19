package org.maplibre.plugins.android

import android.util.Log
import android.widget.Switch
import org.maplibre.android.geometry.LatLng
import org.maplibre.android.maps.Style
import org.maplibre.android.style.expressions.Expression.eq
import org.maplibre.android.style.expressions.Expression.get
import org.maplibre.android.style.layers.LayoutPropertyValue
import org.maplibre.android.style.layers.PaintPropertyValue
import org.maplibre.android.style.layers.PluginLayer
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

        /**
         * The `model-material-colors` of the shaded box: the shade floor of its lit walls, which keep their own blue.
         * Its unlit top takes no floor, and the red box's material is unnamed, so both are left alone.
         */
        private fun materials(): String = """{"side":{"floor":$shadeFloor}}"""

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

    /**
     * Replaces the `models-on-top` layer of gltf.json with the same layer added at runtime, as an app adds a layer of a
     * plugin type that its style does not have.
     */
    private fun addModelsOnTopAtRuntime(screen: DemoScreen, style: Style) {
        val fromStyle = style.getLayer("models-on-top") as? PluginLayer
        if (fromStyle == null) {
            screen.report("The style has no gltf layer named models-on-top")
            return
        }
        val above = style.layers.map { it.id }.let { ids -> ids.getOrNull(ids.indexOf("models-on-top") + 1) }
        style.removeLayer(fromStyle)

        val layer = PluginLayer("models-on-top", "gltf", "models")
            .withFilter(eq(get("occluded"), false))
            .withProperties(
                LayoutPropertyValue("model-url", get("model")),
                PaintPropertyValue("model-occlusion", false),
                PaintPropertyValue("model-heading", get("heading")),
                PaintPropertyValue("model-scale", get("scale")),
                PaintPropertyValue("model-opacity", get("opacity")),
            )
        if (above != null) style.addLayerBelow(layer, above) else style.addLayer(layer)
        Log.i(TAG, "Added ${layer.id} of type ${layer.getType()}: model-scale = ${layer.getProperty("model-scale")}")
    }

    private const val TAG = "GltfDemo"

    /** Draws the models into the loaded style, with the controls that change them. */
    fun setUp(screen: DemoScreen, style: Style) {
        val context = screen.context
        val models = Models()
        addModelsOnTopAtRuntime(screen, style)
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
