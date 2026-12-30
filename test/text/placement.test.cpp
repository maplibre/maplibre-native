#include <mln/test/util.hpp>

#include <mln/renderer/buckets/symbol_bucket.hpp>
#include <mln/renderer/render_tile.hpp>
#include <mln/renderer/tile_render_data.hpp>
#include <mln/renderer/update_parameters.hpp>
#include <mln/text/placement.hpp>
#include <mln/tile/tile.hpp>

using namespace mln;

namespace {

class PlacementTile : public Tile {
public:
    PlacementTile()
        : Tile(Kind::Geometry, OverscaledTileID(0, 0, 0), "source") {}
    void cancel() override {}
    bool layerPropertiesUpdated(const Immutable<style::LayerProperties>&) override { return false; }
    std::unique_ptr<TileRenderData> createRenderData() override { return nullptr; }
};

class TestPlacement : public Placement {
public:
    explicit TestPlacement(std::shared_ptr<const UpdateParameters> parameters,
                           Immutable<Placement> previous = makeMutable<Placement>())
        : Placement(std::move(parameters), std::move(previous)) {}
    using Placement::commit;
    const JointOpacityState& opacity(const SymbolInstance& symbol) const {
        return opacities.at(symbol.getCrossTileID());
    }
};

SymbolInstance makeIcon(float x, uint32_t id) {
    const ShapedTextOrientations shaping{};
    const style::SymbolLayoutProperties::Evaluated layout;
    const style::Image::Impl image("icon", PremultipliedImage({16, 16}), 1);
    const auto icon = PositionedIcon::shapeIcon(
        ImagePosition({0, 0, 18, 18}, image), {0, 0}, style::SymbolAnchorType::Center);
    const IndexedSubfeature feature(id, "", "symbols", id);
    Anchor anchor(x, 4096, 0, 0);
    auto shared = std::make_shared<SymbolInstanceSharedData>(GeometryCoordinates{},
                                                             shaping,
                                                             icon,
                                                             std::nullopt,
                                                             layout,
                                                             style::SymbolPlacementType::Point,
                                                             std::array<float, 2>{0, 0},
                                                             ImageMap{},
                                                             0,
                                                             SymbolContent::IconRGBA,
                                                             false,
                                                             false);
    SymbolInstance symbol(anchor,
                          std::move(shared),
                          shaping,
                          icon,
                          std::nullopt,
                          1,
                          0,
                          style::SymbolPlacementType::Point,
                          {0, 0},
                          1,
                          {},
                          {0, 0},
                          feature,
                          id,
                          id,
                          u"icon",
                          1,
                          0,
                          0,
                          std::nullopt,
                          false,
                          SymbolContent::IconRGBA);
    symbol.setCrossTileID(id);
    symbol.refPlacedIconIndex() = id - 1;
    return symbol;
}

std::shared_ptr<const UpdateParameters> placementParameters(const TransformState& state) {
    return std::make_shared<UpdateParameters>(
        UpdateParameters{.styleLoaded = true,
                         .mode = MapMode::Continuous,
                         .pixelRatio = 1,
                         .debugOptions = MapDebugOptions::NoDebug,
                         .timePoint = TimePoint{},
                         .transformState = state,
                         .glyphURL = {},
                         .fontFaces = {},
                         .spriteLoaded = true,
                         .transitionOptions = {},
                         .light = style::Light().impl,
                         .images = makeMutable<std::vector<Immutable<style::Image::Impl>>>(),
                         .sources = makeMutable<std::vector<Immutable<style::Source::Impl>>>(),
                         .layers = makeMutable<std::vector<Immutable<style::Layer::Impl>>>(),
                         .globalState = {},
                         .annotationManager = {},
                         .fileSource = {},
                         .prefetchZoomDelta = 0,
                         .stillImageRequest = false,
                         .crossSourceCollisions = true});
}

void checkReloadedBucket(std::vector<SortKeyRange> ranges) {
    TransformState state;
    state.setSize({512, 512});
    state.setLatLngZoom({0, 0}, 0);
    PlacementTile tile;
    RenderTile renderTile(tile.id.toUnwrapped(), tile);
    state.matrixFor(renderTile.matrix, renderTile.id);
    matrix::multiply(renderTile.matrix, state.getProjectionMatrix(), renderTile.matrix);

    auto layout = makeMutable<style::SymbolLayoutProperties::PossiblyEvaluated>();
    layout->get<style::SymbolPlacement>() = style::SymbolPlacementType::Point;
    layout->get<style::IconAllowOverlap>() = true;

    std::vector<SymbolInstance> symbols;
    symbols.push_back(makeIcon(3500, 1));
    symbols.push_back(makeIcon(4500, 2));
    SymbolBucket bucket{std::move(layout),
                        {},
                        16.0f,
                        1.0f,
                        0,
                        false,
                        false,
                        "symbols",
                        std::move(symbols),
                        std::move(ranges),
                        1.0f,
                        false,
                        {},
                        false};
    for (const auto& symbol : bucket.symbolInstances) {
        bucket.icon.placedSymbols.emplace_back(symbol.getAnchor().point,
                                               0,
                                               1,
                                               1,
                                               std::array<float, 2>{0, 0},
                                               WritingModeType::None,
                                               GeometryCoordinates{},
                                               std::vector<float>{},
                                               std::nullopt);
    }
    bucket.justReloaded = true;

    const auto place = [&](TestPlacement& placement, bool reloading) {
        std::set<uint32_t> seen;
        if (bucket.sortKeyRanges.empty()) {
            bucket.place(placement, {bucket, renderTile, nullptr, "source", std::nullopt}, seen);
        } else {
            for (const auto& range : bucket.sortKeyRanges) {
                bucket.place(placement, {bucket, renderTile, nullptr, "source", range}, seen);
                if (range.end < bucket.symbolInstances.size()) {
                    EXPECT_EQ(bucket.justReloaded, reloading);
                }
            }
        }
        placement.commit();
    };

    auto reloaded = makeMutable<TestPlacement>(placementParameters(state));
    place(*reloaded, true);
    for (const auto& symbol : bucket.symbolInstances) {
        ASSERT_NE(reloaded->getSymbolPlacement(symbol), nullptr);
        EXPECT_TRUE(reloaded->getSymbolPlacement(symbol)->icon);
        EXPECT_TRUE(reloaded->getSymbolPlacement(symbol)->skipFade);
        EXPECT_EQ(reloaded->opacity(symbol).icon.opacity, 1.0f);
    }
    EXPECT_FALSE(bucket.justReloaded);

    TestPlacement repeated(placementParameters(state), std::move(reloaded));
    place(repeated, false);
    for (const auto& symbol : bucket.symbolInstances) {
        ASSERT_NE(repeated.getSymbolPlacement(symbol), nullptr);
        EXPECT_TRUE(repeated.getSymbolPlacement(symbol)->icon);
        EXPECT_FALSE(repeated.getSymbolPlacement(symbol)->skipFade);
        EXPECT_EQ(repeated.opacity(symbol).icon.opacity, 1.0f);
    }

    // The reloaded state is consumed. With a fresh previous placement, an
    // on-screen icon in an ordinary bucket must fade in rather than skip it.
    TestPlacement ordinary(placementParameters(state));
    place(ordinary, false);
    for (const auto& symbol : bucket.symbolInstances) {
        ASSERT_NE(ordinary.getSymbolPlacement(symbol), nullptr);
        EXPECT_TRUE(ordinary.getSymbolPlacement(symbol)->icon);
        EXPECT_FALSE(ordinary.getSymbolPlacement(symbol)->skipFade);
        EXPECT_EQ(ordinary.opacity(symbol).icon.opacity, 0.0f);
    }
}

} // namespace

TEST(Placement, ReloadedBucketMultipleSortKeys) {
    checkReloadedBucket({{1, 0, 1}, {2, 1, 2}});
}

TEST(Placement, ReloadedBucketSingleSortKey) {
    checkReloadedBucket({{1, 0, 2}});
}

TEST(Placement, ReloadedBucketWithoutSortKey) {
    checkReloadedBucket({});
}
