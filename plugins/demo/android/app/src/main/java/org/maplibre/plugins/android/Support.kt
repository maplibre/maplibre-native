package org.maplibre.plugins.android

import android.app.AlertDialog
import android.content.Context
import android.graphics.Color
import android.graphics.drawable.GradientDrawable
import android.util.TypedValue
import android.view.Gravity
import android.view.View
import android.widget.Button
import android.widget.LinearLayout
import android.widget.SeekBar
import android.widget.TextView
import org.json.JSONArray
import org.json.JSONObject
import org.maplibre.android.maps.Style
import org.maplibre.android.style.sources.GeoJsonSource
import kotlin.math.roundToInt

/** What a demo puts around its map, as the iOS demos do with SwiftUI. DemoActivity implements it. */
interface DemoScreen {
    val context: Context

    /** A text button at the end of the title bar. */
    fun setAction(title: String, onClick: () -> Unit)

    /** A view between the title bar and the map. */
    fun addHeader(view: View)

    /** A view over the map, which the demo shows and hides. */
    fun addOverlay(view: View)

    /** The bar under the map, from [controlBar]. */
    fun setControls(bar: View)

    /** Shows the first thing that went wrong over the map, so a broken plugin layer isn't a silent blank. */
    fun report(message: String)
}

/**
 * The GeoJSON source `id` that a bundled style declares empty, for the demo to fill. Plugin layers have no Java class,
 * so they come from the style document, and the demo only feeds their sources.
 */
fun Style.demoSource(id: String, screen: DemoScreen): GeoJsonSource? {
    val source = getSourceAs<GeoJsonSource>(id)
    if (source == null) screen.report("The style has no GeoJSON source named $id")
    return source
}

/** The layer `id` of a style bundled with the app (`plugins/demo/assets/styles/<style>.json`). */
fun bundledStyleLayer(context: Context, id: String, style: String): JSONObject? = runCatching {
    val document = JSONObject(context.assets.open("$style.json").bufferedReader().use { it.readText() })
    val layers = document.getJSONArray("layers")
    (0 until layers.length()).map { layers.getJSONObject(it) }.firstOrNull { it.optString("id") == id }
}.getOrNull()

/** Indented JSON with sorted keys and unescaped slashes, as the iOS demos print it. */
fun prettyJSON(value: Any?, indent: String = ""): String {
    val inner = "$indent  "
    return when (value) {
        is JSONObject -> prettyJSON(value.keys().asSequence().associateWith { value.get(it) }, indent)
        is JSONArray -> prettyJSON((0 until value.length()).map { value.get(it) }, indent)
        is Map<*, *> -> if (value.isEmpty()) {
            "{}"
        } else {
            value.entries.sortedBy { it.key.toString() }.joinToString(",\n", "{\n", "\n$indent}") {
                "$inner${quote(it.key.toString())} : ${prettyJSON(it.value, inner)}"
            }
        }
        is List<*> -> if (value.isEmpty()) {
            "[]"
        } else {
            value.joinToString(",\n", "[\n", "\n$indent]") { inner + prettyJSON(it, inner) }
        }
        is String -> quote(value)
        is Double, is Float -> {
            val number = (value as Number).toDouble()
            if (number == Math.rint(number) && !number.isInfinite()) number.toLong().toString() else number.toString()
        }
        null, JSONObject.NULL -> "null"
        else -> value.toString()
    }
}

private fun quote(text: String) = "\"" + text.replace("\\", "\\\\").replace("\"", "\\\"").replace("\n", "\\n") + "\""

fun Context.dp(value: Int): Int =
    TypedValue.applyDimension(TypedValue.COMPLEX_UNIT_DIP, value.toFloat(), resources.displayMetrics).roundToInt()

/** `#RRGGBB` of a color. */
fun hex(color: Int): String = String.format("#%06X", color and 0xFFFFFF)

/** The bar under a demo's map that holds its controls. */
fun controlBar(context: Context, vararg rows: View): LinearLayout = LinearLayout(context).apply {
    orientation = LinearLayout.VERTICAL
    val padding = context.dp(16)
    setPadding(padding, context.dp(10), padding, context.dp(10))
    setBackgroundColor(Color.rgb(242, 242, 247))
    rows.forEach { addView(it, LinearLayout.LayoutParams(-1, -2).apply { topMargin = context.dp(2) }) }
}

/** A row of views side by side, the first one taking the free width. */
fun row(context: Context, first: View, vararg rest: View): LinearLayout = LinearLayout(context).apply {
    orientation = LinearLayout.HORIZONTAL
    gravity = Gravity.CENTER_VERTICAL
    addView(first, LinearLayout.LayoutParams(0, -2, 1f))
    rest.forEach { addView(it, LinearLayout.LayoutParams(-2, -2).apply { marginStart = context.dp(12) }) }
}

