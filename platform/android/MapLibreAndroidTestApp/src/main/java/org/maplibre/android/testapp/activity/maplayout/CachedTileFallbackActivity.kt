package org.maplibre.android.testapp.activity.maplayout

import android.graphics.Color
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.view.Gravity
import android.widget.FrameLayout
import android.widget.TextView
import androidx.appcompat.app.AppCompatActivity
import okhttp3.Dispatcher
import okhttp3.OkHttpClient
import org.maplibre.android.camera.CameraPosition
import org.maplibre.android.camera.CameraUpdateFactory
import org.maplibre.android.geometry.LatLng
import org.maplibre.android.maps.MapLibreMap
import org.maplibre.android.maps.MapView
import org.maplibre.android.maps.Style
import org.maplibre.android.module.http.HttpRequestUtil
import org.maplibre.android.offline.OfflineManager

/**
 * Shows the difference the cached tile fallback makes. The activity plays a fixed
 * sequence of camera jumps: it loads a view, moves to a distant place so that the
 * view's tiles leave the screen for the in-memory tile cache, then jumps back. It
 * does so once at a higher zoom (cached parent tiles available) and once at a lower
 * zoom (cached child tiles available), in different cities.
 *
 * It uses OpenStreetMap raster tiles, and all zooms are below the source's maximum
 * zoom, so every zoom level has tiles of its own to load.
 *
 * Start it with `--ez fallback true` or `--ez fallback false` to compare both modes,
 * and optionally `--ei latency <ms>` to delay every network request, to simulate a
 * slow connection. The ambient cache on disk is cleared first, so both runs load
 * from the network.
 */
class CachedTileFallbackActivity : AppCompatActivity() {

    private lateinit var mapView: MapView
    private lateinit var label: TextView
    private lateinit var maplibreMap: MapLibreMap
    private val handler = Handler(Looper.getMainLooper())
    private var fallbackEnabled = true
    private var latencyMs = 0

    private data class Step(val text: String, val camera: CameraPosition)

    private val steps by lazy {
        listOf(
            Step("Loading Istanbul, z11", camera(ISTANBUL, 11.0)),
            Step("Moving away to Ankara", camera(ANKARA, 11.0)),
            Step("Jump back to Istanbul, z13 (cached parents)", camera(ISTANBUL, 13.0)),
            Step("Loading Izmir, z14", camera(IZMIR, 14.0)),
            Step("Moving away to Ankara", camera(ANKARA, 14.0)),
            Step("Jump back to Izmir, z13 (cached children)", camera(IZMIR, 13.0))
        )
    }
    private var stepIndex = -1

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        fallbackEnabled = intent.getBooleanExtra(EXTRA_FALLBACK, true)
        latencyMs = intent.getIntExtra(EXTRA_LATENCY, 0)
        if (latencyMs > 0) {
            HttpRequestUtil.setOkHttpClient(
                OkHttpClient.Builder()
                    .dispatcher(Dispatcher().apply { maxRequestsPerHost = 20 })
                    .addInterceptor { chain ->
                        Thread.sleep(latencyMs.toLong())
                        chain.proceed(chain.request())
                    }
                    .build()
            )
        }

        mapView = MapView(this)
        label = TextView(this).apply {
            setBackgroundColor(Color.argb(200, 0, 0, 0))
            setTextColor(Color.WHITE)
            textSize = 18f
            setPadding(32, 24, 32, 24)
        }
        setContentView(
            FrameLayout(this).apply {
                addView(mapView)
                addView(
                    label,
                    FrameLayout.LayoutParams(
                        FrameLayout.LayoutParams.MATCH_PARENT,
                        FrameLayout.LayoutParams.WRAP_CONTENT,
                        Gravity.TOP
                    )
                )
            }
        )
        mapView.onCreate(savedInstanceState)

        OfflineManager.getInstance(this).clearAmbientCache(object : OfflineManager.FileSourceCallback {
            override fun onSuccess() = startMap()
            override fun onError(message: String) = startMap()
        })
    }

    private fun startMap() {
        mapView.getMapAsync { map ->
            maplibreMap = map
            map.cachedTileFallbackEnabled = fallbackEnabled
            map.cameraPosition = steps[0].camera
            mapView.addOnDidBecomeIdleListener { onIdle() }
            map.setStyle(Style.Builder().fromJson(OSM_STYLE)) {
                stepIndex = 0
                showStep()
            }
        }
    }

    private fun onIdle() {
        if (stepIndex < 0 || stepIndex >= steps.size - 1) {
            return
        }
        // Pause on the loaded view, then jump to the next one.
        val next = stepIndex + 1
        handler.removeCallbacksAndMessages(null)
        handler.postDelayed({
            if (stepIndex == next - 1) {
                stepIndex = next
                showStep()
                maplibreMap.moveCamera(CameraUpdateFactory.newCameraPosition(steps[next].camera))
            }
        }, PAUSE_MS)
    }

    private fun showStep() {
        val mode = if (fallbackEnabled) "ON" else "OFF"
        val latency = if (latencyMs > 0) ", simulated latency $latencyMs ms" else ""
        label.text = "Cached tile fallback: $mode$latency\n${steps[stepIndex].text}"
    }

    private fun camera(target: LatLng, zoom: Double) =
        CameraPosition.Builder().target(target).zoom(zoom).build()

    override fun onStart() {
        super.onStart()
        mapView.onStart()
    }

    override fun onResume() {
        super.onResume()
        mapView.onResume()
    }

    override fun onPause() {
        super.onPause()
        mapView.onPause()
    }

    override fun onStop() {
        super.onStop()
        mapView.onStop()
    }

    override fun onLowMemory() {
        super.onLowMemory()
        mapView.onLowMemory()
    }

    override fun onDestroy() {
        super.onDestroy()
        handler.removeCallbacksAndMessages(null)
        if (latencyMs > 0) {
            HttpRequestUtil.setOkHttpClient(null)
        }
        mapView.onDestroy()
    }

    override fun onSaveInstanceState(outState: Bundle) {
        super.onSaveInstanceState(outState)
        mapView.onSaveInstanceState(outState)
    }

    companion object {
        const val EXTRA_FALLBACK = "fallback"
        const val EXTRA_LATENCY = "latency"
        private const val PAUSE_MS = 1500L
        private const val OSM_STYLE = """
            {
              "version": 8,
              "sources": {
                "osm": {
                  "type": "raster",
                  "tiles": ["https://tile.openstreetmap.org/{z}/{x}/{y}.png"],
                  "tileSize": 256,
                  "maxzoom": 19,
                  "attribution": "© OpenStreetMap contributors"
                }
              },
              "layers": [
                {"id": "background", "type": "background", "paint": {"background-color": "#f2efe9"}},
                {"id": "osm", "type": "raster", "source": "osm", "paint": {"raster-fade-duration": 0}}
              ]
            }
        """
        private val ISTANBUL = LatLng(41.0150, 28.9770)
        private val IZMIR = LatLng(38.4237, 27.1428)
        private val ANKARA = LatLng(39.9208, 32.8541)
    }
}
