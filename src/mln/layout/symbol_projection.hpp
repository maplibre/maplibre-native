#pragma once

#include <mln/util/mat4.hpp>
#include <mln/gfx/vertex_buffer.hpp>
#include <mln/renderer/buckets/symbol_bucket.hpp>

#include <cstdint>
#include <functional>
#include <limits>
#include <optional>
#include <vector>

namespace mln {

class TransformState;
class RenderTile;
class SymbolSizeBinder;
class PlacedSymbol;
namespace style {
class SymbolPropertyValues;
} // end namespace style

struct TileDistance {
    TileDistance(float prevTileDistance_, float lastSegmentViewportDistance_)
        : prevTileDistance(prevTileDistance_),
          lastSegmentViewportDistance(lastSegmentViewportDistance_) {}
    float prevTileDistance;
    float lastSegmentViewportDistance;
};

struct PlacedGlyph {
    PlacedGlyph() = default;

    PlacedGlyph(Point<float> point_, float angle_, std::optional<TileDistance> tileDistance_)
        : point(point_),
          angle(angle_),
          tileDistance(std::move(tileDistance_)) {}
    PlacedGlyph(PlacedGlyph&& other) noexcept
        : point(other.point),
          angle(other.angle),
          tileDistance(std::move(other.tileDistance)) {}
    PlacedGlyph(const PlacedGlyph& other) = default;
    Point<float> point;
    float angle;
    std::optional<TileDistance> tileDistance;
};

float evaluateSizeForFeature(const ZoomEvaluatedSize& zoomEvaluatedSize, const PlacedSymbol& placedSymbol);
mat4 getLabelPlaneMatrix(
    const mat4& posMatrix, bool pitchWithMap, bool rotateWithMap, const TransformState& state, float pixelsToTileUnits);
mat4 getGlCoordMatrix(
    const mat4& posMatrix, bool pitchWithMap, bool rotateWithMap, const TransformState& state, float pixelsToTileUnits);

using PointAndCameraDistance = std::pair<Point<float>, float>;
/// Tile-local point (0..EXTENT) -> terrain elevation in metres (exaggeration applied). With 3D
/// terrain, line-placed labels are projected on the CPU, so their glyph anchors must be lifted
/// here the way maplibre-gl-js's `getElevation` callback does; nullptr = flat.
using SymbolElevationFn = std::function<float(const Point<float>&)>;
/// The elevation of a symbol raised by its `symbol-height-offset`: `getElevation` (null off terrain) plus
/// `heightOffset` meters. Returns `getElevation` when the offset is zero; otherwise fills `storage` and
/// returns it, so it lives as long as `storage` and `getElevation` do.
const SymbolElevationFn* withHeightOffset(const SymbolElevationFn* getElevation,
                                          float heightOffset,
                                          std::optional<SymbolElevationFn>& storage);
PointAndCameraDistance project(const Point<float>& point,
                               const mat4& matrix,
                               const SymbolElevationFn* getElevation = nullptr);

void reprojectLineLabels(SymbolBucket::DynamicAttributeVector&,
                         std::vector<PlacedSymbol>&,
                         const mat4& posMatrix,
                         bool pitchWithMap,
                         bool rotateWithMap,
                         bool keepUpright,
                         const RenderTile&,
                         const SymbolSizeBinder& sizeBinder,
                         const TransformState&,
                         const SymbolElevationFn* getElevation = nullptr,
                         float maxAngle = std::numeric_limits<float>::infinity(),
                         bool cameraAtRest = true);

/// Notes the matrix a bucket's line labels are laid out with in this update and says whether
/// the camera is at rest: the matrix has been the same for several updates in a row. A label
/// that was left out for folding is held to the lower limit only while the camera moves; at
/// rest the labels are those the view would show if it were loaded afresh.
bool lineLabelCameraAtRest(std::optional<mat4>& lastMatrix, uint8_t& updatesAtRest, const mat4& matrix);

std::optional<std::pair<PlacedGlyph, PlacedGlyph>> placeFirstAndLastGlyph(
    float fontScale,
    float lineOffsetX,
    float lineOffsetY,
    bool flip,
    const Point<float>& anchorPoint,
    const Point<float>& tileAnchorPoint,
    const PlacedSymbol& symbol,
    const mat4& labelPlaneMatrix,
    bool returnTileDistance,
    const SymbolElevationFn* getElevation = nullptr);

enum class PlacementResult : uint8_t {
    OK,
    NotEnoughRoom,
    NeedsFlipping,
    UseVertical,
    Folded
};

/// The largest turn, in radians, that a label laid glyph by glyph along its line makes over
/// three glyphs in a row, as that line projects to the label plane.
float labelPlaneTurn(const std::vector<PlacedGlyph>& placedGlyphs);

/// The turn (see `labelPlaneTurn`) a line label may make before it is left out. `text-max-angle`
/// is checked at layout, on the line in the tile. A label that does not pitch with the map
/// follows the line as projected to the screen, where a pitched view can turn a bend the
/// layout allowed into a hairpin, and the label folds over itself. Such a label is left out
/// once it turns by more than twice `maxAngle`. While the camera moves, a label that was left
/// out (`leftOut`) comes back only once it is within `maxAngle` again, so that it does not
/// flicker.
float labelPlaneTurnLimit(float maxAngle, bool leftOut);

/// Places the glyphs of one line label. A label that turns by more than `turnLimit` radians
/// in the label plane is not placed (`Folded`).
PlacementResult placeGlyphsAlongLine(const PlacedSymbol& symbol,
                                     float fontSize,
                                     bool flip,
                                     bool keepUpright,
                                     const mat4& posMatrix,
                                     const mat4& labelPlaneMatrix,
                                     const mat4& glCoordMatrix,
                                     SymbolBucket::DynamicAttributeVector& dynamicVertexArray,
                                     const Point<float>& projectedAnchorPoint,
                                     float aspectRatio,
                                     const SymbolElevationFn* getElevation = nullptr,
                                     float turnLimit = std::numeric_limits<float>::infinity());

void hideGlyphs(std::size_t numGlyphs, SymbolBucket::DynamicAttributeVector& dynamicVertexArray);
void addDynamicAttributes(const Point<float>& anchorPoint,
                          float angle,
                          SymbolBucket::DynamicAttributeVector& dynamicAttributeData);

} // end namespace mln
