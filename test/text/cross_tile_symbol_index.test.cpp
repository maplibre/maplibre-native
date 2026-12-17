#include <mln/map/camera.hpp>
#include <mln/map/transform.hpp>
#include <mln/map/transform_state.hpp>
#include <mln/renderer/buckets/symbol_bucket.hpp>
#include <mln/renderer/render_tile.hpp>
#include <mln/renderer/tile_render_data.hpp>
#include <mln/tile/tile.hpp>
#include <mln/style/variable_anchor_offset_collection.hpp>
#include <mln/test/util.hpp>
#include <mln/text/cross_tile_symbol_index.hpp>

using namespace mln;

SymbolInstance makeSymbolInstance(float x, float y, std::u16string key, float heightOffset = 0.0f) {
    GeometryCoordinates line;
    ImageMap imageMap;
    const ShapedTextOrientations shaping{};
    style::SymbolLayoutProperties::Evaluated layout_;
    IndexedSubfeature subfeature(0, {}, {}, 0);
    Anchor anchor(x, y, 0, 0);
    std::array<float, 2> textOffset{{0.0f, 0.0f}};
    std::array<float, 2> iconOffset{{0.0f, 0.0f}};
    std::array<float, 2> variableTextOffset{{0.0f, 0.0f}};
    std::vector<AnchorOffsetPair> anchorOffsets = {{style::SymbolAnchorType::Left, variableTextOffset}};
    VariableAnchorOffsetCollection variableAnchorOffsetCollection(std::move(anchorOffsets));
    style::SymbolPlacementType placementType = style::SymbolPlacementType::Point;

    auto sharedData = std::make_shared<SymbolInstanceSharedData>(std::move(line),
                                                                 shaping,
                                                                 std::nullopt,
                                                                 std::nullopt,
                                                                 layout_,
                                                                 placementType,
                                                                 textOffset,
                                                                 imageMap,
                                                                 0.0f,
                                                                 SymbolContent::IconSDF,
                                                                 false,
                                                                 false);
    return SymbolInstance(anchor,
                          std::move(sharedData),
                          shaping,
                          std::nullopt,
                          std::nullopt,
                          0,
                          0,
                          placementType,
                          textOffset,
                          0,
                          0,
                          iconOffset,
                          subfeature,
                          0,
                          0,
                          key,
                          0.0f,
                          0.0f,
                          0.0f,
                          variableAnchorOffsetCollection,
                          false,
                          SymbolContent::None,
                          heightOffset);
}

