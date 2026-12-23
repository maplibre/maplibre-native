import CoreLocation
import MapLibre
import SwiftUI

/// The `gltf` layer: a 3D model drawn at each point feature. Which model a feature is drawn as is its `model-url`
/// layout property, here read from the feature, so the boxes around the building alternate between two models. The
/// heading, size and opacity are paint properties. Whether the building hides the models behind it is the
/// `model-occlusion` paint property, which is the same for a whole layer, so the style has a layer of each kind and a
/// feature's `occluded` property filters it into one of them. The blue boxes have an unlit top and lit walls, which
/// `model-material-colors` shades down to the shade floor.
struct GltfDemoView: View {
    @StateObject private var status = DemoStatus()
    @State private var models = GltfModels()

    var body: some View {
        ZStack(alignment: .top) {
            GltfMap(models: models, status: status)
            StatusBanner(status: status)
        }
        .safeAreaInset(edge: .bottom, spacing: 0) {
            ControlBar { GltfControls(models: $models) }
        }
    }
}

// MARK: Model

/// The feature properties of the models, which the layer's expressions read. Every model shares them, except its
/// `model`, which alternates.
struct GltfModels: Equatable {
    var heading = 0.0 // degrees
    var scale = 8.0 // meters, the boxes being one unit on every side
    var opacity = 1.0
    var occlusion = true
    var shadeFloor = 0.32 // the layer's default

    /// The models, in the order of `GltfMap.positions`.
    static let urls = ["asset://box-red.glb", "asset://box-shaded.glb"]

    func properties(at index: Int) -> [String: Any] {
        [
            "model": Self.urls[index % Self.urls.count], "heading": heading, "scale": scale, "opacity": opacity,
            "occluded": occlusion, "materials": materials,
        ]
    }

    /// The `model-material-colors` of the shaded box: the shade floor of its lit walls, which keep their own blue.
    /// Its unlit top takes no floor, and the red box's material is unnamed, so both are left alone.
    private var materials: String {
        let colors: [String: Any] = ["side": ["floor": shadeFloor]]
        guard let data = try? JSONSerialization.data(withJSONObject: colors) else { return "" }
        return String(decoding: data, as: UTF8.self)
    }
}

// MARK: Controls

private struct GltfControls: View {
    @Binding var models: GltfModels

    var body: some View {
        VStack(spacing: 6) {
            Toggle("Hidden behind the building", isOn: $models.occlusion)
            slider("Heading", $models.heading, 0 ... 360)
            slider("Size", $models.scale, 2 ... 20)
            slider("Opacity", $models.opacity, 0.1 ... 1)
            slider("Shading", $models.shadeFloor, 0 ... 1)
        }
        .font(.subheadline)
    }

    private func slider(_ title: String, _ value: Binding<Double>, _ range: ClosedRange<Double>) -> some View {
        HStack {
            Text(title).frame(width: 70, alignment: .leading)
            Slider(value: value, in: range)
        }
    }
}

// MARK: Map

private struct GltfMap: UIViewRepresentable {
    /// The middle of the building in `gltf.json`.
    static let center = CLLocationCoordinate2D(latitude: 52.3731, longitude: 4.8922)

    /// The models stand in a ring around the building, so that some of them are behind it.
    static let positions: [CLLocationCoordinate2D] = (0 ..< 8).map { index in
        let angle = Double(index) / 8 * 2 * .pi
        let meters = 40.0
        let metersPerDegree = 111_320.0
        return CLLocationCoordinate2D(
            latitude: center.latitude + meters * cos(angle) / metersPerDegree,
            longitude: center.longitude + meters * sin(angle) / (metersPerDegree * cos(center.latitude * .pi / 180))
        )
    }

    var models: GltfModels
    var status: DemoStatus

    func makeCoordinator() -> Coordinator { Coordinator(status: status) }

    func makeUIView(context: Context) -> MLNMapView {
        let mapView = MLNMapView.demoMap(style: "gltf")
        mapView.delegate = context.coordinator
        context.coordinator.models = models
        return mapView
    }

    func updateUIView(_: MLNMapView, context: Context) {
        context.coordinator.models = models
        context.coordinator.sync()
    }

    @MainActor
    final class Coordinator: NSObject, @preconcurrency MLNMapViewDelegate {
        let status: DemoStatus
        var models = GltfModels()
        private var source: MLNShapeSource?
        private var drawn: GltfModels?

        init(status: DemoStatus) {
            self.status = status
        }

        func mapView(_ mapView: MLNMapView, didFinishLoading style: MLNStyle) {
            mapView.look(at: GltfMap.center, zoom: 17.3, pitch: 60, heading: 20)
            source = style.demoSource("models", status: status)
            if let source { addModelsOnTopAtRuntime(style, source: source) }
            drawn = nil
            sync()
        }

        /// Replaces the `models-on-top` layer of `gltf.json` with the same layer added at runtime, as an app adds a
        /// layer of a plugin type that its style does not have.
        private func addModelsOnTopAtRuntime(_ style: MLNStyle, source: MLNSource) {
            guard let fromStyle = style.layer(withIdentifier: "models-on-top") as? MLNPluginTypeStyleLayer else {
                status.report("The style has no gltf layer named models-on-top")
                return
            }
            let layer: MLNPluginTypeStyleLayer
            do {
                layer = try MLNPluginTypeStyleLayer(identifier: "models-on-top", type: "gltf", source: source)
                layer.predicate = NSPredicate(format: "occluded == NO")
                try layer.setValue(NSExpression(forKeyPath: "model"), forStyleProperty: "model-url")
                try layer.setValue(NSExpression(forConstantValue: false), forStyleProperty: "model-occlusion")
                try layer.setValue(NSExpression(forKeyPath: "heading"), forStyleProperty: "model-heading")
                try layer.setValue(NSExpression(forKeyPath: "scale"), forStyleProperty: "model-scale")
                try layer.setValue(NSExpression(forKeyPath: "opacity"), forStyleProperty: "model-opacity")
            } catch {
                status.report("gltf: \(error.localizedDescription)")
                return
            }

            let ids = style.layers.map(\.identifier)
            let above = ids.firstIndex(of: "models-on-top").flatMap { $0 + 1 < ids.count ? ids[$0 + 1] : nil }
            style.removeLayer(fromStyle)
            if let above, let aboveLayer = style.layer(withIdentifier: above) {
                style.insertLayer(layer, below: aboveLayer)
            } else {
                style.addLayer(layer)
            }
            NSLog("GltfDemo: added %@ of type %@: model-scale = %@", layer.identifier, layer.type,
                  layer.value(forStyleProperty: "model-scale")?.description ?? "nil")
        }

        func mapViewDidFailLoadingMap(_: MLNMapView, withError error: Error) {
            status.report("gltf: \(error.localizedDescription)")
        }

        /// Draws the models, when they have changed.
        func sync() {
            guard let source, drawn != models else { return }
            source.shape = MLNShapeCollectionFeature(shapes: GltfMap.positions.enumerated().map { index, coordinate in
                let feature = MLNPointFeature()
                feature.coordinate = coordinate
                feature.attributes = models.properties(at: index)
                return feature
            })
            drawn = models
        }
    }
}
