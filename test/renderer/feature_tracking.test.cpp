#include <mln/gfx/headless_frontend.hpp>
#include <mln/map/map_observer.hpp>
#include <mln/map/map.hpp>
#include <mln/map/rendered_feature_properties.hpp>
#include <mln/style/expression/dsl.hpp>
#include <mln/style/layers/background_layer.hpp>
#include <mln/style/layers/circle_layer.hpp>
#include <mln/style/layers/fill_extrusion_layer.hpp>
#include <mln/style/layers/fill_layer.hpp>
#include <mln/style/layers/line_layer.hpp>
#include <mln/style/layers/symbol_layer.hpp>
#include <mln/style/projection.hpp>
#include <mln/style/sources/custom_geometry_source.hpp>
#include <mln/style/sources/geojson_source.hpp>
#include <mln/style/style.hpp>
#include <mln/style/types.hpp>
#include <mln/test/map_adapter.hpp>
#include <mln/test/stub_file_source.hpp>
#include <mln/test/util.hpp>
#include <mln/util/io.hpp>
#include <mln/util/run_loop.hpp>

#include <mapbox/geojson.hpp>

#include <gtest/gtest.h>

#include <filesystem>
#include <memory>
#include <optional>
#include <utility>

using namespace mln;
using namespace mln::style;
using namespace mln::style::expression;
using namespace mln::util;

struct FeatureTrackingTest {
    util::RunLoop loop;
    HeadlessFrontend frontend;
    std::shared_ptr<StubFileSource> fileSource = std::make_shared<StubFileSource>();
    MapAdapter map;

    FeatureTrackingTest(const CameraOptions& cameraOptions = CameraOptions(),
                        RenderedFeatureProperties properties = RenderedFeatureProperties::all())
        : FeatureTrackingTest(defaultGeometry(), cameraOptions, std::move(properties)) {}

    FeatureTrackingTest(const mapbox::geojson::geojson& geojson,
                        const CameraOptions& cameraOptions = CameraOptions(),
                        RenderedFeatureProperties properties = RenderedFeatureProperties::all())
        : frontend(1.0f),
          map(frontend,
              MapObserver::nullObserver(),
              fileSource,
              MapOptions().withMapMode(MapMode::Static).withSize(frontend.getSize())) {
        // Set retention before any tile is loaded. Later changes apply only to newly loaded tiles.
        map.setCaptureRenderedFeatureInfo(true);
        map.setCaptureRenderedFeatureProperties(std::move(properties));

        fileSource->glyphsResponse = [&](const Resource&) {
            Response response;
            response.data = std::make_shared<std::string>(util::read_file(glyphPath));
            return response;
        };

        auto source = std::make_unique<GeoJSONSource>(sourceName);
        source->setGeoJSON(geojson);

        map.getStyle().loadJSON(util::read_file(fixtureBase + "api/empty.json"));
        map.getStyle().addSource(std::move(source));

        auto bgLayer = std::make_unique<BackgroundLayer>("background");
        bgLayer->setBackgroundColor({{1, 1, 1, 1}});
        map.getStyle().addLayer(std::move(bgLayer));

        auto fillLayer = std::make_unique<FillLayer>(fillLayerName, sourceName);
        fillLayer->setVisibility(VisibilityType::None);
        fillLayer->setFillColor({{0, 0, 1, 1}});
        map.getStyle().addLayer(std::move(fillLayer));

        auto lineLayer = std::make_unique<LineLayer>(lineLayerName, sourceName);
        lineLayer->setVisibility(VisibilityType::None);
        lineLayer->setLineColor({{0, 0, 0, 1}});
        lineLayer->setLineWidth({2.0f});
        map.getStyle().addLayer(std::move(lineLayer));

        auto circleLayer = std::make_unique<CircleLayer>(circleLayerName, sourceName);
        circleLayer->setVisibility(VisibilityType::None);
        circleLayer->setCircleColor({{0, 0, 0, 1}});
        circleLayer->setCircleOpacity(0);
        circleLayer->setCircleRadius({30.0f});
        circleLayer->setCircleStrokeColor({{0, 0, 0, 1}});
        circleLayer->setCircleStrokeWidth({2.0f});
        map.getStyle().addLayer(std::move(circleLayer));

        auto symLayer = std::make_unique<SymbolLayer>(symbolLayerName, sourceName);
        symLayer->setVisibility(VisibilityType::None);
        symLayer->setIconAllowOverlap(false);
        symLayer->setSymbolPlacement(SymbolPlacementType::Point);
        symLayer->setIconImage({markerName});
        symLayer->setTextField({dsl::format(dsl::get(dsl::literal("name")))});
        symLayer->setTextSize({24.0f});
        symLayer->setTextColor({{0, 0, 0, 1}});
        symLayer->setTextAnchor(SymbolAnchorType::Right);
        symLayer->setTextOffset({{1, 0}});
        map.getStyle().addLayer(std::move(symLayer));

        auto image = decodeImage(util::read_file(markerPath));
        map.getStyle().addImage(std::make_unique<style::Image>(markerName, std::move(image), 1.0f));

        map.setDebug(MapDebugOptions::TileBorders);
        map.jumpTo(cameraOptions);
    }
    auto run(std::vector<std::string> images = {currentTestName()},
             double imageThreshold = 0.0,
             double pixelThreshold = 0.1) {
        auto result = frontend.render(map);

        if (!images.empty()) {
            std::ranges::transform(images, images.begin(), [&](const auto& img) { return fixturePath + img; });
#if !TEST_READ_ONLY
            std::ranges::for_each(images, [](const auto& img) { std::filesystem::create_directories(img); });
#endif
            test::checkImages(images, result.image, imageThreshold, pixelThreshold);
        }
        return result;
    }

