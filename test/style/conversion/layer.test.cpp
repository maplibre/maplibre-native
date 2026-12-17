#include <mln/test/util.hpp>

#include <mln/style/conversion/filter.hpp>
#include <mln/style/conversion/json.hpp>
#include <mln/style/conversion/layer.hpp>
#include <mln/style/layers/background_layer_impl.hpp>
#include <mln/style/layers/symbol_layer.hpp>
#include <mln/style/layers/symbol_layer_impl.hpp>
#include <mln/test/stub_geometry_tile_feature.hpp>

#include <rapidjson/prettywriter.h>

using namespace mln;
using namespace mln::style;
using namespace mln::style::conversion;
using namespace std::literals::chrono_literals;

std::unique_ptr<Layer> parseLayer(const std::string& src) {
    Error error;
    auto layer = convertJSON<std::unique_ptr<Layer>>(src, error);
    if (layer) return std::move(*layer);
    return nullptr;
}

Filter parseFilter(const std::string& expression) {
    Error error;
    return *convertJSON<Filter>(expression, error);
}

std::string stringifyLayer(const Value& value) {
    rapidjson::StringBuffer s;
    rapidjson::PrettyWriter<rapidjson::StringBuffer> writer(s);
    writer.SetIndent(' ', 2u);
    stringify(writer, value);
    return s.GetString();
}

TEST(StyleConversion, LayerTransition) {
    auto layer = parseLayer(R"JSON({
        "type": "background",
        "id": "background",
        "paint": {
            "background-color-transition": {
                "duration": 400,
                "delay": 500
            }
        }
    })JSON");
    ASSERT_STREQ("background", layer->getTypeInfo()->type);
    ASSERT_EQ(400ms, *static_cast<BackgroundLayer*>(layer.get())->impl().paint.get<BackgroundColor>().options.duration);
    ASSERT_EQ(500ms, *static_cast<BackgroundLayer*>(layer.get())->impl().paint.get<BackgroundColor>().options.delay);
}

TEST(StyleConversion, SerializeDefaults) {
    auto layer = parseLayer(R"JSON({
        "type": "background",
        "id": "background"
    })JSON");

    EXPECT_NE(nullptr, layer);
    auto value = layer->serialize();
    EXPECT_NE(nullptr, value.getObject());
    EXPECT_EQ(2u, value.getObject()->size());
}

TEST(StyleConversion, RoundtripWithTransitions) {
    auto layer = parseLayer(R"JSON({
        "type": "background",
        "id": "background",
        "paint": {
            "background-color-transition": {
                "duration": 400,
                "delay": 500
            }
        }
    })JSON");

    EXPECT_NE(nullptr, layer);
    auto value = layer->serialize();
    EXPECT_NE(nullptr, value.getObject());
    EXPECT_EQ(3u, value.getObject()->size());

    auto roundTripped = parseLayer(stringifyLayer(value));
    EXPECT_NE(nullptr, roundTripped);
    auto roundTrippedValue = roundTripped->serialize();
    EXPECT_NE(nullptr, roundTrippedValue.getObject());
    EXPECT_EQ(3u, roundTrippedValue.getObject()->size());
}

