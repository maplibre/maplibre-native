# Eye position and field of view

This example shows how to put the camera at a given position and height, which is useful over [3D terrain](../styling/terrain.md), and how to change the field of view.

## Field of view

`MapLibreMap.setFieldOfView` sets the vertical field of view of the camera in degrees. The value is limited to 0.1 to 150 degrees and the default is about 36.87.

```kotlin
maplibreMap.setFieldOfView(60.0)
```

The center, zoom, tilt and bearing stay the same. A wider field of view moves the camera closer to the center, so a tilted map shows more of the distance. `CameraPosition.fov` and `MapLibreMap.getFieldOfView()` report the current value.

## Eye position

`MapLibreMap.setCameraFromEye` takes the point the camera looks at and the point the camera is over, both with an altitude in meters above sea level:

```kotlin
maplibreMap.setFieldOfView(60.0)
maplibreMap.setCameraFromEye(
    LatLng(38.69, -119.99), 2700.0, // the camera looks at this point
    LatLng(38.70, -120.07), 3100.0  // and is over this point
)
```

The map computes the zoom, bearing and tilt that put the camera there for the current field of view. The change is immediate and does not animate. Set the field of view first, because changing it afterwards moves the camera off the eye.

Some limits apply. The tilt is at most the maximum pitch (85 degrees at most) and the zoom stays between the minimum and maximum zoom. Where a limit applies, the camera is not at the eye position. Nothing moves if the eye and the center are the same point.

With 3D terrain the altitudes are in meters with the exaggeration applied. While `setCenterClampedToGround` is on, which is the default, the center is moved onto the terrain after the call, so turn it off to keep the camera where you put it. To keep the camera over the ground, read `getTerrainElevation` for the eye coordinate and add a margin.

## Center altitude

With terrain on, gestures move the center of the map up onto the ground under it. The target and zoom of a `CameraPosition` describe the same view only at the same center altitude, so save `getCenterAltitude()` with the camera position and restore it with `setCenterAltitudeKeepingView` before moving the camera back:

```kotlin
val altitude = maplibreMap.centerAltitude
val position = maplibreMap.cameraPosition
// later
maplibreMap.setCenterAltitudeKeepingView(altitude)
maplibreMap.cameraPosition = position
```

`setCenterAltitudeKeepingView` returns `false` when nothing moved, for example when the pitch is over about 84 degrees or a zoom limit or the camera bounds cut the move short.

## Known limitations

- Removing and re-adding terrain leaves the camera too low and the center off: [#5169](https://github.com/maplibre/maplibre-native/issues/5169)
- Overlay tile sources keep up to 190 tiles loaded at a ground-level eye: [#5174](https://github.com/maplibre/maplibre-native/issues/5174)
