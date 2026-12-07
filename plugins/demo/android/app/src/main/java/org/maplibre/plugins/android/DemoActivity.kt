package org.maplibre.plugins.android

import android.app.Activity
import android.content.Context
import android.graphics.Color
import android.graphics.Typeface
import android.os.Bundle
import android.util.Log
import android.util.TypedValue
import android.view.Gravity
import android.view.View
import android.widget.FrameLayout
import android.widget.ImageButton
import android.widget.LinearLayout
import android.widget.TextView
import org.maplibre.android.MapLibre
import org.maplibre.android.RenderingEngine
import org.maplibre.android.WellKnownTileServer
import org.maplibre.android.camera.CameraUpdateFactory
import org.maplibre.android.maps.MapView
import org.maplibre.android.maps.Style

/**
 * Shows the demo of the plugin named by the `plugin` extra: a title bar, the map, and the demo's controls under it.
 * `-e style <uri>` loads another style instead, without the demo's controls, and `-e renderer opengl|vulkan` picks the
 * renderer of the multi-backend flavor.
 */
open class DemoActivity : Activity(), DemoScreen {
    private lateinit var mapView: MapView
    private lateinit var action: TextView
    private lateinit var headers: LinearLayout
    private lateinit var overlays: FrameLayout
    private lateinit var controls: FrameLayout
    private lateinit var banner: TextView

    override val context: Context get() = this

    /** The renderer to initialize MapLibre with, or null for the SDK's default. */
    protected open val renderer: RenderingEngine.Type?
        get() = if (BuildConfig.MULTI_BACKEND) Renderers.parse(intent.getStringExtra("renderer")) else null

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        MapLibre.getInstance(this, null, WellKnownTileServer.MapLibre, renderer)

        val demo = intent.getStringExtra("plugin")?.let { Demo.find(it) }
        mapView = MapView(this)
        setContentView(layout(demo?.displayName ?: "Plugins"))
        mapView.onCreate(savedInstanceState)
        if (demo == null) {
            report("Unknown plugin: ${intent.getStringExtra("plugin")}")
            return
        }
        // Register before loading a style that uses the plugin's layer types.
        if (!demo.register()) {
            report("${demo.displayName} does not support the ${RenderingEngine.getCurrentType()} renderer")
        }