    auto getLineLayer() { return static_cast<LineLayer*>(map.getStyle().getLayer(lineLayerName)); }
    auto getFillLayer() { return static_cast<FillLayer*>(map.getStyle().getLayer(fillLayerName)); }
    auto getCircleLayer() { return static_cast<CircleLayer*>(map.getStyle().getLayer(circleLayerName)); }
    auto getSymbolLayer() { return static_cast<SymbolLayer*>(map.getStyle().getLayer(symbolLayerName)); }

    static mapbox::geojson::feature_collection defaultGeometry() {
        return {
            {Geometry<double>{Point<double>{0.01, 0.02}}, {{"name", "0"}, {"opacity", 0.5}}, "pt0"},
            {Geometry<double>{Point<double>{0.012, 0.022}}, {{"name", "0"}}, "pt0_overlap"},
            {Geometry<double>{Point<double>{0.03, -0.04}}, {{"name", "1"}, {"opacity", 0.0}}, "pt1"},
            {Geometry<double>{Point<double>{0.1, 0.2}}, {{"name", "2"}}, "pt2"}, // outside the rendered area
            {Geometry<double>{LineString<double>{{0.01, 0.02}, {0.03, -0.04}}}, {{"name", "3"}}, "l1"},
            {Geometry<double>{Polygon<double>{{{0.01, 0.02}, {0.03, -0.04}, {-0.07, -0.08}, {-0.06, 0.04}}}},
             {{"name", "4"}},
             "poly0"},
        };
    }
    static std::string currentTestName() {
        auto testInfo = ::testing::UnitTest::GetInstance()->current_test_info();
        return testInfo ? testInfo->name() : std::string{};
    }

    const std::string sourceName = "source";
    const std::string markerName = "marker";
    const std::string lineLayerName = "line";
    const std::string fillLayerName = "fill";
    const std::string circleLayerName = "circle";
    const std::string symbolLayerName = "symbol";

    const std::string fixtureBase = "test/fixtures/";
    const std::string fixturePath = fixtureBase + "feature_tracking/";
    const std::string glyphPath = fixtureBase + "resources/glyphs.pbf";
    const std::string markerPath = fixtureBase + "sprites/default_marker.png";
};

TEST(FeatureTracking, ApiQuery) {
    FeatureTrackingTest test(CameraOptions().withZoom(10));
    test.getSymbolLayer()->setVisibility(VisibilityType::Visible);
    test.run();

    // Positive and negative results on each filter criterion
    const std::optional<std::string> any;
    EXPECT_EQ(3, test.map.getRenderedFeatureCount());
    EXPECT_EQ(3, test.map.getRenderedFeatureCount(any, any, any));
    EXPECT_EQ(1, test.map.getRenderedFeatureCount("pt0"));
    EXPECT_EQ(0, test.map.getRenderedFeatureCount("pt2"));
    EXPECT_EQ(1, test.map.getRenderedFeatureCount("pt0", "symbol"));
    EXPECT_EQ(0, test.map.getRenderedFeatureCount("pt0", "symbol0"));
    EXPECT_EQ(3, test.map.getRenderedFeatureCount(any, "symbol"));
    EXPECT_EQ(0, test.map.getRenderedFeatureCount(any, "symbol0"));
    EXPECT_EQ(3, test.map.getRenderedFeatureCount(any, any, test.sourceName));
    EXPECT_EQ(0, test.map.getRenderedFeatureCount(any, any, test.sourceName + "x"));
    EXPECT_EQ(1, test.map.getRenderedFeatureCount("pt0", "symbol", test.sourceName));
    EXPECT_EQ(0, test.map.getRenderedFeatureCount("pt0", "symbol", test.sourceName + "x"));
}