/** A titled slider over `minimum..maximum`. Setting [value] moves it without calling `onChange`. */
class DemoSlider(
    context: Context,
    title: String,
    private val minimum: Double,
    private val maximum: Double,
    onChange: (Double) -> Unit,
) : LinearLayout(context) {
    private val steps = 1000
    private val bar = SeekBar(context)

    var value: Double
        get() = minimum + bar.progress.toDouble() / steps * (maximum - minimum)
        set(newValue) {
            bar.progress = ((newValue - minimum) / (maximum - minimum) * steps).roundToInt()
        }

    init {
        orientation = HORIZONTAL
        gravity = Gravity.CENTER_VERTICAL
        addView(TextView(context).apply { text = title }, LayoutParams(context.dp(70), -2))
        bar.max = steps
        bar.setOnSeekBarChangeListener(
            object : SeekBar.OnSeekBarChangeListener {
                override fun onProgressChanged(bar: SeekBar, progress: Int, fromUser: Boolean) {
                    if (fromUser) onChange(value)
                }

                override fun onStartTrackingTouch(bar: SeekBar) {}

                override fun onStopTrackingTouch(bar: SeekBar) {}
            },
        )
        addView(bar, LayoutParams(0, -2, 1f))
    }
}

/** A titled integer between `minimum` and `maximum` with − and + buttons, like a SwiftUI Stepper. */
class DemoStepper(
    context: Context,
    private val title: String,
    private val minimum: Int,
    private val maximum: Int,
    private val onChange: (Int) -> Unit,
) : LinearLayout(context) {
    private val label = TextView(context)
    private val minus = stepButton("−") { step(-1) }
    private val plus = stepButton("+") { step(1) }

    var value: Int = minimum
        set(newValue) {
            field = newValue.coerceIn(minimum, maximum)
            label.text = "$title  $field"
            minus.isEnabled = field > minimum
            plus.isEnabled = field < maximum
        }

    init {
        orientation = HORIZONTAL
        gravity = Gravity.CENTER_VERTICAL
        addView(label, LayoutParams(0, -2, 1f))
        addView(minus, LayoutParams(context.dp(48), context.dp(40)))
        addView(plus, LayoutParams(context.dp(48), context.dp(40)))
        value = minimum
    }

    private fun step(by: Int) {
        value += by
        onChange(value)
    }

    private fun stepButton(text: String, onClick: () -> Unit) = Button(context).apply {
        this.text = text
        setPadding(0, 0, 0, 0)
        setOnClickListener { onClick() }
    }
}

/** A swatch that picks a `#RRGGBB` color in a dialog, like a SwiftUI ColorPicker. */
class DemoColorPicker(
    context: Context,
    private val title: String,
    private val onChange: (String) -> Unit,
) : View(context) {
    private val swatch = GradientDrawable().apply {
        shape = GradientDrawable.OVAL
        setStroke(context.dp(2), Color.rgb(209, 209, 214))
    }

    var color: String = "#000000"
        set(newValue) {
            field = newValue
            swatch.setColor(Color.parseColor(newValue))
        }

    init {
        background = swatch
        minimumWidth = context.dp(32)
        minimumHeight = context.dp(32)
        contentDescription = title
        setOnClickListener { pick() }
    }

    override fun onMeasure(widthMeasureSpec: Int, heightMeasureSpec: Int) {
        setMeasuredDimension(context.dp(32), context.dp(32))
    }

    /** Hue, saturation and brightness sliders over a preview of the color. */
    private fun pick() {
        val hsv = FloatArray(3).also { Color.colorToHSV(Color.parseColor(color), it) }
        val preview = View(context)
        val update = { preview.setBackgroundColor(Color.HSVToColor(hsv)) }
        val ranges = listOf("Hue" to 360.0, "Saturation" to 1.0, "Brightness" to 1.0)
        val sliders = ranges.mapIndexed { index, (name, maximum) ->
            DemoSlider(context, name, 0.0, maximum) {
                hsv[index] = it.toFloat()
                update()
            }.apply { value = hsv[index].toDouble() }
        }
        update()
        val padding = context.dp(20)
        val content = LinearLayout(context).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(padding, padding / 2, padding, 0)
            addView(preview, LinearLayout.LayoutParams(-1, context.dp(48)).apply { bottomMargin = context.dp(8) })
            sliders.forEach { addView(it) }
        }
        AlertDialog.Builder(context)
            .setTitle(title)
            .setView(content)
            .setPositiveButton(android.R.string.ok) { _, _ ->
                color = hex(Color.HSVToColor(hsv))
                onChange(color)
            }
            .setNegativeButton(android.R.string.cancel, null)
            .show()
    }
}

/** Two or more mutually exclusive segments, like a segmented SwiftUI Picker. */
class DemoSegments(
    context: Context,
    titles: List<String>,
    initial: Int = 0,
    private val onSelect: (Int) -> Unit,
) : LinearLayout(context) {
    private val segments = titles.map { title ->
        TextView(context).apply {
            text = title
            gravity = Gravity.CENTER
            setPadding(0, context.dp(6), 0, context.dp(6))
        }
    }

    var selected = 0
        private set

    init {
        orientation = HORIZONTAL
        val padding = context.dp(2)
        setPadding(padding, padding, padding, padding)
        background = GradientDrawable().apply {
            cornerRadius = context.dp(8).toFloat()
            setColor(Color.rgb(227, 227, 232))
        }
        segments.forEachIndexed { index, segment ->
            segment.setOnClickListener {
                highlight(index)
                onSelect(index)
            }
            addView(segment, LayoutParams(0, -2, 1f))
        }
        highlight(initial)
    }

    private fun highlight(index: Int) {
        selected = index
        segments.forEachIndexed { i, segment ->
            segment.background = if (i == index) {
                GradientDrawable().apply {
                    cornerRadius = context.dp(7).toFloat()
                    setColor(Color.WHITE)
                }
            } else {
                null
            }
            segment.setTextColor(Color.BLACK)
        }
    }
}