        mapView.addOnDidFailLoadingMapListener { message -> report("${demo.id}: $message") }
        mapView.getMapAsync { map ->
            if (savedInstanceState == null) {
                map.moveCamera(CameraUpdateFactory.newCameraPosition(demo.camera))
            }
            // Plugin layers are loaded from JSON; the SDK has no Java Layer peer for them yet.
            val style = intent.getStringExtra("style")
            map.setStyle(Style.Builder().fromUri(style ?: demo.style)) { loaded ->
                if (style == null) demo.setUp?.invoke(this, loaded)
            }
        }
    }

    /** The title bar, the demo's headers, the map with its overlays and the status banner, and the controls. */
    private fun layout(title: String): View {
        val bar = FrameLayout(this).apply { setBackgroundColor(Color.WHITE) }
        bar.addView(
            ImageButton(this).apply {
                val attributes = obtainStyledAttributes(intArrayOf(android.R.attr.homeAsUpIndicator))
                setImageDrawable(attributes.getDrawable(0))
                attributes.recycle()
                setBackgroundColor(Color.TRANSPARENT)
                contentDescription = "Back"
                setOnClickListener { finish() }
            },
            FrameLayout.LayoutParams(dp(56), dp(48), Gravity.START or Gravity.CENTER_VERTICAL),
        )
        // The title, and under it the rendering engine MapLibre was initialized with.
        val heading = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            gravity = Gravity.CENTER_HORIZONTAL
            addView(
                TextView(context).apply {
                    text = title
                    setTextColor(Color.BLACK)
                    setTypeface(typeface, Typeface.BOLD)
                    setTextSize(TypedValue.COMPLEX_UNIT_SP, 17f)
                },
            )
            addView(
                TextView(context).apply {
                    text = Renderers.name(RenderingEngine.getCurrentType())
                    setTextColor(Color.GRAY)
                    setTextSize(TypedValue.COMPLEX_UNIT_SP, 12f)
                    // A vertical LinearLayout stretches its children to its width, as wide as the title.
                    gravity = Gravity.CENTER_HORIZONTAL
                },
            )
        }
        bar.addView(heading, FrameLayout.LayoutParams(-2, -2, Gravity.CENTER))
        action = TextView(this).apply {
            val attributes = obtainStyledAttributes(intArrayOf(android.R.attr.colorAccent))
            setTextColor(attributes.getColor(0, Color.BLUE))
            attributes.recycle()
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 17f)
            setPadding(dp(16), dp(12), dp(16), dp(12))
            visibility = View.GONE
        }
        bar.addView(action, FrameLayout.LayoutParams(-2, -2, Gravity.END or Gravity.CENTER_VERTICAL))

        headers = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setBackgroundColor(Color.WHITE)
        }
        overlays = FrameLayout(this)
        banner = TextView(this).apply {
            setTextColor(Color.WHITE)
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 13f)
            setPadding(dp(8), dp(8), dp(8), dp(8))
            setBackgroundColor(Color.argb(217, 255, 59, 48))
            visibility = View.GONE
        }
        val map = FrameLayout(this).apply {
            addView(mapView)
            addView(overlays)
            addView(banner, FrameLayout.LayoutParams(-1, -2, Gravity.TOP))
        }
        controls = FrameLayout(this)

        val root = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            addView(bar, LinearLayout.LayoutParams(-1, dp(48)))
            addView(headers, LinearLayout.LayoutParams(-1, -2))
            addView(map, LinearLayout.LayoutParams(-1, 0, 1f))
            addView(controls, LinearLayout.LayoutParams(-1, -2))
        }
        // The app draws edge to edge, so the title bar and the controls keep clear of the system bars themselves.
        root.setOnApplyWindowInsetsListener { view, insets ->
            @Suppress("DEPRECATION")
            view.setPadding(0, insets.systemWindowInsetTop, 0, 0)
            @Suppress("DEPRECATION")
            controls.setPadding(0, 0, 0, insets.systemWindowInsetBottom)
            insets
        }
        return root
    }

    override fun setAction(title: String, onClick: () -> Unit) {
        action.text = title
        action.setOnClickListener { onClick() }
        action.visibility = View.VISIBLE
    }

    override fun addHeader(view: View) {
        headers.addView(
            view,
            LinearLayout.LayoutParams(-1, -2).apply { setMargins(dp(16), dp(8), dp(16), dp(8)) },
        )
    }

    override fun addOverlay(view: View) {
        overlays.addView(view, FrameLayout.LayoutParams(-1, -1))
    }

    override fun setControls(bar: View) {
        controls.removeAllViews()
        controls.addView(bar, FrameLayout.LayoutParams(-1, -2))
    }

    override fun report(message: String) {
        Log.w("PluginDemo", message)
        if (banner.visibility == View.VISIBLE) return
        banner.text = message
        banner.visibility = View.VISIBLE
    }

    override fun onStart() {
        super.onStart()
        mapView.onStart()
    }

    override fun onResume() {
        super.onResume()
        mapView.onResume()
    }

    override fun onPause() {
        mapView.onPause()
        super.onPause()
    }

    override fun onStop() {
        mapView.onStop()
        super.onStop()
    }

    override fun onSaveInstanceState(outState: Bundle) {
        super.onSaveInstanceState(outState)
        mapView.onSaveInstanceState(outState)
    }

    override fun onLowMemory() {
        super.onLowMemory()
        mapView.onLowMemory()
    }

    override fun onDestroy() {
        if (::mapView.isInitialized) mapView.onDestroy()
        super.onDestroy()
    }
}

/**
 * Runs a demo with OpenGL in a process of its own, declared by the multi-backend flavor's manifest. MapLibre keeps the
 * renderer it was initialized with for the lifetime of its process, so each renderer gets one.
 */
class OpenGLDemoActivity : DemoActivity() {
    override val renderer get() = RenderingEngine.Type.OPENGL
}

/** Runs a demo with Vulkan in a process of its own, see [OpenGLDemoActivity]. */
class VulkanDemoActivity : DemoActivity() {
    override val renderer get() = RenderingEngine.Type.VULKAN
}
