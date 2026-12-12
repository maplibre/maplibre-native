package org.maplibre.plugins.android

import android.app.Activity
import android.content.Context
import android.os.Bundle
import android.util.Log
import android.view.View
import android.widget.FrameLayout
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
 * renderer.
 */
open class DemoActivity : Activity(), DemoScreen {
    private lateinit var mapView: MapView
    private lateinit var action: TextView
    private lateinit var headers: LinearLayout
    private lateinit var overlays: FrameLayout
    private lateinit var controls: FrameLayout
    private lateinit var banner: TextView

    override val context: Context get() = this

    /** The renderer to initialize MapLibre with, or null for the SDK's default, as for one the device cannot run. */
    protected open val renderer: RenderingEngine.Type?
        get() = Renderers.parse(intent.getStringExtra("renderer"))?.takeIf { it in Renderers.available(this) }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        MapLibre.getInstance(this, null, WellKnownTileServer.MapLibre, renderer)

        val demo = intent.getStringExtra("plugin")?.let { Demo.find(it) }
        layout(demo?.displayName ?: "Plugins")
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

    /** Inflates the screen of `activity_demo.xml` and keeps its title bar and controls clear of the system bars. */
    private fun layout(title: String) {
        setContentView(R.layout.activity_demo)
        mapView = findViewById(R.id.map)
        action = findViewById(R.id.action)
        headers = findViewById(R.id.headers)
        overlays = findViewById(R.id.overlays)
        controls = findViewById(R.id.controls)
        banner = findViewById(R.id.banner)
        findViewById<View>(R.id.back).setOnClickListener { finish() }
        findViewById<TextView>(R.id.title).text = title
        findViewById<TextView>(R.id.renderer).text = Renderers.name(RenderingEngine.getCurrentType())
        // The app draws edge to edge, so the title bar and the controls keep clear of the system bars themselves.
        findViewById<View>(R.id.root).setOnApplyWindowInsetsListener { view, insets ->
            @Suppress("DEPRECATION")
            view.setPadding(0, insets.systemWindowInsetTop, 0, 0)
            @Suppress("DEPRECATION")
            controls.setPadding(0, 0, 0, insets.systemWindowInsetBottom)
            insets
        }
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
 * Runs a demo with OpenGL in a process of its own, declared in the manifest. MapLibre keeps the renderer it was
 * initialized with for the lifetime of its process, so each renderer gets one.
 */
class OpenGLDemoActivity : DemoActivity() {
    override val renderer get() = RenderingEngine.Type.OPENGL
}

/** Runs a demo with Vulkan in a process of its own, see [OpenGLDemoActivity]. */
class VulkanDemoActivity : DemoActivity() {
    override val renderer get() = RenderingEngine.Type.VULKAN
}
