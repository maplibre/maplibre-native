#include <mln/test/util.hpp>
#include <mln/test/stub_geometry_tile_feature.hpp>

#include <mln/layout/merge_lines.hpp>
#include <mln/layout/symbol_feature.hpp>
#include <utility>

const std::u16string aaa = u"a";
const std::u16string bbb = u"b";

using namespace mln;

namespace {

PropertyMap properties;
LineString<int16_t> emptyLine;

} // namespace

class SymbolFeatureStub : public SymbolFeature {
public:
    SymbolFeatureStub(FeatureIdentifier id_,
                      FeatureType type_,
                      GeometryCollection geometry_,
                      PropertyMap properties_,
                      std::optional<std::u16string> text_,
                      std::optional<style::expression::Image> icon_,
                      std::size_t index_)
        : SymbolFeature(std::make_unique<StubGeometryTileFeature>(
              std::move(id_), type_, std::move(geometry_), std::move(properties_))) {
        if (text_) {
            formattedText = TaggedString(*text_, SectionOptions(1.0, {}, GlyphIDType::FontPBF, 0));
        }
        icon = std::move(icon_);
        index = index_;
    }
};

TEST(MergeLines, SameText) {
    // merges lines with the same text
    std::vector<mln::SymbolFeature> input1;
    input1.push_back(
        SymbolFeatureStub({}, FeatureType::LineString, {{{0, 0}, {1, 0}, {2, 0}}}, properties, aaa, {}, 0));
    input1.push_back(
        SymbolFeatureStub({}, FeatureType::LineString, {{{4, 0}, {5, 0}, {6, 0}}}, properties, bbb, {}, 0));
    input1.push_back(SymbolFeatureStub({}, FeatureType::LineString, {{{8, 0}, {9, 0}}}, properties, aaa, {}, 0));
    input1.push_back(
        SymbolFeatureStub({}, FeatureType::LineString, {{{2, 0}, {3, 0}, {4, 0}}}, properties, aaa, {}, 0));
    input1.push_back(
        SymbolFeatureStub({}, FeatureType::LineString, {{{6, 0}, {7, 0}, {8, 0}}}, properties, aaa, {}, 0));
    input1.push_back(SymbolFeatureStub({}, FeatureType::LineString, {{{5, 0}, {6, 0}}}, properties, aaa, {}, 0));

    std::vector<StubGeometryTileFeature> expected1;
    expected1.emplace_back(
        StubGeometryTileFeature({}, FeatureType::LineString, {{{0, 0}, {1, 0}, {2, 0}, {3, 0}, {4, 0}}}, properties));
    expected1.emplace_back(
        StubGeometryTileFeature({}, FeatureType::LineString, {{{4, 0}, {5, 0}, {6, 0}}}, properties));
    expected1.emplace_back(
        StubGeometryTileFeature({}, FeatureType::LineString, {{{5, 0}, {6, 0}, {7, 0}, {8, 0}, {9, 0}}}, properties));
    expected1.emplace_back(StubGeometryTileFeature({}, FeatureType::LineString, {emptyLine}, properties));
    expected1.emplace_back(StubGeometryTileFeature({}, FeatureType::LineString, {emptyLine}, properties));
    expected1.emplace_back(StubGeometryTileFeature({}, FeatureType::LineString, {emptyLine}, properties));

    mln::util::mergeLines(input1);

    for (int i = 0; i < 6; i++) {
        EXPECT_TRUE(input1[i].geometry == expected1[i].getGeometries());
    }
}

TEST(MergeLines, BothEnds) {
    // mergeLines handles merge from both ends
    std::vector<mln::SymbolFeature> input2;
    input2.push_back(
        SymbolFeatureStub{{}, FeatureType::LineString, {{{0, 0}, {1, 0}, {2, 0}}}, properties, aaa, {}, 0});
    input2.push_back(
        SymbolFeatureStub{{}, FeatureType::LineString, {{{4, 0}, {5, 0}, {6, 0}}}, properties, aaa, {}, 0});
    input2.push_back(
        SymbolFeatureStub{{}, FeatureType::LineString, {{{2, 0}, {3, 0}, {4, 0}}}, properties, aaa, {}, 0});

    std::vector<StubGeometryTileFeature> expected2;
    expected2.emplace_back(StubGeometryTileFeature(
        {}, FeatureType::LineString, {{{0, 0}, {1, 0}, {2, 0}, {3, 0}, {4, 0}, {5, 0}, {6, 0}}}, properties));
    expected2.emplace_back(StubGeometryTileFeature({}, FeatureType::LineString, {emptyLine}, properties));
    expected2.emplace_back(StubGeometryTileFeature({}, FeatureType::LineString, {emptyLine}, properties));

    mln::util::mergeLines(input2);

    for (int i = 0; i < 3; i++) {
        EXPECT_TRUE(input2[i].geometry == expected2[i].getGeometries());
    }
}