TEST(CrossTileSymbolLayerIndex, addBucket) {
    uint32_t maxCrossTileID = 0;
    uint32_t maxBucketInstanceId = 0;
    CrossTileSymbolLayerIndex index(maxCrossTileID);

    Immutable<style::SymbolLayoutProperties::PossiblyEvaluated> layout =
        makeMutable<style::SymbolLayoutProperties::PossiblyEvaluated>();
    bool iconsNeedLinear = false;
    bool sortFeaturesByY = false;
    std::string bucketLeaderID = "test";

    OverscaledTileID mainID(6, 0, 6, 8, 8);
    std::vector<SymbolInstance> mainInstances;
    std::vector<SortKeyRange> mainRanges;
    mainInstances.push_back(makeSymbolInstance(1000, 1000, u"Detroit"));
    mainInstances.push_back(makeSymbolInstance(2000, 2000, u"Toronto"));
    SymbolBucket mainBucket{layout,
                            {},
                            16.0f,
                            1.0f,
                            0,
                            iconsNeedLinear,
                            sortFeaturesByY,
                            bucketLeaderID,
                            std::move(mainInstances),
                            std::move(mainRanges),
                            1.0f,
                            false,
                            {},
                            false /*iconsInText*/};
    mainBucket.bucketInstanceId = ++maxBucketInstanceId;
    index.addBucket(mainID, mat4{}, mainBucket);

    // Assigned new IDs
    ASSERT_EQ(mainBucket.symbolInstances.at(0).getCrossTileID(), 1u);
    ASSERT_EQ(mainBucket.symbolInstances.at(1).getCrossTileID(), 2u);

    OverscaledTileID childID(7, 0, 7, 16, 16);
    std::vector<SymbolInstance> childInstances;
    std::vector<SortKeyRange> childRanges;
    childInstances.push_back(makeSymbolInstance(2000, 2000, u"Detroit"));
    childInstances.push_back(makeSymbolInstance(2000, 2000, u"Windsor"));
    childInstances.push_back(makeSymbolInstance(3000, 3000, u"Toronto"));
    childInstances.push_back(makeSymbolInstance(4001, 4001, u"Toronto"));
    SymbolBucket childBucket{layout,
                             {},
                             16.0f,
                             1.0f,
                             0,
                             iconsNeedLinear,
                             sortFeaturesByY,
                             bucketLeaderID,
                             std::move(childInstances),
                             std::move(childRanges),
                             1.0f,
                             false,
                             {},
                             false /*iconsInText*/};
    childBucket.bucketInstanceId = ++maxBucketInstanceId;
    index.addBucket(childID, mat4{}, childBucket);

    // matched parent tile
    ASSERT_EQ(childBucket.symbolInstances.at(0).getCrossTileID(), 1u);
    // does not match because of different key
    ASSERT_EQ(childBucket.symbolInstances.at(1).getCrossTileID(), 3u);
    // does not match because of different location
    ASSERT_EQ(childBucket.symbolInstances.at(2).getCrossTileID(), 4u);
    // matches with a slightly different location
    ASSERT_EQ(childBucket.symbolInstances.at(3).getCrossTileID(), 2u);

    OverscaledTileID parentID(5, 0, 5, 4, 4);
    std::vector<SymbolInstance> parentInstances;
    std::vector<SortKeyRange> parentRanges;
    parentInstances.push_back(makeSymbolInstance(500, 500, u"Detroit"));
    SymbolBucket parentBucket{layout,
                              {},
                              16.0f,
                              1.0f,
                              0,
                              iconsNeedLinear,
                              sortFeaturesByY,
                              bucketLeaderID,
                              std::move(parentInstances),
                              std::move(parentRanges),
                              1.0f,
                              false,
                              {},
                              false /*iconsInText*/};
    parentBucket.bucketInstanceId = ++maxBucketInstanceId;
    index.addBucket(parentID, mat4{}, parentBucket);

    // matched child tile
    ASSERT_EQ(parentBucket.symbolInstances.at(0).getCrossTileID(), 1u);

    std::unordered_set<uint32_t> currentIDs;
    currentIDs.insert(mainBucket.bucketInstanceId);
    index.removeStaleBuckets(currentIDs);

    // grandchild
    OverscaledTileID grandchildID(8, 0, 8, 32, 32);
    std::vector<SymbolInstance> grandchildInstances;
    std::vector<SortKeyRange> grandchildRanges;
    grandchildInstances.push_back(makeSymbolInstance(4000, 4000, u"Detroit"));
    grandchildInstances.push_back(makeSymbolInstance(4000, 4000, u"Windsor"));
    SymbolBucket grandchildBucket{layout,
                                  {},
                                  16.0f,
                                  1.0f,
                                  0,
                                  iconsNeedLinear,
                                  sortFeaturesByY,
                                  bucketLeaderID,
                                  std::move(grandchildInstances),
                                  std::move(grandchildRanges),
                                  1.0f,
                                  false,
                                  {},
                                  false /*iconsInText*/};
    grandchildBucket.bucketInstanceId = ++maxBucketInstanceId;
    index.addBucket(grandchildID, mat4{}, grandchildBucket);

    // Matches the symbol in `mainBucket`
    ASSERT_EQ(grandchildBucket.symbolInstances.at(0).getCrossTileID(), 1u);
    // Does not match the previous value for Windsor because that tile was removed
    ASSERT_EQ(grandchildBucket.symbolInstances.at(1).getCrossTileID(), 5u);
}

