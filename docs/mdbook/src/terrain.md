# 3D Terrain

MapLibre Native can drape a map over elevation data and draw it in 3D. The feature follows the [`terrain`](https://maplibre.org/maplibre-style-spec/terrain/) property of the MapLibre Style Spec and the terrain of MapLibre GL JS. It is available on the OpenGL, Metal, Vulkan and WebGPU renderers.

> [!NOTE]
> 3D terrain lives on the `feature/terrain-3d` branch for now. `TERRAIN.md` in the root of the repository holds the implementation notes for contributors. This page is for people who use terrain.

## Enable terrain

Terrain needs a `raster-dem` source and a `terrain` object that names it:

```json
{
  "version": 8,
  "sources": {
    "dem": {
      "type": "raster-dem",
      "url": "https://tiles.mapterhorn.com/tilejson.json"
    }
  },
  "terrain": {
    "source": "dem",
    "exaggeration": 1.5
  },
  "layers": []
}
```

| Property | Type | Default | Description |
| :------- | :--- | :------ | :---------- |
| `source` | string | required | ID of a `raster-dem` source |
| `exaggeration` | number | `1` | Vertical multiplier. `1` is true scale and `0` flattens the map. |

Give the source a `url` that points to a TileJSON, not an inline `tiles` array. The TileJSON carries the `encoding`, `tileSize` and `bounds`, and the source picks them up. A wrong `tileSize` makes the mesh and the elevation data disagree, and the map stays blank without an error in the log.

Two DEM encodings work: Mapbox Terrain-RGB (`mapbox`, the default) and Terrarium (`terrarium`).

You can also set terrain at runtime. Wait until the style has loaded, because loading a style replaces the terrain.

| Platform | Set terrain | Remove terrain |
| :------- | :---------- | :------------- |
| C++ | `style.setTerrain(std::make_unique<mln::style::Terrain>("dem", 1.5f))` | `style.setTerrain(nullptr)` |
| Android | `style.setTerrain(Terrain("dem", 1.5f))` | `style.setTerrain(null)` |
| iOS | `style.terrain = MLNTerrain(sourceIdentifier: "dem", exaggeration: 1.5)` | `style.terrain = nil` |

See the platform pages for examples: [Android](https://maplibre.org/maplibre-native/android/examples/styling/terrain/) and [iOS](https://maplibre.org/maplibre-native/ios/latest/documentation/maplibre/terrainexample).

## What terrain does to layers

- Background, fill, line, raster, hillshade and color-relief layers are draped on the terrain mesh.
- Symbol, circle, heatmap and fill-extrusion layers sit on the terrain surface, and symbols, circles and heatmap kernels behind a ridge are hidden.
- Custom layers are not draped. They draw after the terrain with its depth buffer, so a custom layer that tests depth is hidden by terrain in front of it.
- On Android and iOS, markers, view annotations and projection calls (`Projection.toScreenLocation`, `convertCoordinate:toPointToView:`) use the terrain surface. macOS does not yet.

A raster-dem source can be shared between terrain and a hillshade layer on MapLibre Native. MapLibre GL JS recommends separate sources, so use separate sources if the style must also run there.

## Read the ground height

Each platform can return the height of the drawn terrain under a coordinate, in meters with the exaggeration applied. The answer is empty when terrain is off or the elevation tile has not loaded yet. Divide by the exaggeration to get the true elevation.

| Platform | API |
| :------- | :-- |
| C++ | `Map::getTerrainElevation(const LatLng&)` |
| Android | `MapLibreMap.getTerrainElevation(LatLng)` (main thread) |
| iOS | `MLNMapView.terrainElevation(at:)` |

## Place the camera

With terrain on, gestures move the center of the map up onto the ground under it, so `target` and `zoom` describe a view only together with the center altitude. Save the altitude with the camera and restore it first.

| Platform | Center altitude | Eye position | Field of view |
| :------- | :-------------- | :----------- | :------------ |
| Android | `getCenterAltitude()`, `setCenterAltitudeKeepingView(double)` | `setCameraFromEye(center, centerAltitude, eye, eyeAltitude)` | `getFieldOfView()`, `setFieldOfView(degrees)` |
| iOS | `centerAltitude`, `setCenterAltitudeKeepingView(_:)` | `setCenter(_:centerAltitude:fromEyeCoordinate:eyeAltitude:)` | `fieldOfView` |

The field of view is vertical, in degrees, from 0.1 to 150. The default is about 36.87. Set it before placing the camera at an eye position, because changing it afterwards moves the camera off the eye.

## Tune performance and looks

These are options of the map, not of the style:

- Load mode (`TerrainLoadMode`): `QUALITY` (default), `BALANCED` or `PERFORMANCE` spread tile and drape work over frames on weaker GPUs.
- Skirt length (`TerrainSkirtLength`): `AUTO` (default), `NONE` or `SHARED`. Use `NONE` over a transparent background.
- Haze (color and range): fades far terrain toward a color. It is off by default.
- Center clamp (`setCenterClampedToGround`): keeps the center on the ground. It is experimental.

## Try it

The Android test app has five "3D Terrain" activities in its Style section. They use [Mapterhorn](https://mapterhorn.com/data-access/) elevation tiles, which cover the world. The demo tiles at `demotiles.maplibre.org` cover a small area around Innsbruck only.

## Known limitations

Each item links to an issue. Numbers are filled in when the issues are opened.

- The tile zoom rule on tilted views differs from MapLibre GL JS: [#5170](https://github.com/maplibre/maplibre-native/issues/5170)
- `symbol-height-offset` and `symbol-height-anchor` do not work with terrain: [#5171](https://github.com/maplibre/maplibre-native/issues/5171)
- The pattern on fill-extrusion walls is shifted against MapLibre GL JS: [#5172](https://github.com/maplibre/maplibre-native/issues/5172)
- Removing and re-adding terrain leaves the camera too low and the center off: [#5169](https://github.com/maplibre/maplibre-native/issues/5169)
- Drape targets have no mipmaps on Vulkan and WebGPU, so thin lines alias at a steep pitch: [#5174](https://github.com/maplibre/maplibre-native/issues/5174)
- Overlay tile sources keep up to 190 tiles loaded at a ground-level eye: [#5174](https://github.com/maplibre/maplibre-native/issues/5174)
- A steady view at pitch 75 costs about three times the frame time of pitch 60: [#5174](https://github.com/maplibre/maplibre-native/issues/5174)
- macOS conversions ignore the terrain, and its terrain camera API is missing: [#5174](https://github.com/maplibre/maplibre-native/issues/5174)
- Terrain test coverage gaps, including WebGPU not run end to end: [#5174](https://github.com/maplibre/maplibre-native/issues/5174)
- `LocationIndicatorLayer` is drawn at sea level over terrain: [#5174](https://github.com/maplibre/maplibre-native/issues/5174)
- A draped layer keeps its old paint after a paint transition, a feature-state change or a zoom change within one zoom level: [#5166](https://github.com/maplibre/maplibre-native/issues/5166)
- On OpenGL the depth pass draws only 64 mesh tiles, so icons show through ridges past that: [#5167](https://github.com/maplibre/maplibre-native/issues/5167)
- A terrain whose source is missing or not a `raster-dem` blanks the draped layers: [#5168](https://github.com/maplibre/maplibre-native/issues/5168)
- A negative or very large exaggeration is not validated: [#5173](https://github.com/maplibre/maplibre-native/issues/5173)