TEST(MergeLines, CircularLines) {
    // mergeLines handles circular lines
    std::vector<mln::SymbolFeature> input3;
    input3.push_back(
        SymbolFeatureStub{{}, FeatureType::LineString, {{{0, 0}, {1, 0}, {2, 0}}}, properties, aaa, {}, 0});
    input3.push_back(
        SymbolFeatureStub{{}, FeatureType::LineString, {{{2, 0}, {3, 0}, {4, 0}}}, properties, aaa, {}, 0});
    input3.push_back(SymbolFeatureStub{{}, FeatureType::LineString, {{{4, 0}, {0, 0}}}, properties, aaa, {}, 0});

    std::vector<StubGeometryTileFeature> expected3;
    expected3.emplace_back(StubGeometryTileFeature(
        {}, FeatureType::LineString, {{{0, 0}, {1, 0}, {2, 0}, {3, 0}, {4, 0}, {0, 0}}}, properties));
    expected3.emplace_back(StubGeometryTileFeature({}, FeatureType::LineString, {emptyLine}, properties));
    expected3.emplace_back(StubGeometryTileFeature({}, FeatureType::LineString, {emptyLine}, properties));

    mln::util::mergeLines(input3);

    for (int i = 0; i < 3; i++) {
        EXPECT_TRUE(input3[i].geometry == expected3[i].getGeometries());
    }
}

TEST(MergeLines, MultipartBothEnds) {
    const GeometryCollection left{{{10, 0}, {11, 0}}, {{0, 0}, {1, 0}}};
    const GeometryCollection right{{{20, 0}, {21, 0}}, {{2, 0}, {3, 0}}};
    const GeometryCollection middle{{{30, 0}, {31, 0}}, {{1, 0}, {2, 0}}};
    std::vector<SymbolFeature> features;
    features.push_back(SymbolFeatureStub{{}, FeatureType::LineString, left.clone(), properties, aaa, {}, 10});
    features.push_back(SymbolFeatureStub{{}, FeatureType::LineString, right.clone(), properties, aaa, {}, 20});
    features.push_back(SymbolFeatureStub{{}, FeatureType::LineString, middle.clone(), properties, aaa, {}, 30});

    util::mergeLines(features);

    const GeometryCollection expectedLeft{{{10, 0}, {11, 0}}, {{0, 0}, {1, 0}, {2, 0}, {3, 0}}};
    const GeometryCollection expectedRight{{{20, 0}, {21, 0}}, {}};
    const GeometryCollection expectedMiddle{{{30, 0}, {31, 0}}, {}};
    EXPECT_EQ(features[0].geometry, expectedLeft);
    EXPECT_EQ(features[1].geometry, expectedRight);
    EXPECT_EQ(features[2].geometry, expectedMiddle);
    EXPECT_EQ(features[0].getGeometries(), left);
    EXPECT_EQ(features[1].getGeometries(), right);
    EXPECT_EQ(features[2].getGeometries(), middle);
}

TEST(MergeLines, MultipartWithinFeature) {
    const GeometryCollection input{{}, {{1, 0}, {2, 0}}, {{0, 0}, {1, 0}}, {{2, 0}, {3, 0}}};
    std::vector<SymbolFeature> features;
    features.push_back(SymbolFeatureStub{{}, FeatureType::LineString, input.clone(), properties, aaa, {}, 0});

    util::mergeLines(features);

    const GeometryCollection expected{{}, {{0, 0}, {1, 0}, {2, 0}, {3, 0}}, {}, {}};
    EXPECT_EQ(features[0].geometry, expected);
}

TEST(MergeLines, EmptyOuterGeometry) {
    std::vector<mln::SymbolFeature> input;
    input.push_back(SymbolFeatureStub{{}, FeatureType::LineString, {}, properties, aaa, {}, 0});

    const StubGeometryTileFeature expected{{}, FeatureType::LineString, {}, properties};

    mln::util::mergeLines(input);

    EXPECT_EQ(input[0].geometry, expected.getGeometries());
}

TEST(MergeLines, EmptyInnerGeometry) {
    std::vector<mln::SymbolFeature> input;
    input.push_back(SymbolFeatureStub{{}, FeatureType::LineString, {}, properties, aaa, {}, 0});

    const StubGeometryTileFeature expected{{}, FeatureType::LineString, {}, properties};

    mln::util::mergeLines(input);

    EXPECT_EQ(input[0].geometry, expected.getGeometries());
}