TEST(CrossTileSymbolLayerIndex, resetIDs) {
    uint32_t maxCrossTileID = 0;
    uint32_t maxBucketInstanceId = 0;
    CrossTileSymbolLayerIndex index(maxCrossTileID);

    Immutable<style::SymbolLayoutProperties::PossiblyEvaluated> layout =
        makeMutable<style::SymbolLayoutProperties::PossiblyEvaluated>();
    bool iconsNeedLinear = false;
    bool sortFeaturesByY = false;
    std::string bucketLeaderID = "test";

    OverscaledTileID mainID(6, 0, 6, 8, 8);
    std::vector<SymbolInstance> mainInstances;
    std::vector<SortKeyRange> mainRanges;
    mainInstances.push_back(makeSymbolInstance(1000, 1000, u"Detroit"));
    SymbolBucket mainBucket{layout,
                            {},
                            16.0f,
                            1.0f,
                            0,
                            iconsNeedLinear,
                            sortFeaturesByY,
                            bucketLeaderID,
                            std::move(mainInstances),
                            std::move(mainRanges),
                            1.0f,
                            false,
                            {},
                            false /*iconsInText*/};
    mainBucket.bucketInstanceId = ++maxBucketInstanceId;

    OverscaledTileID childID(7, 0, 7, 16, 16);
    std::vector<SymbolInstance> childInstances;
    std::vector<SortKeyRange> childRanges;
    childInstances.push_back(makeSymbolInstance(2000, 2000, u"Detroit"));
    SymbolBucket childBucket{layout,
                             {},
                             16.0f,
                             1.0f,
                             0,
                             iconsNeedLinear,
                             sortFeaturesByY,
                             bucketLeaderID,
                             std::move(childInstances),
                             std::move(childRanges),
                             1.0f,
                             false,
                             {},
                             false /*iconsInText*/};
    childBucket.bucketInstanceId = ++maxBucketInstanceId;

    // assigns a new id
    index.addBucket(mainID, mat4{}, mainBucket);
    ASSERT_EQ(mainBucket.symbolInstances.at(0).getCrossTileID(), 1u);

    // removes the tile
    std::unordered_set<uint32_t> currentIDs;
    index.removeStaleBuckets(currentIDs);

    // assigns a new id
    index.addBucket(childID, mat4{}, childBucket);
    ASSERT_EQ(childBucket.symbolInstances.at(0).getCrossTileID(), 2u);

    // overwrites the old id to match the already-added tile
    index.addBucket(mainID, mat4{}, mainBucket);
    ASSERT_EQ(mainBucket.symbolInstances.at(0).getCrossTileID(), 2u);
}

TEST(CrossTileSymbolLayerIndex, noDuplicatesWithinZoomLevel) {
    uint32_t maxCrossTileID = 0;
    uint32_t maxBucketInstanceId = 0;
    CrossTileSymbolLayerIndex index(maxCrossTileID);

    Immutable<style::SymbolLayoutProperties::PossiblyEvaluated> layout =
        makeMutable<style::SymbolLayoutProperties::PossiblyEvaluated>();
    bool iconsNeedLinear = false;
    bool sortFeaturesByY = false;
    std::string bucketLeaderID = "test";

    OverscaledTileID mainID(6, 0, 6, 8, 8);
    std::vector<SymbolInstance> mainInstances;
    std::vector<SortKeyRange> mainRanges;
    mainInstances.push_back(makeSymbolInstance(1000, 1000, u"")); // A
    mainInstances.push_back(makeSymbolInstance(1000, 1000, u"")); // B
    SymbolBucket mainBucket{layout,
                            {},
                            16.0f,
                            1.0f,
                            0,
                            iconsNeedLinear,
                            sortFeaturesByY,
                            bucketLeaderID,
                            std::move(mainInstances),
                            std::move(mainRanges),
                            1.0f,
                            false,
                            {},
                            false /*iconsInText*/};
    mainBucket.bucketInstanceId = ++maxBucketInstanceId;

    OverscaledTileID childID(7, 0, 7, 16, 16);
    std::vector<SymbolInstance> childInstances;
    std::vector<SortKeyRange> childRanges;
    childInstances.push_back(makeSymbolInstance(2000, 2000, u"")); // A'
    childInstances.push_back(makeSymbolInstance(2000, 2000, u"")); // B'
    childInstances.push_back(makeSymbolInstance(2000, 2000, u"")); // C'
    SymbolBucket childBucket{layout,
                             {},
                             16.0f,
                             1.0f,
                             0,
                             iconsNeedLinear,
                             sortFeaturesByY,
                             bucketLeaderID,
                             std::move(childInstances),
                             std::move(childRanges),
                             1.0f,
                             false,
                             {},
                             false /*iconsInText*/};
    childBucket.bucketInstanceId = ++maxBucketInstanceId;

    // assigns new ids
    index.addBucket(mainID, mat4{}, mainBucket);
    ASSERT_EQ(mainBucket.symbolInstances.at(0).getCrossTileID(), 1u);
    ASSERT_EQ(mainBucket.symbolInstances.at(1).getCrossTileID(), 2u);

    // copies parent ids without duplicate ids in this tile
    index.addBucket(childID, mat4{}, childBucket);
    ASSERT_EQ(childBucket.symbolInstances.at(0).getCrossTileID(),
              1u); // A' copies from A
    ASSERT_EQ(childBucket.symbolInstances.at(1).getCrossTileID(),
              2u); // B' copies from B
    ASSERT_EQ(childBucket.symbolInstances.at(2).getCrossTileID(),
              3u); // C' gets new ID
}