TEST(StyleConversion, OverrideDefaults) {
    auto layer = parseLayer(R"JSON({
        "type": "symbol",
        "id": "symbol",
        "source": "composite",
        "source-layer": "landmarks",
        "filter": ["has", "monuments"],
        "minzoom": 12,
        "maxzoom": 18,
        "layout": {
            "visibility": "none",
            "text-field": ["format",
                            "Hello",
                            ["image", ["get", "world"]],
                            "Example", {"text-color": "rgba(128, 255, 39, 1)"}
                          ],
            "icon-image": ["image", ["get", "landmark_image"]],
            "text-size": 24
        },
        "paint": {
            "text-color": "turquoise",
            "text-color-transition": {
                "duration": 300,
                "delay": 100
            }
        }
    })JSON");

    EXPECT_NE(nullptr, layer);
    auto value = layer->serialize();
    EXPECT_NE(nullptr, value.getObject());
    const auto& object = *(value.getObject());
    EXPECT_EQ(9u, object.size());
    EXPECT_EQ(4u, object.at("layout").getObject()->size());
    EXPECT_EQ(2u, object.at("paint").getObject()->size());

    auto roundTripped = parseLayer(stringifyLayer(value));
    EXPECT_NE(nullptr, roundTripped);
    auto roundTrippedValue = roundTripped->serialize();
    const auto& roundTrippedObject = *(roundTrippedValue.getObject());
    EXPECT_NE(nullptr, roundTrippedValue.getObject());
    EXPECT_EQ(9u, roundTrippedObject.size());
    EXPECT_EQ(4u, roundTrippedObject.at("layout").getObject()->size());
    EXPECT_EQ(2u, roundTrippedObject.at("paint").getObject()->size());
}

TEST(StyleConversion, SetGenericProperties) {
    auto layer = parseLayer(R"JSON({
        "type": "symbol",
        "id": "symbol",
        "source": "composite",
        "source-layer": "landmarks",
        "filter": ["has", "monuments"],
        "minzoom": 12,
        "maxzoom": 18
    })JSON");

    ASSERT_NE(nullptr, layer);
    EXPECT_EQ(parseFilter(R"FILTER(["has", "monuments"])FILTER").serialize(), layer->getFilter().serialize());
    EXPECT_EQ(12.0f, layer->getMinZoom());
    EXPECT_EQ(18.0f, layer->getMaxZoom());
    EXPECT_EQ("landmarks", layer->getSourceLayer());

    const JSValue newComposite("composite_2");
    layer->setProperty("source", Convertible(&newComposite));
    EXPECT_EQ("composite_2", layer->getSourceID());

    const JSValue newSourceLayer("poi");
    layer->setProperty("source-layer", Convertible(&newSourceLayer));
    EXPECT_EQ("poi", layer->getSourceLayer());

    const JSValue newMinZoom(1.0f);
    layer->setProperty("minzoom", Convertible(&newMinZoom));
    EXPECT_EQ(1.0f, layer->getMinZoom());

    const JSValue newMaxZoom(22.0f);
    layer->setProperty("maxzoom", Convertible(&newMaxZoom));
    EXPECT_EQ(22.0f, layer->getMaxZoom());
}

TEST(StyleConversion, SymbolHeightOffset) {
    auto layer = parseLayer(R"JSON({
        "type": "symbol",
        "id": "symbol",
        "source": "composite",
        "layout": {
            "symbol-height-offset": 30
        }
    })JSON");

    ASSERT_NE(nullptr, layer);
    auto& symbolLayer = static_cast<SymbolLayer&>(*layer);
    EXPECT_EQ(0.0f, SymbolLayer::getDefaultSymbolHeightOffset().asConstant());
    ASSERT_TRUE(symbolLayer.getSymbolHeightOffset().isConstant());
    EXPECT_EQ(30.0f, symbolLayer.getSymbolHeightOffset().asConstant());
    EXPECT_EQ(30.0, *layer->getProperty("symbol-height-offset").getValue().getDouble());

    auto roundTripped = parseLayer(stringifyLayer(layer->serialize()));
    ASSERT_NE(nullptr, roundTripped);
    EXPECT_EQ(symbolLayer.getSymbolHeightOffset(), static_cast<SymbolLayer&>(*roundTripped).getSymbolHeightOffset());

    rapidjson::GenericDocument<rapidjson::UTF8<>, rapidjson::CrtAllocator> document;
    const JSValue* json = &document;

    // Zoom-dependent values are supported.
    document.Parse<0>(R"(["interpolate", ["linear"], ["zoom"], 15, 0, 18, 60])");
    ASSERT_FALSE(document.HasParseError());
    EXPECT_FALSE(layer->setProperty("symbol-height-offset", Convertible(json)));
    ASSERT_TRUE(symbolLayer.getSymbolHeightOffset().isExpression());
    EXPECT_FALSE(symbolLayer.getSymbolHeightOffset().isZoomConstant());

    // Feature-dependent values are supported too.
    document.Parse<0>(R"(["get", "height"])");
    ASSERT_FALSE(document.HasParseError());
    EXPECT_FALSE(layer->setProperty("symbol-height-offset", Convertible(json)));
    EXPECT_TRUE(symbolLayer.getSymbolHeightOffset().isDataDriven());
}

