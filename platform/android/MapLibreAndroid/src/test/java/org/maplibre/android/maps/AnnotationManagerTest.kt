package org.maplibre.android.maps

import androidx.collection.LongSparseArray
import org.maplibre.android.annotations.Annotation
import org.maplibre.android.annotations.BaseMarkerOptions
import org.maplibre.android.annotations.Marker
import org.maplibre.android.annotations.MarkerOptions
import org.maplibre.android.geometry.LatLng
import org.junit.Assert
import org.junit.Test
import org.maplibre.android.BaseTest
import org.maplibre.android.annotations.PolygonOptions
import org.maplibre.android.annotations.PolylineOptions
import org.mockito.ArgumentMatchers
import org.mockito.Mockito

class AnnotationManagerTest : BaseTest() {

    private val aNativeMapView: NativeMap = Mockito.mock(NativeMapView::class.java)
    private val aMapView = Mockito.mock(MapView::class.java)
    private val annotationsArray = LongSparseArray<Annotation>()
    private val aIconManager = Mockito.mock(
        IconManager::class.java
    )
    private val aMapLibreMap = Mockito.mock(MapLibreMap::class.java)

    private val annotations: Annotations = AnnotationContainer(aNativeMapView, annotationsArray)
    private val markers: Markers = MarkerContainer(aNativeMapView, annotationsArray, aIconManager)
    private val polygons: Polygons = PolygonContainer(aNativeMapView, annotationsArray)
    private val polylines: Polylines = PolylineContainer(aNativeMapView, annotationsArray)
    private val shapeAnnotations: ShapeAnnotations =
        ShapeAnnotationContainer(aNativeMapView, annotationsArray)


    private val annotationManager = AnnotationManager(
        aMapView,
        annotationsArray,
        aIconManager,
        annotations,
        markers,
        polygons,
        polylines,
        shapeAnnotations
    )

    @Test
    @Throws(Exception::class)
    fun checksAddAMarker() {
        val aMarker = Mockito.mock(
            Marker::class.java
        )
        val aId = 5L
        Mockito.`when`(aNativeMapView.addMarker(aMarker)).thenReturn(aId)
        val aMarkerOptions = Mockito.mock(
            BaseMarkerOptions::class.java
        )
        val aMapLibreMap = Mockito.mock(MapLibreMap::class.java)
        Mockito.`when`(aMarkerOptions.marker).thenReturn(aMarker)
        annotationManager.addMarker(aMarkerOptions, aMapLibreMap)
        Assert.assertEquals(aMarker, annotationManager.annotations[0])
        Assert.assertEquals(aMarker, annotationManager.getAnnotation(aId))
    }

    @Test
    @Throws(Exception::class)
    fun checksAddMarkers() {
        val firstId = 1L
        val secondId = 2L
        val markerList: MutableList<BaseMarkerOptions<*, *>> = ArrayList()
        val firstMarkerOption = MarkerOptions().position(LatLng()).title("first")
        val secondMarkerOption = MarkerOptions().position(LatLng()).title("second")
        markerList.add(firstMarkerOption)
        markerList.add(secondMarkerOption)
        val aMapLibreMap = Mockito.mock(MapLibreMap::class.java)
        Mockito.`when`(
            aNativeMapView.addMarker(
                ArgumentMatchers.any(
                    Marker::class.java
                )
            )
        ).thenReturn(firstId, secondId)
        Mockito.`when`(aNativeMapView.addMarkers(ArgumentMatchers.anyList()))
            .thenReturn(longArrayOf(firstId, secondId))
        annotationManager.addMarkers(markerList, aMapLibreMap)
        Assert.assertEquals(2, annotationManager.annotations.size)
        Assert.assertEquals("first", (annotationManager.annotations[0] as Marker).title)
        Assert.assertEquals("second", (annotationManager.annotations[1] as Marker).title)
        Assert.assertEquals("first", (annotationManager.getAnnotation(firstId) as Marker).title)
        Assert.assertEquals("second", (annotationManager.getAnnotation(secondId) as Marker).title)
    }

    @Test
    @Throws(Exception::class)
    fun ignoresEmptyPolygonAndPolyline() {
        val polygon = annotationManager.addPolygon(PolygonOptions(), aMapLibreMap)
        val polyline = annotationManager.addPolyline(PolylineOptions(), aMapLibreMap)
        Assert.assertFalse(annotationManager.getPolygons().contains(polygon))
        Assert.assertFalse(annotationManager.getPolylines().contains(polyline))
    }
}