TEST(CrossTileSymbolLayerIndex, bucketReplacement) {
    uint32_t maxCrossTileID = 0;
    uint32_t maxBucketInstanceId = 0;
    CrossTileSymbolLayerIndex index(maxCrossTileID);

    Immutable<style::SymbolLayoutProperties::PossiblyEvaluated> layout =
        makeMutable<style::SymbolLayoutProperties::PossiblyEvaluated>();
    bool iconsNeedLinear = false;
    bool sortFeaturesByY = false;
    std::string bucketLeaderID = "test";

    OverscaledTileID tileID(6, 0, 6, 8, 8);
    std::vector<SymbolInstance> firstInstances;
    std::vector<SortKeyRange> firstRanges;
    firstInstances.push_back(makeSymbolInstance(1000, 1000, u"")); // A
    firstInstances.push_back(makeSymbolInstance(1000, 1000, u"")); // B
    SymbolBucket firstBucket{layout,
                             {},
                             16.0f,
                             1.0f,
                             0,
                             iconsNeedLinear,
                             sortFeaturesByY,
                             bucketLeaderID,
                             std::move(firstInstances),
                             std::move(firstRanges),
                             1.0f,
                             false,
                             {},
                             false /*iconsInText*/};
    firstBucket.bucketInstanceId = ++maxBucketInstanceId;

    std::vector<SymbolInstance> secondInstances;
    std::vector<SortKeyRange> secondRanges;
    secondInstances.push_back(makeSymbolInstance(1000, 1000, u"")); // A'
    secondInstances.push_back(makeSymbolInstance(1000, 1000, u"")); // B'
    secondInstances.push_back(makeSymbolInstance(1000, 1000, u"")); // C'
    SymbolBucket secondBucket{layout,
                              {},
                              16.0f,
                              1.0f,
                              0,
                              iconsNeedLinear,
                              sortFeaturesByY,
                              bucketLeaderID,
                              std::move(secondInstances),
                              std::move(secondRanges),
                              1.0f,
                              false,
                              {},
                              false /*iconsInText*/};
    secondBucket.bucketInstanceId = ++maxBucketInstanceId;

    // assigns new ids
    index.addBucket(tileID, mat4{}, firstBucket);
    ASSERT_EQ(firstBucket.symbolInstances.at(0).getCrossTileID(), 1u);
    ASSERT_EQ(firstBucket.symbolInstances.at(1).getCrossTileID(), 2u);

    // copies parent ids without duplicate ids in this tile
    index.addBucket(tileID, mat4{}, secondBucket);
    ASSERT_EQ(secondBucket.symbolInstances.at(0).getCrossTileID(),
              1u); // A' copies from A
    ASSERT_EQ(secondBucket.symbolInstances.at(1).getCrossTileID(),
              2u); // B' copies from B
    ASSERT_EQ(secondBucket.symbolInstances.at(2).getCrossTileID(),
              3u); // C' gets new ID
}

namespace {

void populatePosMatrix(mat4& posMatrix, const OverscaledTileID& tileId, double lat, double lon, double zoom) {
    TransformState transformState;
    transformState.setSize({512, 512});
    transformState.setLatLngZoom(LatLng(lat, lon), zoom);
    transformState.matrixFor(posMatrix, tileId.toUnwrapped());
    matrix::multiply(posMatrix, transformState.getProjectionMatrix(), posMatrix);
}

} // namespace

