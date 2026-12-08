import MapLibre
import SwiftUI
import UIKit

// #-example-code(TerrainExample)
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

// #-end-example-code

struct TerrainExampleUIViewControllerRepresentable: UIViewControllerRepresentable {
    typealias UIViewControllerType = TerrainExample

    func makeUIViewController(context _: Context) -> TerrainExample {
        TerrainExample()
    }

    func updateUIViewController(_: TerrainExample, context _: Context) {}
}