// `symbol-height-offset` takes feature expressions, as in maplibre-gl-js (the terrain/symbol-height-offset render
// tests raise one of two markers with `["get", "elevation"]`), and is evaluated per feature.
TEST(StyleConversion, SymbolHeightOffsetFromFeature) {
    auto layer = parseLayer(R"JSON({
        "type": "symbol",
        "id": "symbol",
        "source": "composite",
        "layout": {
            "symbol-height-offset": ["get", "elevation"]
        }
    })JSON");

    ASSERT_NE(nullptr, layer) << "the layer is dropped when the property does not parse";
    auto& symbolLayer = static_cast<SymbolLayer&>(*layer);
    ASSERT_TRUE(symbolLayer.getSymbolHeightOffset().isDataDriven());

    const auto layout = symbolLayer.impl().layout.evaluate(PropertyEvaluationParameters(16.0f));
    const CanonicalTileID canonical(16, 0, 0);
    EXPECT_EQ(150.0f,
              layout.evaluate<SymbolHeightOffset>(16.0f, StubGeometryTileFeature({{"elevation", 150.0}}), canonical));
    EXPECT_EQ(0.0f,
              layout.evaluate<SymbolHeightOffset>(16.0f, StubGeometryTileFeature({{"elevation", 0.0}}), canonical));
    EXPECT_EQ(0.0f, layout.evaluate<SymbolHeightOffset>(16.0f, StubGeometryTileFeature({}), canonical))
        << "a feature without the value takes the default";
}

TEST(StyleConversion, SymbolHeightAnchor) {
    auto layer = parseLayer(R"JSON({
        "type": "symbol",
        "id": "symbol",
        "source": "composite",
        "layout": {
            "symbol-height-offset": 30,
            "symbol-height-anchor": "absolute"
        }
    })JSON");

    ASSERT_NE(nullptr, layer);
    auto& symbolLayer = static_cast<SymbolLayer&>(*layer);
    EXPECT_EQ(SymbolHeightAnchorType::Ground, SymbolLayer::getDefaultSymbolHeightAnchor().asConstant());
    ASSERT_TRUE(symbolLayer.getSymbolHeightAnchor().isConstant());
    EXPECT_EQ(SymbolHeightAnchorType::Absolute, symbolLayer.getSymbolHeightAnchor().asConstant());
    EXPECT_EQ("absolute", *layer->getProperty("symbol-height-anchor").getValue().getString());

    auto roundTripped = parseLayer(stringifyLayer(layer->serialize()));
    ASSERT_NE(nullptr, roundTripped);
    EXPECT_EQ(symbolLayer.getSymbolHeightAnchor(), static_cast<SymbolLayer&>(*roundTripped).getSymbolHeightAnchor());

    // An unknown value is rejected and keeps the previous one.
    rapidjson::GenericDocument<rapidjson::UTF8<>, rapidjson::CrtAllocator> document;
    const JSValue* json = &document;
    document.Parse<0>(R"("sea")");
    ASSERT_FALSE(document.HasParseError());
    EXPECT_TRUE(layer->setProperty("symbol-height-anchor", Convertible(json)));
    EXPECT_EQ(SymbolHeightAnchorType::Absolute, symbolLayer.getSymbolHeightAnchor().asConstant());

    document.Parse<0>(R"("ground")");
    ASSERT_FALSE(document.HasParseError());
    EXPECT_FALSE(layer->setProperty("symbol-height-anchor", Convertible(json)));
    EXPECT_EQ(SymbolHeightAnchorType::Ground, symbolLayer.getSymbolHeightAnchor().asConstant());
}