TEST(FeatureTracking, NDCBoundSymbol) {
    FeatureTrackingTest test(CameraOptions().withZoom(10.0));
    test.getSymbolLayer()->setVisibility(VisibilityType::Visible);
    test.getLineLayer()->setVisibility(VisibilityType::Visible);
    test.run();

    EXPECT_EQ(1, test.map.getRenderedFeatureCount("pt0"));
    test.map.getRenderedFeatures("pt0", std::nullopt, std::nullopt, [](const auto&, const auto& info) -> bool {
        EXPECT_GT(info.ndcBound.minX, 0.0);
        EXPECT_LT(info.ndcBound.maxX, 0.5);
        EXPECT_GT(info.ndcBound.minY, 0.0);
        EXPECT_LT(info.ndcBound.maxY, 0.5);
        return true;
    });

    EXPECT_EQ(1, test.map.getRenderedFeatureCount("poly0", test.symbolLayerName));
    test.map.getRenderedFeatures(
        "poly0", test.symbolLayerName, std::nullopt, [](const auto&, const auto& info) -> bool {
            EXPECT_LT(info.ndcBound.maxX, 0.0);
            EXPECT_LT(info.ndcBound.maxY, 0.1);
            return true;
        });

    EXPECT_EQ(1, test.map.getRenderedFeatureCount("l1", test.lineLayerName));
    test.map.getRenderedFeatures("l1", test.lineLayerName, std::nullopt, [](const auto&, const auto& info) -> bool {
        EXPECT_GT(info.ndcBound.minX, 0.1);
        EXPECT_LT(info.ndcBound.maxX, 0.5);
        EXPECT_GT(info.ndcBound.minY, -0.5);
        EXPECT_LT(info.ndcBound.maxY, 0.5);
        return true;
    });
}

TEST(FeatureTracking, NDCBoundSymbolOffset) {
    FeatureTrackingTest test(CameraOptions().withZoom(10.0));
    test.getSymbolLayer()->setVisibility(VisibilityType::Visible);
    test.getSymbolLayer()->setIconTranslate({{-140, -80}});
    test.getSymbolLayer()->setTextTranslate({{-140, -80}});
    test.run();

    EXPECT_EQ(1, test.map.getRenderedFeatureCount("pt0"));
    test.map.getRenderedFeatures("pt0", std::nullopt, std::nullopt, [](const auto&, const auto& info) -> bool {
        EXPECT_LT(info.ndcBound.minX, -1.0);
        EXPECT_LT(info.ndcBound.maxX, -0.5);
        EXPECT_GT(info.ndcBound.minY, 0.5);
        EXPECT_GT(info.ndcBound.maxY, 1.0);
        return true;
    });
}

// A variable-anchor label lays out with its translation already applied; the capture follows it once.
TEST(FeatureTracking, NDCBoundTranslatedVariableAnchor) {
    const auto captureAt = [](const std::array<float, 2>& translate, double& height) {
        FeatureTrackingTest test(CameraOptions().withZoom(10.0));
        test.getSymbolLayer()->setVisibility(VisibilityType::Visible);
        test.getSymbolLayer()->setIconImage({});
        test.getSymbolLayer()->setTextVariableAnchor({{SymbolAnchorType::Center}});
        test.getSymbolLayer()->setTextPitchAlignment(AlignmentType::Map);
        test.getSymbolLayer()->setTextTranslate({translate});
        test.run({});
        height = test.frontend.getSize().height;
        double maxY = 0;
        EXPECT_EQ(1, test.map.getRenderedFeatureCount("pt0"));
        test.map.getRenderedFeatures("pt0", std::nullopt, std::nullopt, [&](const auto&, const auto& info) -> bool {
            maxY = info.ndcBound.maxY;
            return true;
        });
        return maxY;
    };
    double height = 0;
    const double untranslated = captureAt({0, 0}, height);
    const double translated = captureAt({0, -50}, height);
    EXPECT_NEAR(2 * 50 / height, translated - untranslated, 1e-3);
}

// A layer drawn from a bucket that another layer places is captured at its own translation, where it is drawn.
TEST(FeatureTracking, NDCBoundSharedBucketAtAnotherTranslation) {
    FeatureTrackingTest test(CameraOptions().withZoom(10.0));
    auto* leader = test.getSymbolLayer();
    leader->setVisibility(VisibilityType::Visible);
    leader->setIconImage({});
    leader->setTextVariableAnchor({{SymbolAnchorType::Center}});
    leader->setTextPitchAlignment(AlignmentType::Map);
    auto follower = leader->cloneRef("follower");
    static_cast<SymbolLayer&>(*follower).setTextTranslate({{0, -50}});
    test.map.getStyle().addLayer(std::move(follower));
    test.run({});
    const auto maxY = [&](const std::string& layerID) {
        double y = 0;
        EXPECT_EQ(1, test.map.getRenderedFeatureCount("pt0", layerID));
        test.map.getRenderedFeatures("pt0", layerID, std::nullopt, [&](const auto&, const auto& info) -> bool {
            y = info.ndcBound.maxY;
            return true;
        });
        return y;
    };
    EXPECT_NEAR(2 * 50 / double(test.frontend.getSize().height), maxY("follower") - maxY(test.symbolLayerName), 1e-3);
}

