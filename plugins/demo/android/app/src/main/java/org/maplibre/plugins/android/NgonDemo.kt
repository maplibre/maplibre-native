package org.maplibre.plugins.android

import android.graphics.Color
import android.graphics.Typeface
import android.util.TypedValue
import android.view.View
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.TextView
import org.maplibre.android.geometry.LatLng
import org.maplibre.android.maps.Style
import org.maplibre.android.style.sources.GeoJsonSource
import org.maplibre.geojson.Feature
import org.maplibre.geojson.Point
import kotlin.math.roundToInt
import kotlin.random.Random

/**
 * The `ngon` layer: a regular polygon drawn by a shader the plugin ships, for each point feature, as in the iOS demo.
 * Radius, corners, rotation, color, blur, opacity and stroke are paint properties read from the feature's properties,
 * so changing one of them only edits the feature's data.
 */
object NgonDemo {
    val center = LatLng(52.3731, 4.8922)

    /** The n-gon's feature properties, which the layer's paint expressions read. */
    private data class Ngon(
        val sides: Int = 5,
        val color: String = "#E76F51",
        val radius: Double = 60.0, // points
        val rotation: Double = 0.0, // degrees
        val opacity: Double = 1.0,
        val blur: Double = 0.0,
        val stroke: Double = 0.0, // outline width in points
        val outline: String = "#264653",
    ) {
        val properties: Map<String, Any>
            get() = mapOf(
                "sides" to sides, "color" to color, "radius" to radius, "rotation" to rotation, "opacity" to opacity,
                "blur" to blur, "stroke" to stroke, "outline" to outline,
            )

        fun feature(): Feature = Feature.fromGeometry(Point.fromLngLat(center.longitude, center.latitude)).apply {
            addNumberProperty("sides", sides)
            addStringProperty("color", color)
            addNumberProperty("radius", radius)
            addNumberProperty("rotation", rotation)
            addNumberProperty("opacity", opacity)
            addNumberProperty("blur", blur)
            addNumberProperty("stroke", stroke)
            addStringProperty("outline", outline)
        }

        companion object {
            fun random(): Ngon {
                fun rounded(value: Double) = (value * 100).roundToInt() / 100.0
                fun color() = hex(
                    Color.HSVToColor(
                        floatArrayOf(
                            Random.nextFloat() * 360,
                            0.45f + Random.nextFloat() * 0.45f,
                            0.6f + Random.nextFloat() * 0.35f,
                        ),
                    ),
                )
                return Ngon(
                    sides = Random.nextInt(3, 13),
                    color = color(),
                    radius = rounded(Random.nextDouble(24.0, 80.0)),
                    rotation = rounded(Random.nextDouble(0.0, 360.0)),
                    opacity = rounded(Random.nextDouble(0.5, 1.0)),
                    blur = if (Random.nextBoolean()) 0.0 else rounded(Random.nextDouble(0.1, 0.6)),
                    stroke = if (Random.nextBoolean()) 0.0 else rounded(Random.nextDouble(1.0, 8.0)),
                    outline = color(),
                )
            }
        }
    }

    /** Draws the n-gon into the loaded style, with its controls, a Map and JSON switch and a Randomize button. */
    fun setUp(screen: DemoScreen, style: Style) {
        val context = screen.context
        val source: GeoJsonSource? = style.demoSource("shapes", screen)
        // The layer, from ngons.json. Every paint property reads a feature property.
        val layer = prettyJSON(bundledStyleLayer(context, "ngons", "ngons"))
        var ngon = Ngon()

        // Every control edits the model, then draws it.
        var sync: () -> Unit = {}
        fun edit(change: (Ngon) -> Ngon) {
            ngon = change(ngon)
            sync()
        }
        val corners = DemoStepper(context, "Corners", 3, 12) { value -> edit { it.copy(sides = value) } }
        val color = DemoColorPicker(context, "Color") { value -> edit { it.copy(color = value) } }
        val radius = DemoSlider(context, "Radius", 8.0, 100.0) { value -> edit { it.copy(radius = value) } }
        val rotation = DemoSlider(context, "Rotation", 0.0, 360.0) { value -> edit { it.copy(rotation = value) } }
        val opacity = DemoSlider(context, "Opacity", 0.1, 1.0) { value -> edit { it.copy(opacity = value) } }
        val blur = DemoSlider(context, "Blur", 0.0, 1.0) { value -> edit { it.copy(blur = value) } }
        val stroke = DemoSlider(context, "Outline", 0.0, 8.0) { value -> edit { it.copy(stroke = value) } }
        val outline = DemoColorPicker(context, "Outline color") { value -> edit { it.copy(outline = value) } }
        val controls = controlBar(
            context,
            row(context, corners, color),
            radius,
            rotation,
            opacity,
            blur,
            row(context, stroke, outline),
        )

        // The style of the layer, and the properties of its feature, as JSON. It lies over the map, which stays in the
        // hierarchy, so switching tabs doesn't reload the style.
        val properties = code(screen)
        val padding = context.dp(16)
        val jsonView = ScrollView(context).apply {
            setBackgroundColor(Color.WHITE)
            visibility = View.GONE
            addView(
                LinearLayout(context).apply {
                    orientation = LinearLayout.VERTICAL
                    setPadding(padding, padding, padding, padding)
                    addView(heading(screen, "Layer"))
                    addView(code(screen).apply { text = layer })
                    addView(heading(screen, "Feature properties").apply { setPadding(0, padding, 0, paddingBottom) })
                    addView(properties)
                },
            )
        }

        // Draws the model and shows it in the controls and the JSON, when it has changed.
        var drawn: Ngon? = null
        sync = {
            if (drawn != ngon) {
                source?.setGeoJson(ngon.feature())
                corners.value = ngon.sides
                color.color = ngon.color
                radius.value = ngon.radius
                rotation.value = ngon.rotation
                opacity.value = ngon.opacity
                blur.value = ngon.blur
                stroke.value = ngon.stroke
                outline.color = ngon.outline
                properties.text = prettyJSON(ngon.properties)
                drawn = ngon
            }
        }

        screen.addHeader(
            DemoSegments(context, listOf("Map", "JSON")) { tab ->
                jsonView.visibility = if (tab == 1) View.VISIBLE else View.GONE
                controls.visibility = if (tab == 0) View.VISIBLE else View.GONE
            },
        )
        screen.addOverlay(jsonView)
        screen.setControls(controls)
        screen.setAction("Randomize") { edit { Ngon.random() } }
        sync()
    }

    private fun code(screen: DemoScreen) = TextView(screen.context).apply {
        typeface = Typeface.MONOSPACE
        setTextSize(TypedValue.COMPLEX_UNIT_SP, 12f)
        setTextIsSelectable(true)
    }

    private fun heading(screen: DemoScreen, title: String) = TextView(screen.context).apply {
        text = title
        setTypeface(typeface, Typeface.BOLD)
        setTextSize(TypedValue.COMPLEX_UNIT_SP, 17f)
        setPadding(0, 0, 0, screen.context.dp(6))
    }
}
