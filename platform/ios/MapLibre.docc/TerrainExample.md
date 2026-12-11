# 3D Terrain

Drape the map over elevation data and draw it in 3D.

> Note: This example uses UIKit.

Terrain needs an ``MLNRasterDEMSource`` with elevation tiles. Add the source to the style, then set ``MLNStyle/terrain`` to an ``MLNTerrain`` object that names it. Set it to `nil` to make the map flat again. An ``MLNTerrain`` is immutable, so to change the exaggeration, set a new object. An exaggeration of `1` is true scale and `0` flattens the map.

Set the terrain after the style has loaded. Loading a style replaces the terrain. You can use the ``MLNMapViewDelegate/mapView:didFinishLoadingStyle:`` method as an indicator that it's safe to modify the map's style.

Give the source a TileJSON URL. The TileJSON carries the encoding and the tile size of the elevation tiles. This example adds a slider that sets the exaggeration.

<!-- include-example(TerrainExample) -->

```swift
class TerrainExample: UIViewController, MLNMapViewDelegate {
    var mapView: MLNMapView!
    var slider: UISlider!
    let demSourceIdentifier = "terrain-dem"

    override func viewDidLoad() {
        super.viewDidLoad()

        mapView = MLNMapView(frame: view.bounds, styleURL: OPENFREEMAP_LIBERTY_STYLE)
        mapView.autoresizingMask = [.flexibleWidth, .flexibleHeight]
        mapView.delegate = self

        // Look at the Matterhorn from the north-east, with the map tilted.
        mapView.camera = MLNMapCamera(
            lookingAtCenter: CLLocationCoordinate2D(latitude: 45.9763, longitude: 7.6586),
            altitude: 20000,
            pitch: 60,
            heading: 35
        )

        view.addSubview(mapView)

        addSlider()
    }

    // Add a slider that sets the exaggeration of the terrain.
    func addSlider() {
        slider = UISlider()
        slider.translatesAutoresizingMaskIntoConstraints = false
        slider.minimumValue = 0
        slider.maximumValue = 3
        slider.value = 1
        slider.isContinuous = true

        slider.addTarget(self, action: #selector(changeExaggeration), for: .valueChanged)
        view.addSubview(slider)
        NSLayoutConstraint.activate([
            slider.leadingAnchor.constraint(equalTo: view.leadingAnchor, constant: 40.0),
            slider.trailingAnchor.constraint(equalTo: view.trailingAnchor, constant: -40.0),
            slider.bottomAnchor.constraint(equalTo: view.bottomAnchor, constant: -75.0),
        ])
    }

    func mapView(_: MLNMapView, didFinishLoading style: MLNStyle) {
        // Loading a style replaces the terrain, so set it after the style has loaded.
        // The TileJSON of the source carries the encoding and the tile size of the elevation tiles.
        guard let tileJSON = URL(string: "https://tiles.mapterhorn.com/tilejson.json") else { return }
        let source = MLNRasterDEMSource(identifier: demSourceIdentifier, configurationURL: tileJSON)
        style.addSource(source)

        style.terrain = MLNTerrain(sourceIdentifier: demSourceIdentifier, exaggeration: 1)
    }

    @objc func changeExaggeration() {
        // An MLNTerrain is immutable. To change the exaggeration, set a new one.
        mapView.style?.terrain = MLNTerrain(
            sourceIdentifier: demSourceIdentifier,
            exaggeration: CGFloat(slider.value)
        )
    }
}
```

## Read the ground height

``MLNMapView/terrainElevationForCoordinate:`` returns the height of the drawn terrain under a coordinate, in meters with the exaggeration applied. It returns `nil` when terrain is off or the elevation tile has not loaded yet. Divide by the exaggeration to get the true elevation.

```swift
let height = mapView.terrainElevation(at: coordinate)?.doubleValue
```

## Place the camera at an eye position

With terrain on, gestures move the center of the map up onto the ground under it. ``MLNMapView/centerCoordinate`` and ``MLNMapView/zoomLevel`` describe the same view only at the same ``MLNMapView/centerAltitude``, so save the altitude with them, and restore it with ``MLNMapView/setCenterAltitudeKeepingView:`` before setting them.

To put the camera over a coordinate at a given height, set the field of view first, then call ``MLNMapView/setCenterCoordinate:centerAltitude:fromEyeCoordinate:eyeAltitude:``:

```swift
mapView.fieldOfView = 60
mapView.setCenter(
    CLLocationCoordinate2D(latitude: 38.69, longitude: -119.99), centerAltitude: 2700,
    fromEyeCoordinate: CLLocationCoordinate2D(latitude: 38.70, longitude: -120.07), eyeAltitude: 3100
)
```

``MLNMapView/fieldOfView`` is the vertical field of view in degrees, from 0.1 to 150, and the default is about 36.87. Changing it after the call moves the camera off the eye. The pitch is limited by ``MLNMapView/maximumPitch``, and where a limit applies the camera is not at the eye position. Turn off ``MLNMapView/centerClampedToGround`` to keep the camera where the call put it.

## Tune the terrain

These options belong to the map view and not to the style:

- ``MLNMapView/terrainLoadMode`` spreads tile and drape work over frames. See ``MLNTerrainLoadMode``.
- ``MLNMapView/terrainSkirtLength`` removes the vertical skirts, which show over a transparent map. See ``MLNTerrainSkirtLength``.
- ``MLNMapView/terrainHazeColor`` and ``MLNMapView/terrainHazeRange`` fade far terrain toward a color. The haze is off until the range is above `1`.

## Known limitations

- `symbol-height-offset` and `symbol-height-anchor` do not work with terrain: [#5171](https://github.com/maplibre/maplibre-native/issues/5171)
- The pattern on fill-extrusion walls is shifted against MapLibre GL JS: [#5172](https://github.com/maplibre/maplibre-native/issues/5172)
- Removing and re-adding terrain leaves the camera too low and the center off: [#5169](https://github.com/maplibre/maplibre-native/issues/5169)
- Overlay tile sources keep up to 190 tiles loaded at a ground-level eye: [#5174](https://github.com/maplibre/maplibre-native/issues/5174)
- A steady view at pitch 75 costs about three times the frame time of pitch 60: [#5174](https://github.com/maplibre/maplibre-native/issues/5174)
- A draped layer keeps its old paint after a paint transition, a feature-state change or a zoom change within one zoom level: [#5166](https://github.com/maplibre/maplibre-native/issues/5166)
- A terrain whose source is missing or not a `raster-dem` blanks the draped layers: [#5168](https://github.com/maplibre/maplibre-native/issues/5168)
- A negative or very large exaggeration is not validated: [#5173](https://github.com/maplibre/maplibre-native/issues/5173)