TEST(CrossTileSymbolLayerIndex, offscreenSymbols) {
    uint32_t maxCrossTileID = 0;
    CrossTileSymbolLayerIndex index(maxCrossTileID);

    Immutable<style::SymbolLayoutProperties::PossiblyEvaluated> layout =
        makeMutable<style::SymbolLayoutProperties::PossiblyEvaluated>();
    bool iconsNeedLinear = false;
    bool sortFeaturesByY = false;
    std::string bucketLeaderID = "test";

    OverscaledTileID tileId(7, 0, 6, 18, 24);
    std::vector<SymbolInstance> mainInstances;
    mainInstances.push_back(makeSymbolInstance(1000, 1000, u"Washington"));
    mainInstances.push_back(makeSymbolInstance(2000, 2000, u"Richmond"));
    std::vector<SortKeyRange> mainRanges;
    SymbolBucket symbolBucket{layout,
                              {},
                              16.0f,
                              1.0f,
                              0,
                              iconsNeedLinear,
                              sortFeaturesByY,
                              bucketLeaderID,
                              std::move(mainInstances),
                              std::move(mainRanges),
                              1.0f,
                              false,
                              {},
                              false /*iconsInText*/};
    mat4 posMatrix;
    populatePosMatrix(posMatrix, tileId, 60.0, 25.0, 7.0);
    index.addBucket(tileId, posMatrix, symbolBucket);

    EXPECT_EQ(symbolBucket.symbolInstances.at(0).getCrossTileID(), SymbolInstance::invalidCrossTileID);
    EXPECT_EQ(symbolBucket.symbolInstances.at(1).getCrossTileID(), SymbolInstance::invalidCrossTileID);

    populatePosMatrix(posMatrix, tileId, 39.0, -76.0, 7.0);
    index.addBucket(tileId, posMatrix, symbolBucket);

    EXPECT_EQ(symbolBucket.symbolInstances.at(0).getCrossTileID(), 1u);
    EXPECT_EQ(symbolBucket.symbolInstances.at(1).getCrossTileID(), 2u);
}

// A label on a summit near the bottom of a tilted view over terrain, in an overscaled tile. The
// viewport test projected its anchor at sea level: under ground 1268 m high (exaggerated) that
// point lies far below the bottom of the screen, so the label lost its cross-tile ID and vanished
// in a single frame while it was drawn on screen. Javorový vrch above Liberec, on a 402x874 view.
TEST(CrossTileSymbolLayerIndex, offscreenSymbolsOnTerrain) {
    Transform transform;
    transform.resize({402, 874});
    transform.jumpTo(CameraOptions()
                         .withCenter(LatLng{50.808806, 15.098764})
                         .withZoom(15.393)
                         .withPitch(60.0)
                         .withCenterAltitude(1213.7));
    const TransformState& state = transform.getState();

    const OverscaledTileID tileId(15, 0, 14, 8879, 5499);
    mat4 projMatrix;
    state.getProjMatrix(projMatrix);
    mat4 posMatrix;
    state.matrixFor(posMatrix, tileId.toUnwrapped());
    matrix::multiply(posMatrix, projMatrix, posMatrix);

    const auto makeBucket = [] {
        std::vector<SymbolInstance> instances;
        instances.push_back(makeSymbolInstance(1322, 538, u"Javorový vrch"));
        return SymbolBucket{makeMutable<style::SymbolLayoutProperties::PossiblyEvaluated>(),
                            {},
                            16.0f,
                            1.0f,
                            0,
                            false,
                            false,
                            "test",
                            std::move(instances),
                            {},
                            1.0f,
                            false,
                            {},
                            false /*iconsInText*/};
    };
    const SymbolElevationFn summit = [](const Point<float>&) {
        return 1268.0f;
    };

    uint32_t maxCrossTileID = 0;
    CrossTileSymbolLayerIndex seaLevelIndex(maxCrossTileID);
    auto seaLevel = makeBucket();
    seaLevelIndex.addBucket(tileId, posMatrix, seaLevel);
    EXPECT_EQ(seaLevel.symbolInstances.at(0).getCrossTileID(), SymbolInstance::invalidCrossTileID)
        << "at sea level the anchor projects off screen";

    CrossTileSymbolLayerIndex terrainIndex(maxCrossTileID);
    auto onTerrain = makeBucket();
    terrainIndex.addBucket(tileId, posMatrix, onTerrain, &summit);
    EXPECT_NE(onTerrain.symbolInstances.at(0).getCrossTileID(), SymbolInstance::invalidCrossTileID)
        << "on the terrain the label is on screen and keeps an ID";
}

namespace {

class StubTile final : public Tile {
public:
    explicit StubTile(const OverscaledTileID& id_)
        : Tile(Kind::Geometry, id_, "source") {}
    std::unique_ptr<TileRenderData> createRenderData() override { return nullptr; }
    void cancel() override {}
    bool layerPropertiesUpdated(const Immutable<style::LayerProperties>&) override { return false; }
};

} // namespace