TEST(FeatureTracking, NDCBoundCircle) {
    FeatureTrackingTest test(CameraOptions().withZoom(10.0));
    test.getCircleLayer()->setVisibility(VisibilityType::Visible);
    test.getCircleLayer()->setCircleTranslate({{-100, -20}});
    test.getSymbolLayer()->setVisibility(VisibilityType::Visible);
    test.run();

    EXPECT_EQ(1, test.map.getRenderedFeatureCount("pt0", test.circleLayerName));
    test.map.getRenderedFeatures("pt0", test.circleLayerName, std::nullopt, [](const auto&, const auto& info) -> bool {
        EXPECT_LT(info.ndcBound.maxX, 0.0);
        EXPECT_GT(info.ndcBound.minY, 0.0);
        return true;
    });
    EXPECT_EQ(1, test.map.getRenderedFeatureCount("pt1", test.circleLayerName));
    test.map.getRenderedFeatures("pt1", test.circleLayerName, std::nullopt, [](const auto&, const auto& info) -> bool {
        EXPECT_LT(info.ndcBound.maxX, 0.0);
        EXPECT_LT(info.ndcBound.maxY, 0.0);
        return true;
    });
}

// Cover the combinations of pitch options, which each project the vertices differently
TEST(FeatureTracking, NDCBoundCirclePitch1) {
    FeatureTrackingTest test(CameraOptions().withZoom(10.0).withPitch(60));
    test.getCircleLayer()->setVisibility(VisibilityType::Visible);
    test.getCircleLayer()->setCirclePitchAlignment(AlignmentType::Map);
    test.getCircleLayer()->setCirclePitchScale(CirclePitchScaleType::Map);
    test.run({test.currentTestName()}, 0.05);

    EXPECT_EQ(1, test.map.getRenderedFeatureCount("pt2", test.circleLayerName));
    test.map.getRenderedFeatures("pt2", test.circleLayerName, std::nullopt, [](const auto&, const auto& info) -> bool {
        EXPECT_LT(info.ndcBound.maxX, 0.9);
        EXPECT_LT(info.ndcBound.minX, 0.6);
        EXPECT_LT(info.ndcBound.maxY, 0.8);
        EXPECT_GT(info.ndcBound.minY, 0.6);
        return true;
    });
}

TEST(FeatureTracking, NDCBoundCirclePitch2) {
    FeatureTrackingTest test(CameraOptions().withZoom(10.0).withPitch(60));
    test.getCircleLayer()->setVisibility(VisibilityType::Visible);
    test.getCircleLayer()->setCirclePitchAlignment(AlignmentType::Map);
    test.getCircleLayer()->setCirclePitchScale(CirclePitchScaleType::Viewport);
    test.run({test.currentTestName()}, 0.05);
    EXPECT_EQ(1, test.map.getRenderedFeatureCount("pt2", test.circleLayerName));
}

TEST(FeatureTracking, NDCBoundCirclePitch3) {
    FeatureTrackingTest test(CameraOptions().withZoom(10.0).withPitch(60));
    test.getCircleLayer()->setVisibility(VisibilityType::Visible);
    test.getCircleLayer()->setCirclePitchAlignment(AlignmentType::Viewport);
    test.getCircleLayer()->setCirclePitchScale(CirclePitchScaleType::Map);
    test.run({test.currentTestName()}, 0.05);
    EXPECT_EQ(1, test.map.getRenderedFeatureCount("pt2", test.circleLayerName));
}

TEST(FeatureTracking, NDCBoundCirclePitch4) {
    FeatureTrackingTest test(CameraOptions().withZoom(10.0).withPitch(60));
    test.getCircleLayer()->setVisibility(VisibilityType::Visible);
    test.getCircleLayer()->setCirclePitchAlignment(AlignmentType::Viewport);
    test.getCircleLayer()->setCirclePitchScale(CirclePitchScaleType::Viewport);
    test.run({test.currentTestName()}, 0.05);
    EXPECT_EQ(1, test.map.getRenderedFeatureCount("pt2", test.circleLayerName));
}

TEST(FeatureTracking, NDCBoundFill) {
    FeatureTrackingTest test(CameraOptions().withZoom(10.0));
    test.getFillLayer()->setVisibility(VisibilityType::Visible);
    test.run({test.currentTestName()}, 0.01);

    EXPECT_EQ(1, test.map.getRenderedFeatureCount("poly0", test.fillLayerName));
    test.map.getRenderedFeatures("poly0", test.fillLayerName, std::nullopt, [](const auto&, const auto& info) -> bool {
        EXPECT_GT(info.ndcBound.minX, -1.0);
        EXPECT_LT(info.ndcBound.minX, -0.75);
        EXPECT_GT(info.ndcBound.maxX, 0.0);
        EXPECT_LT(info.ndcBound.maxX, 0.5);
        EXPECT_GT(info.ndcBound.minY, -1.0);
        EXPECT_LT(info.ndcBound.minY, -0.9);
        EXPECT_GT(info.ndcBound.maxY, 0.0);
        EXPECT_LT(info.ndcBound.maxY, 0.5);
        return true;
    });
}

