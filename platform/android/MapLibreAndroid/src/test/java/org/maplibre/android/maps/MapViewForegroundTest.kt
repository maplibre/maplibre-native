package org.maplibre.android.maps

import android.graphics.drawable.ColorDrawable
import io.mockk.every
import io.mockk.mockk
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Before
import org.junit.Test
import org.junit.runner.RunWith
import org.maplibre.android.BaseTest
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment

/**
 * Tests when MapView removes the foreground that covers it while it loads.
 */
@RunWith(RobolectricTestRunner::class)
class MapViewForegroundTest : BaseTest() {

    private lateinit var mapView: MapView
    private val maplibreMap: MapLibreMap = mockk(relaxed = true)
    private var requestedFrames = 0

    @Before
    fun setup() {
        // In edit mode, MapView creates neither a renderer nor a native map
        mapView = object : MapView(RuntimeEnvironment.getApplication(), mockk<MapLibreMapOptions>()) {
            override fun isInEditMode() = true
        }
        mapView.foreground = ColorDrawable()
        field("maplibreMap").set(mapView, maplibreMap)
        every { maplibreMap.style?.isFullyLoaded } returns true
        every { maplibreMap.triggerRepaint() } answers { requestedFrames++ }
    }

    @Test
    fun stillMapIsUncoveredAtThirdFrame() {
        // Nothing but MapView itself asks for a frame after the first one
        finishFrame()
        var frames = 1
        while (requestedFrames > 0) {
            assertNotNull("Uncovered at frame $frames", mapView.foreground)
            requestedFrames--
            finishFrame()
            frames++
        }

        assertNull("Still covered after frame $frames", mapView.foreground)
        assertEquals(3, frames)
    }

    @Test
    fun framesBeforeStyleIsLoadedDoNotCount() {
        every { maplibreMap.style } returns null

        repeat(3) { finishFrame() }

        assertNotNull(mapView.foreground)
        assertEquals(0, requestedFrames)
    }

    private fun finishFrame() {
        (field("mapChangeReceiver").get(mapView) as MapChangeReceiver).onDidFinishRenderingFrame(true, RenderingStats())
    }

    private fun field(name: String) = MapView::class.java.getDeclaredField(name).apply { isAccessible = true }
}
