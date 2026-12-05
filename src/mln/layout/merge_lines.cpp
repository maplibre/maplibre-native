#include <mln/layout/merge_lines.hpp>

#include <mln/layout/symbol_feature.hpp>
#include <mln/util/containers.hpp>
#include <mln/util/hash.hpp>

namespace mln {
namespace util {

// The maps point into feature.geometry
using Index = mln::unordered_map<size_t, GeometryCoordinates*>;

namespace {
GeometryCoordinates* mergeFromRight(Index& rightIndex,
                                    Index::iterator left,
                                    size_t rightKey,
                                    GeometryCoordinates& line) {
    auto* target = left->second;
    rightIndex.erase(left);
    rightIndex[rightKey] = target;
    target->pop_back();
    target->insert(target->end(), line.begin(), line.end());
    line.clear();
    return target;
}

GeometryCoordinates* mergeFromLeft(Index& leftIndex, Index::iterator right, size_t leftKey, GeometryCoordinates& line) {
    auto* target = right->second;
    leftIndex.erase(right);
    leftIndex[leftKey] = target;
    line.pop_back();
    line.insert(line.end(), target->begin(), target->end());
    target->clear();
    std::swap(*target, line);
    return target;
}

size_t getKey(const std::u16string& text, const GeometryCoordinate& coord) {
    // Keep different coordinates distinct for the same label.
    const uint32_t xy = (uint32_t{static_cast<uint16_t>(coord.x)} << 16) | static_cast<uint16_t>(coord.y);
    return util::hash(text) ^ xy;
}
} // namespace
void mergeLines(std::vector<SymbolFeature>& features) {
    Index leftIndex;
    Index rightIndex;

    const auto mergeLine = [&](const std::u16string& text, GeometryCoordinates& line) {
        // TODO: Key should include formatting options (see
        // https://github.com/mapbox/mapbox-gl-js/issues/3645)

        const size_t leftKey = getKey(text, line.front());
        const size_t rightKey = getKey(text, line.back());

        const auto left = rightIndex.find(leftKey);
        const auto right = leftIndex.find(rightKey);

        if (left != rightIndex.end() && right != leftIndex.end() && left->second != right->second) {
            // found lines with the same text adjacent to both ends of the
            // current line, merge all three
            auto* rightLine = mergeFromLeft(leftIndex, right, leftKey, line);
            auto* leftLine = mergeFromRight(rightIndex, left, rightKey, *rightLine);

            leftIndex.erase(leftKey);
            rightIndex.erase(rightKey);
            rightIndex[getKey(text, leftLine->back())] = leftLine;

        } else if (left != rightIndex.end()) {
            // found mergeable line adjacent to the start of the current line, merge
            mergeFromRight(rightIndex, left, rightKey, line);

        } else if (right != leftIndex.end()) {
            // found mergeable line adjacent to the end of the current line, merge
            mergeFromLeft(leftIndex, right, leftKey, line);

        } else {
            // no adjacent lines, add as a new item
            leftIndex[leftKey] = &line;
            rightIndex[rightKey] = &line;
        }
    };

    for (auto& feature : features) {
        if (!feature.formattedText) {
            continue;
        }
        for (auto& line : feature.geometry) {
            if (!line.empty()) {
                mergeLine(feature.formattedText->rawText(), line);
            }
        }
    }
}

} // end namespace util
} // end namespace mln