TEST(FeatureTracking, NDCBoundTilt) {
    const mapbox::geojson::feature_collection geom = {
        {Geometry<double>{Point<double>{0.02, 0.25}}, {{"name", "0"}}, "pt0"},
    };

    FeatureTrackingTest test(geom, CameraOptions().withZoom(10.0));
    test.getSymbolLayer()->setVisibility(VisibilityType::Visible);
    test.run({});
    EXPECT_EQ(0, test.map.getRenderedFeatureCount("pt0")); // out of view

    test.map.jumpTo(test.map.getCameraOptions().withPitch(60)); // tilt and the feature appears
    test.run({test.currentTestName()}, 0.01);

    test.map.getRenderedFeatures("pt0", std::nullopt, std::nullopt, [](const auto&, const auto& info) -> bool {
        EXPECT_GT(info.ndcBound.minX, 0.0);
        EXPECT_LT(info.ndcBound.maxX, 0.5);
        EXPECT_GT(info.ndcBound.minY, 0.6);
        EXPECT_LT(info.ndcBound.minY, 0.7);
        EXPECT_GT(info.ndcBound.maxY, 0.9);
        EXPECT_LT(info.ndcBound.maxY, 1.0);
        return true;
    });
}

// Features hidden by `icon-allow-overlap:false` do not appear in the results
TEST(FeatureTracking, Overlap) {
    FeatureTrackingTest test(CameraOptions().withZoom(10.0));
    test.getSymbolLayer()->setVisibility(VisibilityType::Visible);
    test.run({});
    ASSERT_EQ(0, test.map.getRenderedFeatureCount("pt0_overlap"));
    test.getSymbolLayer()->setIconAllowOverlap(true);
    test.getSymbolLayer()->setTextAllowOverlap(true);
    test.run({test.currentTestName()}, 0.01);
    ASSERT_EQ(1, test.map.getRenderedFeatureCount("pt0_overlap"));
}

// Features appear when either icon or text opacity is non-zero (constant)
TEST(FeatureTracking, ZeroOpacityConstant) {
    FeatureTrackingTest test(CameraOptions().withZoom(10.0));
    test.getSymbolLayer()->setVisibility(VisibilityType::Visible);
    test.run({});
    ASSERT_EQ(1, test.map.getRenderedFeatureCount("pt0"));

    test.getSymbolLayer()->setIconOpacity(0.0);
    test.getSymbolLayer()->setTextOpacity(0.0);
    test.run({});
    ASSERT_EQ(0, test.map.getRenderedFeatureCount("pt0"));

    test.getSymbolLayer()->setIconOpacity(0.5);
    test.getSymbolLayer()->setTextOpacity(0.0);
    test.run({});
    ASSERT_EQ(1, test.map.getRenderedFeatureCount("pt0"));

    test.getSymbolLayer()->setIconOpacity(0.0);
    test.getSymbolLayer()->setTextOpacity(0.5);
    test.run({});
    ASSERT_EQ(1, test.map.getRenderedFeatureCount("pt0"));
}

// Features appear when either icon or text opacity is non-zero (zoom expression)
TEST(FeatureTracking, ZeroOpacityExpression) {
    FeatureTrackingTest test({}, CameraOptions().withZoom(10.0));
    test.getSymbolLayer()->setVisibility(VisibilityType::Visible);

    using namespace dsl;
    const auto expr = []() {
        return interpolate(linear(), zoom(), 9, literal(1.0), 10, literal(0.0), 11, literal(1.0));
    };
    test.getSymbolLayer()->setIconOpacity({expr()});
    test.getSymbolLayer()->setTextOpacity({expr()});
    test.run({});
    ASSERT_EQ(0, test.map.getRenderedFeatureCount());
}

bool expectProperty(const PropertyMap& properties, const std::string& name, const mln::Value& value) {
    const auto it = properties.find(name);
    EXPECT_NE(it, properties.end()) << name;
    if (it == properties.end()) {
        return false;
    }
    EXPECT_EQ(value, it->second);
    return true;
}

