# 3D Terrain

{{ activity_source_note("TerrainVectorMapActivity.kt") }}

This example shows how to drape a map over 3D elevation data. The activity drapes the OpenFreeMap Liberty style over [Mapterhorn](https://mapterhorn.com/data-access/) elevation tiles and adds a hillshade layer.

Terrain needs a [`raster-dem`](https://maplibre.org/maplibre-style-spec/sources/#raster-dem) source. Add the source, then call `Style.setTerrain` with the ID of the source:

```kotlin
--8<-- "MapLibreAndroidTestApp/src/main/java/org/maplibre/android/testapp/activity/style/TerrainVectorMapActivity.kt:addTerrain"
```

Call `setTerrain` after the style has loaded, for example in the callback of `MapLibreMap.setStyle`, because loading a style replaces the terrain. A style whose JSON has a `terrain` object starts with terrain on.

Give the source a TileJSON `url`. The TileJSON carries the encoding, tile size and bounds of the tiles. With an inline `tiles` array a wrong tile size gives a blank map without an error in the log. The example gives terrain its own source, even though the hillshade uses the same tiles, so the style also works in MapLibre GL JS.

## Exaggeration

`Terrain(source, exaggeration)` takes a vertical multiplier. The default is `1.0`, which is true scale, and `0` flattens the map. A `Terrain` is immutable, so to change the exaggeration set a new one:

```kotlin
style.setTerrain(Terrain("mapterhorn-terrain", 2.0f))
```

Read the current terrain with `Style.getTerrain()`. It returns `null` when terrain is off. Remove terrain with `style.setTerrain(null)`.

## Read the ground height

`MapLibreMap.getTerrainElevation` returns the height of the drawn terrain under a coordinate in meters, with the exaggeration applied:

```kotlin
val height: Double? = maplibreMap.getTerrainElevation(LatLng(45.9763, 7.6586))
```

The result is `null` when terrain is off, the elevation tile has not loaded yet, or the coordinate is not valid. Call it on the main thread. Divide by the exaggeration to get the true elevation.

## Tune the terrain

These options belong to the map and not to the style:

- `setTerrainLoadMode(TerrainLoadMode.BALANCED)` spreads tile and drape work over frames. `QUALITY` is the default and `PERFORMANCE` is the smoothest on weak GPUs.
- `setTerrainSkirtLength(TerrainSkirtLength.NONE)` removes the vertical skirts, which show over a transparent map background.
- `setTerrainHazeColor` and `setTerrainHazeRange` fade far terrain toward a color. The haze is off until the range is above 1.

To place the camera at a given position and height, see [Eye position and field of view](../camera/eye-position.md).

## Known limitations

- The pattern on fill-extrusion walls is shifted against MapLibre GL JS: [#5172](https://github.com/maplibre/maplibre-native/issues/5172)
- Removing and re-adding terrain leaves the camera too low and the center off: [#5169](https://github.com/maplibre/maplibre-native/issues/5169)
- Drape targets have no mipmaps on Vulkan and WebGPU, so thin lines alias at a steep pitch: [#5174](https://github.com/maplibre/maplibre-native/issues/5174)
- Overlay tile sources keep up to 190 tiles loaded at a ground-level eye: [#5174](https://github.com/maplibre/maplibre-native/issues/5174)
- A steady view at pitch 75 costs about three times the frame time of pitch 60: [#5174](https://github.com/maplibre/maplibre-native/issues/5174)
- Android: a drape sometimes reads back dark after a paint transition: [#5174](https://github.com/maplibre/maplibre-native/issues/5174)
- `LocationIndicatorLayer` is drawn at sea level over terrain: [#5174](https://github.com/maplibre/maplibre-native/issues/5174)
- A draped layer keeps its old paint after a paint transition, a feature-state change or a zoom change within one zoom level: [#5166](https://github.com/maplibre/maplibre-native/issues/5166)
- On OpenGL the depth pass draws only 64 mesh tiles, so icons show through ridges past that: [#5167](https://github.com/maplibre/maplibre-native/issues/5167)
- A terrain whose source is missing or not a `raster-dem` blanks the draped layers: [#5168](https://github.com/maplibre/maplibre-native/issues/5168)
- A negative or very large exaggeration is not validated: [#5173](https://github.com/maplibre/maplibre-native/issues/5173)
