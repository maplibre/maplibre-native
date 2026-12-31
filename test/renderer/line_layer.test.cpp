#include <mln/test/util.hpp>
#include <mln/test/stub_file_source.hpp>
#include <mln/test/map_adapter.hpp>

#include <mln/gfx/headless_frontend.hpp>
#include <mln/map/camera.hpp>
#include <mln/map/map_options.hpp>
#include <mln/style/layers/line_layer.hpp>
#include <mln/style/style.hpp>
#include <mln/util/run_loop.hpp>

using namespace mln;

namespace {

struct Fixture {
    util::RunLoop loop;
    HeadlessFrontend frontend{{256, 256}, 1};
    MapAdapter map;

    explicit Fixture(const std::string& linePaint)
        : map(frontend,
              MapObserver::nullObserver(),
              std::make_shared<StubFileSource>(ResourceOptions::Default(), ClientOptions()),
              MapOptions().withMapMode(MapMode::Static).withSize(frontend.getSize())) {
        map.getStyle().loadJSON(R"STYLE({
          "version": 8,
          "sources": {
            "lines": {
              "type": "geojson",
              "data": {
                "type": "MultiLineString",
                "coordinates": [[[-20, -20], [20, 20]], [[20, -20], [-20, 20]], [[-20, 0], [20, 0]]]
              }
            }
          },
          "layers": [{"id": "lines", "type": "line", "source": "lines", "paint": {"line-width": 8)STYLE" +
                                linePaint + "}}]}");
        map.jumpTo(CameraOptions().withCenter(LatLng{0, 0}).withZoom(1.0));
    }

    style::LineLayer& layer() { return static_cast<style::LineLayer&>(*map.getStyle().getLayer("lines")); }

    struct Frame {
        int drawCalls;
        int frameBuffers;
    };

    // Renders until the layer is ready, then returns what one more frame draws
    Frame frame() {
        (void)frontend.render(map);
        const auto before = frontend.render(map).stats;
        const auto after = frontend.render(map).stats;
        return {.drawCalls = after.totalDrawCalls - before.totalDrawCalls, .frameBuffers = after.numFrameBuffers};
    }
};

} // namespace

// At 1, a layer draws exactly as it does without the property: no offscreen target and no extra draw call.
TEST(LineLayer, LayerOpacityOfOneAddsNoPass) {
    const auto without = Fixture("").frame();
    ASSERT_GT(without.drawCalls, 0);

    const auto atOne = Fixture(R"(, "line-layer-opacity": 1)").frame();
    EXPECT_EQ(without.drawCalls, atOne.drawCalls);
    EXPECT_EQ(without.frameBuffers, atOne.frameBuffers);
}

TEST(LineLayer, LayerOpacityBelowOneDrawsThroughOneTarget) {
    const auto without = Fixture("").frame();
    const auto below = Fixture(R"(, "line-layer-opacity": 0.5)").frame();
    EXPECT_EQ(without.frameBuffers + 1, below.frameBuffers);
    EXPECT_GT(below.drawCalls, without.drawCalls);
}

TEST(LineLayer, LayerOpacityOfZeroDrawsNothing) {
    const auto hidden = Fixture(R"(, "line-opacity": 0)").frame();
    const auto atZero = Fixture(R"(, "line-layer-opacity": 0)").frame();
    EXPECT_EQ(0, atZero.drawCalls);
    EXPECT_EQ(hidden.drawCalls, atZero.drawCalls);
    EXPECT_EQ(hidden.frameBuffers, atZero.frameBuffers);
}

// Going back to 1 at runtime releases the target and its extra draw calls.
TEST(LineLayer, LayerOpacityBackToOneRemovesTheTarget) {
    Fixture fixture("");
    const auto initial = fixture.frame();

    fixture.layer().setLineLayerOpacity(0.5f);
    EXPECT_EQ(initial.frameBuffers + 1, fixture.frame().frameBuffers);

    fixture.layer().setLineLayerOpacity(1.0f);
    const auto restored = fixture.frame();
    EXPECT_EQ(initial.drawCalls, restored.drawCalls);
    EXPECT_EQ(initial.frameBuffers, restored.frameBuffers);
}

// A layer that is hidden, or out of its zoom range, does not keep its target.
TEST(LineLayer, LayerOpacityTargetIsReleasedWhileHidden) {
    const auto without = Fixture("").frame();

    Fixture fixture(R"(, "line-layer-opacity": 0.5)");
    const auto shown = fixture.frame();
    ASSERT_EQ(without.frameBuffers + 1, shown.frameBuffers);

    fixture.layer().setVisibility(style::VisibilityType::None);
    EXPECT_EQ(without.frameBuffers, fixture.frame().frameBuffers);

    fixture.layer().setVisibility(style::VisibilityType::Visible);
    fixture.layer().setMinZoom(10.0f);
    EXPECT_EQ(without.frameBuffers, fixture.frame().frameBuffers);

    fixture.layer().setMinZoom(0.0f);
    const auto restored = fixture.frame();
    EXPECT_EQ(shown.drawCalls, restored.drawCalls);
    EXPECT_EQ(shown.frameBuffers, restored.frameBuffers);
}
