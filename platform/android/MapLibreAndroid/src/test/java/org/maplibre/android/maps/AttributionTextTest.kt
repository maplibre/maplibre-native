package org.maplibre.android.maps

import android.app.Activity
import android.os.Bundle
import android.view.Gravity
import android.view.View
import android.widget.FrameLayout
import android.widget.ImageView
import android.widget.TextView
import io.mockk.every
import io.mockk.mockk
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith
import org.maplibre.android.BaseTest
import org.maplibre.android.R
import org.robolectric.Robolectric
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
import org.robolectric.shadows.ShadowLooper
import java.util.concurrent.TimeUnit

@RunWith(RobolectricTestRunner::class)
class AttributionTextTest : BaseTest() {

    private val context = RuntimeEnvironment.getApplication()

    private fun createUiSettings(): UiSettings {
        val mapView = mockk<MapView>(relaxed = true)
        every { mapView.context } returns context
        every { mapView.initialiseAttributionView() } answers {
            ImageView(context).apply { layoutParams = FrameLayout.LayoutParams(1, 1) }
        }
        every { mapView.initialiseAttributionTextView(any()) } answers {
            TextView(context).apply { layoutParams = FrameLayout.LayoutParams(1, 1) }
        }
        mapView.maplibreMapOptions = options()
        return UiSettings(mockk(relaxed = true), mockk(relaxed = true), 1f, mapView)
    }

    private fun options() = MapLibreMapOptions().compassEnabled(false).logoEnabled(false)

    private fun createInitialisedUiSettings(options: MapLibreMapOptions = options()) =
        createUiSettings().apply { initialise(context, options) }

    private val UiSettings.isTextShown get() = attributionsTextView?.visibility == View.VISIBLE

    @Test
    fun textIsShownByDefaultOnceThereAreAttributions() {
        val uiSettings = createInitialisedUiSettings()
        assertTrue(uiSettings.isAttributionTextEnabled)
        assertFalse(uiSettings.isTextShown)

        uiSettings.setAttributions(listOf("© A"))
        assertTrue(uiSettings.isTextShown)
        assertEquals("© A", uiSettings.attributionsTextView!!.text.toString())

        uiSettings.setAttributions(emptyList())
        assertFalse(uiSettings.isTextShown)
    }

    @Test
    fun collapsedTextIsShownAgainOnlyForOtherAttributions() {
        val uiSettings = createInitialisedUiSettings()
        uiSettings.setAttributions(listOf("© A"))
        uiSettings.setAttributionTextExpanded(false)
        ShadowLooper.idleMainLooper(1, TimeUnit.SECONDS)
        assertFalse(uiSettings.isTextShown)
        assertTrue(uiSettings.isAttributionEnabled)

        uiSettings.setAttributions(listOf("© A"))
        assertFalse(uiSettings.isTextShown)
        uiSettings.setAttributions(listOf("© A", "© B"))
        assertTrue(uiSettings.isTextShown)
    }

    @Test
    fun textStaysIfExpandedWhileRetracting() {
        val uiSettings = createInitialisedUiSettings()
        uiSettings.setAttributions(listOf("© A"))
        // the animation only runs in a window
        Robolectric.setupActivity(Activity::class.java).setContentView(uiSettings.attributionsTextView)
        uiSettings.setAttributionTextExpanded(false)
        assertTrue(uiSettings.isTextShown)

        uiSettings.setAttributionTextExpanded(true)
        ShadowLooper.idleMainLooper(1, TimeUnit.SECONDS)
        assertTrue(uiSettings.isTextShown)
    }

    @Test
    fun textIsHiddenIfTextOrAttributionIsDisabled() {
        val uiSettings = createInitialisedUiSettings()
        uiSettings.setAttributions(listOf("© A"))
        uiSettings.isAttributionTextEnabled = false
        assertFalse(uiSettings.isTextShown)
        assertTrue(uiSettings.isAttributionEnabled)
        uiSettings.isAttributionTextEnabled = true
        assertTrue(uiSettings.isTextShown)

        uiSettings.isAttributionEnabled = false
        assertFalse(uiSettings.isTextShown)
        uiSettings.isAttributionEnabled = true
        assertTrue(uiSettings.isTextShown)
    }

    @Test
    fun attributionEnabledLaterShowsText() {
        val uiSettings = createInitialisedUiSettings(options().attributionEnabled(false))
        uiSettings.setAttributions(listOf("© A"))
        uiSettings.isAttributionEnabled = true
        assertTrue(uiSettings.isTextShown)
    }

    @Test
    fun textJoinsDistinctAttributionsWithoutLinks() {
        val uiSettings = createInitialisedUiSettings()
        val osm = "© <a href=\"https://osm.org\">OpenStreetMap</a> contributors"
        uiSettings.setAttributions(listOf(osm, "", "© A", osm))
        assertEquals("© OpenStreetMap contributors | © A", uiSettings.attributionsTextView!!.text)
    }

    @Test
    fun textLeavesSpaceForIcon() {
        val uiSettings = createInitialisedUiSettings()
        val text = uiSettings.attributionsTextView!!
        val padding = text.resources.getDimensionPixelSize(R.dimen.maplibre_four_dp)
        val icon = text.resources.getDimensionPixelSize(R.dimen.maplibre_attribution_icon_size)
        mapOf(
            Gravity.START to listOf(icon + padding, 0, padding, 0),
            Gravity.END to listOf(padding, 0, icon + padding, 0),
            Gravity.LEFT to listOf(icon + padding, 0, padding, 0),
            Gravity.RIGHT to listOf(padding, 0, icon + padding, 0),
            Gravity.CENTER_HORIZONTAL to listOf(padding, icon, padding, icon)
        ).forEach { (gravity, expected) ->
            uiSettings.attributionGravity = Gravity.BOTTOM or gravity
            assertEquals(expected, listOf(text.paddingStart, text.paddingTop, text.paddingEnd, text.paddingBottom))
        }
    }

    @Test
    fun stateIsSavedAndRestored() {
        for (enabled in listOf(true, false)) {
            val state = Bundle()
            createInitialisedUiSettings(options().attributionTextEnabled(enabled)).onSaveInstanceState(state)

            val restored = createUiSettings()
            restored.onRestoreInstanceState(state)
            restored.setAttributions(listOf("© A"))
            assertEquals(enabled, restored.isAttributionTextEnabled)
            assertEquals(enabled, restored.isTextShown)
        }
    }
}
