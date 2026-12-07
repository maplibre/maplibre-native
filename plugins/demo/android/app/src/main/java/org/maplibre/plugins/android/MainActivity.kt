package org.maplibre.plugins.android

import android.app.Activity
import android.content.Context
import android.content.Intent
import android.content.pm.PackageManager
import android.graphics.Color
import android.os.Build
import android.os.Bundle
import android.util.TypedValue
import android.view.View
import android.widget.ArrayAdapter
import android.widget.LinearLayout
import android.widget.ListView
import android.widget.TextView
import org.maplibre.android.RenderingEngine

/**
 * Lists the demos under the renderer they run with. The multi-backend flavor lets you pick OpenGL or Vulkan here; the
 * other flavors name the one they are built with. `am start -n .../.DemoActivity -e plugin <id>` opens a demo directly.
 */
class MainActivity : Activity() {
    private var renderer = RenderingEngine.getCurrentType()

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        if (BuildConfig.MULTI_BACKEND) {
            renderer = savedInstanceState?.getString(RENDERER)?.let(Renderers::parse)
                ?: Renderers.parse(intent.getStringExtra("renderer"))
                ?: Renderers.default(this)
        }
        val demos = Demo.all
        val list = ListView(this)
        list.fitsSystemWindows = true
        list.addHeaderView(header(), null, false)
        list.adapter = ArrayAdapter(this, android.R.layout.simple_list_item_1, demos.map { it.displayName })
        list.setOnItemClickListener { _, _, position, _ ->
            val demo = demos[position - list.headerViewsCount]
            startActivity(Intent(this, demoActivity()).putExtra("plugin", demo.id))
        }
        setContentView(list)
    }

    override fun onSaveInstanceState(outState: Bundle) {
        super.onSaveInstanceState(outState)
        outState.putString(RENDERER, renderer.name)
    }

    /** The renderer picker of the multi-backend flavor, or the name of the renderer the others are built with. */
    private fun header(): View {
        val header = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(dp(16), dp(12), dp(16), dp(12))
        }
        header.addView(
            TextView(this).apply {
                text = "Renderer"
                setTextColor(Color.GRAY)
                setTextSize(TypedValue.COMPLEX_UNIT_SP, 12f)
                setPadding(0, 0, 0, dp(6))
            },
        )
        if (BuildConfig.MULTI_BACKEND) {
            val types = RenderingEngine.Type.values().toList()
            header.addView(
                DemoSegments(this, types.map(Renderers::name), types.indexOf(renderer)) { renderer = types[it] },
            )
        } else {
            header.addView(
                TextView(this).apply {
                    text = Renderers.name(renderer)
                    setTextColor(Color.BLACK)
                    setTextSize(TypedValue.COMPLEX_UNIT_SP, 17f)
                },
            )
        }
        return header
    }

    /** MapLibre keeps its renderer for the lifetime of its process, so the multi-backend flavor runs one per renderer. */
    private fun demoActivity(): Class<out DemoActivity> = when {
        !BuildConfig.MULTI_BACKEND -> DemoActivity::class.java
        renderer == RenderingEngine.Type.OPENGL -> OpenGLDemoActivity::class.java
        else -> VulkanDemoActivity::class.java
    }

    private companion object {
        const val RENDERER = "renderer"
    }
}

/** Names of the renderers, and the `renderer` extra that picks one. */
object Renderers {
    /** The Vulkan version the multi-backend SDK requires, as its manifest declares it. */
    private const val REQUIRED_VULKAN_VERSION = 0x400003

    fun parse(value: String?): RenderingEngine.Type? = when (value?.lowercase()) {
        "opengl" -> RenderingEngine.Type.OPENGL
        "vulkan" -> RenderingEngine.Type.VULKAN
        else -> null
    }

    fun name(type: RenderingEngine.Type): String = when (type) {
        RenderingEngine.Type.OPENGL -> "OpenGL"
        RenderingEngine.Type.VULKAN -> "Vulkan"
    }

    /** The renderer the multi-backend SDK picks when none is requested: Vulkan when the device supports it. */
    fun default(context: Context): RenderingEngine.Type =
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.N &&
            context.packageManager.hasSystemFeature(
                PackageManager.FEATURE_VULKAN_HARDWARE_VERSION,
                REQUIRED_VULKAN_VERSION,
            )
        ) {
            RenderingEngine.Type.VULKAN
        } else {
            RenderingEngine.Type.OPENGL
        }
}