TEST(FeatureTracking, PropertiesAll) {
    FeatureTrackingTest test(CameraOptions().withZoom(10.0));
    test.getSymbolLayer()->setVisibility(VisibilityType::Visible);
    test.getFillLayer()->setVisibility(VisibilityType::Visible);
    test.run({});

    // Icon and text for the same id are one reported feature, with every source property.
    EXPECT_EQ(1, test.map.getRenderedFeatureCount("pt0", test.symbolLayerName));
    test.map.getRenderedFeatures("pt0", test.symbolLayerName, std::nullopt, [](const auto&, const auto& info) -> bool {
        EXPECT_TRUE(info.properties);
        if (!info.properties) {
            return false;
        }
        expectProperty(*info.properties, "name", std::string("0"));
        expectProperty(*info.properties, "opacity", 0.5);
        return true;
    });

    EXPECT_EQ(1, test.map.getRenderedFeatureCount("poly0", test.fillLayerName));
    test.map.getRenderedFeatures("poly0", test.fillLayerName, std::nullopt, [](const auto&, const auto& info) -> bool {
        EXPECT_TRUE(info.properties);
        if (!info.properties) {
            return false;
        }
        expectProperty(*info.properties, "name", std::string("4"));
        EXPECT_EQ(info.properties->end(), info.properties->find("opacity"));
        return true;
    });
}

TEST(FeatureTracking, PropertiesNamed) {
    FeatureTrackingTest test(CameraOptions().withZoom(10.0), RenderedFeatureProperties::named({"name"}));
    test.getSymbolLayer()->setVisibility(VisibilityType::Visible);
    test.run({});

    EXPECT_EQ(1, test.map.getRenderedFeatureCount("pt0"));
    test.map.getRenderedFeatures("pt0", std::nullopt, std::nullopt, [](const auto&, const auto& info) -> bool {
        EXPECT_TRUE(info.properties);
        if (!info.properties) {
            return false;
        }
        expectProperty(*info.properties, "name", std::string("0"));
        EXPECT_EQ(info.properties->end(), info.properties->find("opacity"));
        return true;
    });
}

TEST(FeatureTracking, PropertiesDisabled) {
    FeatureTrackingTest test(CameraOptions().withZoom(10.0), RenderedFeatureProperties::none());
    test.getSymbolLayer()->setVisibility(VisibilityType::Visible);
    test.run({});

    EXPECT_EQ(1, test.map.getRenderedFeatureCount("pt0"));
    test.map.getRenderedFeatures("pt0", std::nullopt, std::nullopt, [](const auto&, const auto& info) -> bool {
        EXPECT_FALSE(info.properties);
        EXPECT_LT(info.ndcBound.minX, info.ndcBound.maxX);
        EXPECT_LT(info.ndcBound.minY, info.ndcBound.maxY);
        return true;
    });
}

// Symbols appear when either icon or text opacity is non-zero (data-driven)
TEST(FeatureTracking, ZeroOpacityDataDriven) {
    FeatureTrackingTest test(CameraOptions().withZoom(10.0));
    test.getSymbolLayer()->setVisibility(VisibilityType::Visible);

    using namespace dsl;
    test.getSymbolLayer()->setIconOpacity({get(literal("opacity"))});
    test.getSymbolLayer()->setTextOpacity({get(literal("opacity"))});
    test.run({});
    ASSERT_EQ(1, test.map.getRenderedFeatureCount("pt0"));
    ASSERT_EQ(0, test.map.getRenderedFeatureCount("pt1"));
}

namespace {

struct GlobeFeatureTrackingTest : FeatureTrackingTest {
    GlobeFeatureTrackingTest()
        : FeatureTrackingTest(geometry(), CameraOptions().withCenter(LatLng{0, 0}).withZoom(0.0)) {
        auto projection = std::make_unique<style::Projection>();
        projection->setType(ProjectionDefinition("globe"));
        map.getStyle().setProjection(std::move(projection));
        getCircleLayer()->setCircleRadius({4.0f});
    }

    // `near` faces the camera; `far` is inside the Mercator viewport and behind the globe's horizon.
    static mapbox::geojson::feature_collection geometry() {
        return {
            {Geometry<double>{Point<double>{60, 50}}, {{"name", "0"}}, "near"},
            {Geometry<double>{LineString<double>{{55, 45}, {65, 55}}}, {{"name", "1"}}, "nearLine"},
            {Geometry<double>{Polygon<double>{{{55, 45}, {65, 45}, {65, 55}, {55, 55}, {55, 45}}}},
             {{"name", "2"}},
             "nearPolygon"},
            {Geometry<double>{Point<double>{85, 0}}, {{"name", "3"}}, "far"},
            {Geometry<double>{LineString<double>{{83, -3}, {88, 3}}}, {{"name", "4"}}, "farLine"},
            {Geometry<double>{Polygon<double>{{{83, -3}, {88, -3}, {88, 3}, {83, 3}, {83, -3}}}},
             {{"name", "5"}},
             "farPolygon"},
        };
    }

    Point<double> ndc(const LatLng& latLng) {
        const auto pixel = map.pixelForLatLng(latLng);
        const auto size = frontend.getSize();
        return {pixel.x / size.width * 2.0 - 1.0, 1.0 - pixel.y / size.height * 2.0};
    }