// The view of offscreenSymbolsOnTerrain, with a `symbol-height-offset` that equals the summit height.
// `symbol-height-anchor: ground` adds the offset to the terrain under the label, `absolute` measures it
// from sea level and ignores the terrain.
TEST(CrossTileSymbolLayerIndex, symbolHeightAnchorOnTerrain) {
    Transform transform;
    transform.resize({402, 874});
    transform.jumpTo(CameraOptions()
                         .withCenter(LatLng{50.808806, 15.098764})
                         .withZoom(15.393)
                         .withPitch(60.0)
                         .withCenterAltitude(1213.7));
    const TransformState& state = transform.getState();

    const OverscaledTileID tileId(15, 0, 14, 8879, 5499);
    StubTile tile(tileId);
    RenderTile renderTile(tileId.toUnwrapped(), tile);
    mat4 projMatrix;
    state.getProjMatrix(projMatrix);
    state.matrixFor(renderTile.matrix, tileId.toUnwrapped());
    matrix::multiply(renderTile.matrix, projMatrix, renderTile.matrix);

    // Whether each label keeps a cross-tile ID, i.e. is within the view, over ground `groundHeight` m high. The
    // labels are at the same place and differ in their `symbol-height-offset`.
    const auto labelsInView =
        [&](std::vector<float> heightOffsets, style::SymbolHeightAnchorType anchor, std::optional<float> groundHeight) {
            const SymbolElevationFn ground = [&](const Point<float>&) {
                return groundHeight.value_or(0.0f);
            };
            auto layout = makeMutable<style::SymbolLayoutProperties::PossiblyEvaluated>();
            layout->get<style::SymbolHeightAnchor>() = anchor;
            std::vector<SymbolInstance> instances;
            for (const float heightOffset : heightOffsets) {
                instances.push_back(makeSymbolInstance(1322, 538, u"Javorový vrch", heightOffset));
            }
            SymbolBucket bucket{std::move(layout),
                                {},
                                16.0f,
                                1.0f,
                                0,
                                false,
                                false,
                                "test",
                                std::move(instances),
                                {},
                                1.0f,
                                false,
                                {},
                                false /*iconsInText*/};
            uint32_t maxCrossTileID = 0;
            CrossTileSymbolLayerIndex index(maxCrossTileID);
            bucket.registerAtCrossTileIndex(index, renderTile, groundHeight ? &ground : nullptr);
            std::vector<bool> result;
            for (const auto& instance : bucket.symbolInstances) {
                result.push_back(instance.getCrossTileID() != SymbolInstance::invalidCrossTileID);
            }
            return result;
        };
    const auto inView =
        [&](float heightOffset, style::SymbolHeightAnchorType anchor, std::optional<float> groundHeight) -> bool {
        return labelsInView({heightOffset}, anchor, groundHeight).at(0);
    };

    using style::SymbolHeightAnchorType;
    constexpr auto Ground = SymbolHeightAnchorType::Ground;
    constexpr auto Absolute = SymbolHeightAnchorType::Absolute;
    EXPECT_FALSE(inView(0.0f, Ground, std::nullopt)) << "at sea level the anchor is off screen";
    EXPECT_TRUE(inView(0.0f, Ground, 1268.0f)) << "ground follows the terrain";
    EXPECT_FALSE(inView(0.0f, Absolute, 1268.0f)) << "absolute ignores the terrain";
    EXPECT_TRUE(inView(1268.0f, Absolute, 1268.0f)) << "the offset is measured from sea level";
    EXPECT_TRUE(inView(1268.0f, Ground, std::nullopt)) << "without terrain ground is sea level";
    EXPECT_TRUE(inView(100.0f, Ground, 1168.0f)) << "ground adds the offset to the terrain height";
    EXPECT_FALSE(inView(100.0f, Absolute, 1168.0f)) << "absolute does not add the terrain height";

    // A feature-dependent offset: one bucket, each label at its own height
    EXPECT_EQ((std::vector<bool>{false, true}), labelsInView({0.0f, 1268.0f}, Ground, std::nullopt))
        << "only the raised label is on screen";
    EXPECT_EQ((std::vector<bool>{true, false}), labelsInView({100.0f, -1268.0f}, Ground, 1168.0f))
        << "each offset is added to the terrain height";
}