    std::optional<gfx::RenderingStats::NDCBound> bound(const std::string& featureID, const std::string& layerID) {
        std::optional<gfx::RenderingStats::NDCBound> result;
        map.getRenderedFeatures(featureID, layerID, std::nullopt, [&](const auto&, const auto& info) -> bool {
            result = info.ndcBound;
            return true;
        });
        return result;
    }

    void expectAround(const std::string& featureID, const std::string& layerID, const LatLng& latLng, double slack) {
        SCOPED_TRACE(featureID + " in " + layerID);
        const auto featureBound = bound(featureID, layerID);
        ASSERT_TRUE(featureBound);
        const auto expected = ndc(latLng);
        EXPECT_LE(featureBound->minX, expected.x);
        EXPECT_GE(featureBound->maxX, expected.x);
        EXPECT_LE(featureBound->minY, expected.y);
        EXPECT_GE(featureBound->maxY, expected.y);
        EXPECT_GT(featureBound->minX, expected.x - slack);
        EXPECT_LT(featureBound->maxX, expected.x + slack);
        EXPECT_GT(featureBound->minY, expected.y - slack);
        EXPECT_LT(featureBound->maxY, expected.y + slack);
    }

    /// The NDC box of the green pixels of a rendered image.
    static std::optional<gfx::RenderingStats::NDCBound> greenBound(const PremultipliedImage& image) {
        std::optional<gfx::RenderingStats::NDCBound> result;
        for (uint32_t y = 0; y < image.size.height; ++y) {
            for (uint32_t x = 0; x < image.size.width; ++x) {
                const auto* pixel = image.data.get() + (static_cast<std::size_t>(y) * image.size.width + x) * 4;
                if (pixel[1] > 100 && pixel[1] > pixel[0] + 50 && pixel[1] > pixel[2] + 50) {
                    const double ndcX = (x + 0.5) / image.size.width * 2.0 - 1.0;
                    const double ndcY = 1.0 - (y + 0.5) / image.size.height * 2.0;
                    if (!result) {
                        result = gfx::RenderingStats::NDCBound{ndcX, ndcX, ndcY, ndcY};
                    }
                    result->minX = std::min(result->minX, ndcX);
                    result->maxX = std::max(result->maxX, ndcX);
                    result->minY = std::min(result->minY, ndcY);
                    result->maxY = std::max(result->maxY, ndcY);
                }
            }
        }
        return result;
    }

    /// The capture is the box of the green pixels the feature was drawn with, to within a pixel on each side.
    void expectCapturedAsDrawn(const std::string& featureID,
                               const std::string& layerID,
                               const PremultipliedImage& image) {
        SCOPED_TRACE(featureID + " in " + layerID);
        const auto rendered = greenBound(image);
        ASSERT_TRUE(rendered);
        const auto captured = bound(featureID, layerID);
        ASSERT_TRUE(captured);
        const double pixel = 2.0 / image.size.width;
        EXPECT_NEAR(rendered->minX, captured->minX, pixel);
        EXPECT_NEAR(rendered->maxX, captured->maxX, pixel);
        EXPECT_NEAR(rendered->minY, captured->minY, pixel);
        EXPECT_NEAR(rendered->maxY, captured->maxY, pixel);
    }
};

} // namespace

// On the globe a feature is where the sphere puts it, which at this zoom is far from its Mercator position.
TEST(FeatureTracking, GlobeNDCBound) {
    GlobeFeatureTrackingTest test;
    test.getFillLayer()->setVisibility(VisibilityType::Visible);
    test.getLineLayer()->setVisibility(VisibilityType::Visible);
    test.getCircleLayer()->setVisibility(VisibilityType::Visible);
    test.getSymbolLayer()->setVisibility(VisibilityType::Visible);
    test.run({});

    const LatLng near{50, 60};
    test.expectAround("nearPolygon", test.fillLayerName, near, 0.15);
    test.expectAround("nearLine", test.lineLayerName, near, 0.15);
    test.expectAround("near", test.circleLayerName, near, 0.1);
    test.expectAround("near", test.symbolLayerName, near, 0.5);
}

TEST(FeatureTracking, GlobeNDCBoundCirclePitchAlignment) {
    GlobeFeatureTrackingTest test;
    test.getCircleLayer()->setVisibility(VisibilityType::Visible);
    test.getCircleLayer()->setCirclePitchAlignment(AlignmentType::Map);
    for (const auto scale : {CirclePitchScaleType::Map, CirclePitchScaleType::Viewport}) {
        test.getCircleLayer()->setCirclePitchScale(scale);
        test.run({});
        test.expectAround("near", test.circleLayerName, LatLng{50, 60}, 0.1);
        EXPECT_EQ(0, test.map.getRenderedFeatureCount("far", test.circleLayerName));
    }
}

// An extrusion rises along the sphere's normal, away from the globe's center on screen.
TEST(FeatureTracking, GlobeNDCBoundFillExtrusion) {
    GlobeFeatureTrackingTest test;
    test.getFillLayer()->setVisibility(VisibilityType::Visible);
    auto extrusionLayer = std::make_unique<FillExtrusionLayer>("extrusion", test.sourceName);
    extrusionLayer->setFillExtrusionHeight({500000.0f});
    test.map.getStyle().addLayer(std::move(extrusionLayer));
    test.run({});

    const auto flat = test.bound("nearPolygon", test.fillLayerName);
    const auto extruded = test.bound("nearPolygon", "extrusion");
    ASSERT_TRUE(flat);
    ASSERT_TRUE(extruded);
    EXPECT_NEAR(extruded->minX, flat->minX, 1e-6);
    EXPECT_NEAR(extruded->minY, flat->minY, 1e-6);
    EXPECT_GT(extruded->maxX, flat->maxX + 0.01);
    EXPECT_GT(extruded->maxY, flat->maxY + 0.01);
}

// A roof that rises above the horizon is drawn at the limb, and is captured where it is drawn.
TEST(FeatureTracking, GlobeFillExtrusionAboveHorizon) {
    GlobeFeatureTrackingTest test;
    auto extrusionLayer = std::make_unique<FillExtrusionLayer>("extrusion", test.sourceName);
    extrusionLayer->setFillExtrusionHeight({500000.0f});
    extrusionLayer->setFillExtrusionColor(Color{0, 1, 0, 1});
    extrusionLayer->setFilter(Filter(dsl::eq(dsl::get("name"), dsl::literal("5"))));
    test.map.getStyle().addLayer(std::move(extrusionLayer));
    test.expectCapturedAsDrawn("farPolygon", "extrusion", test.run({}).image);
}

// While the projection hands over the shaders blend the sphere with Mercator and clip nothing in the first fifth.
TEST(FeatureTracking, GlobeCaptureDuringTransition) {
    GlobeFeatureTrackingTest test;
    auto projection = std::make_unique<style::Projection>();
    projection->setType(ProjectionDefinition("mercator", "vertical-perspective", 0.1));
    test.map.getStyle().setProjection(std::move(projection));
    test.getFillLayer()->setVisibility(VisibilityType::Visible);
    test.getFillLayer()->setFillColor({{0, 1, 0, 1}});
    for (const auto& [featureID, name] : {std::pair{"nearPolygon", "2"}, std::pair{"farPolygon", "5"}}) {
        test.getFillLayer()->setFilter(Filter(dsl::eq(dsl::get("name"), dsl::literal(name))));
        test.expectCapturedAsDrawn(featureID, test.fillLayerName, test.run({}).image);
    }
}

// Close up the visible part of the planet is smaller than the sampling grid of a feature from a low zoom tile.
TEST(FeatureTracking, GlobeCaptureCloseUp) {
    GlobeFeatureTrackingTest test;
    auto options = makeMutable<GeoJSONOptions>();
    options->maxzoom = 0;
    auto source = std::make_unique<GeoJSONSource>("lowZoom", std::move(options));
    source->setGeoJSON(mapbox::geojson::feature{
        Polygon<double>{{{-40, -40}, {40, -40}, {40, 40}, {-40, 40}, {-40, -40}}}, {}, "large"});
    test.map.getStyle().addSource(std::move(source));
    auto fillLayer = std::make_unique<FillLayer>("lowZoomFill", "lowZoom");
    fillLayer->setFillColor({{0, 1, 0, 1}});
    test.map.getStyle().addLayer(std::move(fillLayer));
    test.map.jumpTo(CameraOptions().withZoom(11.0).withPitch(60.0));
    test.expectCapturedAsDrawn("large", "lowZoomFill", test.run({}).image);
}

// What the horizon hides is not rendered, wherever Mercator would have put it.
TEST(FeatureTracking, GlobeOccluded) {
    GlobeFeatureTrackingTest test;
    test.getFillLayer()->setVisibility(VisibilityType::Visible);
    test.getLineLayer()->setVisibility(VisibilityType::Visible);
    test.getCircleLayer()->setVisibility(VisibilityType::Visible);
    test.getSymbolLayer()->setVisibility(VisibilityType::Visible);
    test.run({});

    EXPECT_EQ(0, test.map.getRenderedFeatureCount("farPolygon", test.fillLayerName));
    EXPECT_EQ(0, test.map.getRenderedFeatureCount("farLine", test.lineLayerName));
    EXPECT_EQ(0, test.map.getRenderedFeatureCount("far", test.circleLayerName));
    EXPECT_EQ(0, test.map.getRenderedFeatureCount("far", test.symbolLayerName));
    EXPECT_EQ(1, test.map.getRenderedFeatureCount("nearPolygon", test.fillLayerName));
}
