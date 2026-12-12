#include <mln/renderer/buckets/fill_extrusion_bucket.hpp>

#include <mln/map/transform_state.hpp>
#include <mln/renderer/bucket_parameters.hpp>
#include <mln/renderer/layers/render_fill_extrusion_layer.hpp>
#include <mln/renderer/render_static_data.hpp>
#include <mln/style/layers/fill_extrusion_layer_impl.hpp>
#include <mln/util/constants.hpp>
#include <mln/util/math.hpp>

#include <variant>

#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable : 4244)
#endif

#include <mapbox/earcut.hpp>

#ifdef _MSC_VER
#pragma warning(pop)
#endif

#include <algorithm>
#include <cassert>
#include <cmath>
#include <concepts>
#include <ranges>

namespace mapbox {
namespace util {
template <>
struct nth<0, mln::GeometryCoordinate> {
    static int64_t get(const mln::GeometryCoordinate& t) { return t.x; };
};

template <>
struct nth<1, mln::GeometryCoordinate> {
    static int64_t get(const mln::GeometryCoordinate& t) { return t.y; };
};

template <>
struct nth<0, mln::GeometryCoordinateFloat> {
    static float get(const mln::GeometryCoordinateFloat& t) { return t.x; };
};

template <>
struct nth<1, mln::GeometryCoordinateFloat> {
    static float get(const mln::GeometryCoordinateFloat& t) { return t.y; };
};
} // namespace util
} // namespace mapbox

namespace mln {

using namespace style;

struct GeometryTooLongException : std::exception {};

namespace {

// True when every vertex of the ring is beyond the same edge of the tile, so the ring
// lies wholly in the buffer. The neighbouring tile holds the same feature and draws it.
template <std::ranges::input_range Ring>
bool isEntirelyOutside(const Ring& ring) {
    using Coordinate = std::ranges::range_value_t<Ring>;
    const auto all = [&ring](std::predicate<const Coordinate&> auto outside) {
        return std::ranges::all_of(ring, outside);
    };
    return all([](const auto& p) { return p.x < 0; }) || all([](const auto& p) { return p.x > util::EXTENT; }) ||
           all([](const auto& p) { return p.y < 0; }) || all([](const auto& p) { return p.y > util::EXTENT; });
}

// True when the wall runs along the clip line of the tile's buffer, beyond one edge of the tile.
bool isBoundaryEdge(const Point<double>& p1, const Point<double>& p2) {
    return (p1.x == p2.x && (p1.x < 0 || p1.x > util::EXTENT)) || (p1.y == p2.y && (p1.y < 0 || p1.y > util::EXTENT));
}

} // namespace

FillExtrusionBucket::FillExtrusionBucket(
    const FillExtrusionBucket::PossiblyEvaluatedLayoutProperties& layout_,
    const std::map<std::string, Immutable<style::LayerProperties>>& layerPaintProperties,
    const float zoom,
    const uint32_t /* overscaling */)
    : layout(std::move(layout_)) {
    for (const auto& pair : layerPaintProperties) {
        paintPropertyBinders.emplace(
            std::piecewise_construct,
            std::forward_as_tuple(pair.first),
            std::forward_as_tuple(getEvaluated<FillExtrusionLayerProperties>(pair.second), zoom));
    }
}

FillExtrusionBucket::~FillExtrusionBucket() {
    sharedVertices->release();
}

void FillExtrusionBucket::addFeature(const GeometryTileFeature& feature,
                                     const GeometryCollection& geometry,
                                     const ImagePositions& patternPositions,
                                     const PatternLayerMap& patternDependencies,
                                     std::size_t index,
                                     const CanonicalTileID& canonical) {
    double roundedCornerDistance = layout.get<FillExtrusionRoundedCornerDistance>();

    const auto vertexOffset = vertices.elements();

    for (auto& polygon : classifyRings(geometry)) {
        // A copy of a polygon that lies wholly in the tile buffer is cut off at the buffer edge, so
        // its centroid, and with it its terrain elevation, differs from the copy in the tile that
        // holds it. Drawn together they step across the roof. Like maplibre-gl-js, draw it only there.
        if (polygon.empty() || isEntirelyOutside(polygon.front())) continue;

        // Optimize polygons with many interior rings for earcut tessellation.
        limitHoles(polygon, 500);

        std::variant<GeometryCollection, GeometryCollectionFloat> polyVariant = polygon;
        if (roundedCornerDistance > 0) {
            polyVariant = roundPolygonCorners(polygon, roundedCornerDistance);
        }

        std::size_t totalVertices = 0;

        std::visit(
            [&totalVertices](const auto& poly) {
                for (const auto& ring : poly) {
                    totalVertices += ring.size();
                    if (totalVertices > std::numeric_limits<uint16_t>::max()) throw GeometryTooLongException();
                }
            },
            polyVariant);

        if (totalVertices == 0) continue;

        // Polygon centroid, so the whole extrusion is raised by a single terrain elevation
        // instead of shearing across a slope (as gl-js does). Every ring takes part, holes included.
        Point<int16_t> centroid{0, 0};
        Point<double> accum{0.0, 0.0};
        std::size_t sampled = 0;
        for (const auto& ring : polygon) {
            for (std::size_t i = 0; i < ring.size(); ++i) {
                // A closed ring repeats its first vertex at the end. Counting it twice pulls the
                // centroid towards wherever the ring happens to start, so leave it out.
                if (i + 1 == ring.size() && ring.size() > 1 && ring.front() == ring.back()) continue;
                accum.x += ring[i].x;
                accum.y += ring[i].y;
                ++sampled;
            }
        }
        if (sampled > 0) {
            centroid.x = static_cast<int16_t>(std::floor(accum.x / static_cast<double>(sampled)));
            centroid.y = static_cast<int16_t>(std::floor(accum.y / static_cast<double>(sampled)));
        }

        std::vector<uint32_t> flatIndices;
        flatIndices.reserve(totalVertices);

        std::size_t startVertices = vertices.elements();

        if (triangleSegments.empty() || triangleSegments.back().vertexLength + (5 * (totalVertices - 1) + 1) >
                                            std::numeric_limits<uint16_t>::max()) {
            triangleSegments.emplace_back(startVertices, triangles.elements());
        }

        auto& triangleSegment = triangleSegments.back();
        assert(triangleSegment.vertexLength <= std::numeric_limits<uint16_t>::max());
        auto triangleIndex = static_cast<uint16_t>(triangleSegment.vertexLength);

        assert(triangleIndex + (5 * (totalVertices - 1) + 1) <= std::numeric_limits<uint16_t>::max());

        const auto processRingPoints = [&](const Point<double>& p1,
                                           const std::optional<Point<double>>& p2,
                                           std::size_t& edgeDistance,
                                           bool ringOutside) {
            // No wall on a ring that lies wholly outside the tile, along the buffer's clip line, or of no length.
            // As in maplibre-gl-js, a skipped wall adds nothing to the edge distance of the walls after it.
            const bool skipWall = p2 && (ringOutside || p1 == *p2 || isBoundaryEdge(p1, *p2));
#if MLN_USE_FILL_EXTRUSION_INSTANCING
            vertices.emplace_back(layoutVertex(p1, edgeDistance, !p2 || skipWall, centroid));
            flatIndices.emplace_back(triangleIndex);
            triangleIndex++;

            if (p2 && !skipWall) {
                const size_t dist = util::dist<uint16_t>(p1, *p2);
                if (edgeDistance + dist > static_cast<size_t>(std::numeric_limits<uint16_t>::max())) {
                    edgeDistance = 0;
                }

                edgeDistance += dist;
            }
#else
            vertices.emplace_back(FillExtrusionBucket::layoutVertex(p1, 0, 0, 1, edgeDistance, centroid));
            flatIndices.emplace_back(triangleIndex);
            triangleIndex++;

            if (p2 && !skipWall) {
                const Point<double> perp = util::unit(util::perp(*p2 - p1));

                const size_t dist = util::dist<uint16_t>(p1, *p2);
                if (edgeDistance + dist > static_cast<size_t>(std::numeric_limits<uint16_t>::max())) {
                    edgeDistance = 0;
                }

                vertices.emplace_back(
                    FillExtrusionBucket::layoutVertex(*p2, perp.x, perp.y, 0, edgeDistance, centroid));
                vertices.emplace_back(
                    FillExtrusionBucket::layoutVertex(*p2, perp.x, perp.y, 1, edgeDistance, centroid));

                edgeDistance += dist;

                vertices.emplace_back(FillExtrusionBucket::layoutVertex(p1, perp.x, perp.y, 0, edgeDistance, centroid));
                vertices.emplace_back(FillExtrusionBucket::layoutVertex(p1, perp.x, perp.y, 1, edgeDistance, centroid));

                // ┌──────┐
                // │ 0  1 │ Counter-Clockwise winding order.
                // │      │ Triangle 1: 0 => 2 => 1
                // │ 2  3 │ Triangle 2: 1 => 2 => 3
                // └──────┘
                triangles.emplace_back(triangleIndex, triangleIndex + 2, triangleIndex + 1);
                triangles.emplace_back(triangleIndex + 1, triangleIndex + 2, triangleIndex + 3);
                triangleIndex += 4;
                triangleSegment.vertexLength += 4;
                triangleSegment.indexLength += 6;
            }
#endif
        };

        std::vector<uint32_t> indices;
        std::visit(
            [&indices, processRingPoints](const auto& poly) {
                for (const auto& ring : poly) {
                    std::size_t nVertices = ring.size();

                    if (nVertices == 0) continue;

                    const bool ringOutside = isEntirelyOutside(ring);

                    std::size_t edgeDistance = 0;

                    for (std::size_t i = 0; i < nVertices; i++) {
                        const auto p1 = convertPoint<double>(ring[i]);

                        std::optional<Point<double>> p2 = std::nullopt;
                        if (i < nVertices - 1) {
                            p2 = convertPoint<double>(ring[i + 1]);
                        }
                        processRingPoints(p1, p2, edgeDistance, ringOutside);
                    }
                }

                indices = mapbox::earcut(poly);
            },
            polyVariant);

        std::size_t nIndices = indices.size();
        assert(nIndices % 3 == 0);

        for (std::size_t i = 0; i < nIndices; i += 3) {
            // Counter-Clockwise winding order.
            triangles.emplace_back(static_cast<uint16_t>(flatIndices[indices[i]]),
                                   static_cast<uint16_t>(flatIndices[indices[i + 2]]),
                                   static_cast<uint16_t>(flatIndices[indices[i + 1]]));
        }

        triangleSegment.vertexLength += totalVertices;
        triangleSegment.indexLength += nIndices;

        if (instanceSegments.empty()) {
            instanceSegments.emplace_back(RenderStaticData::fillExtrusionSegment());
        }
        instanceSegments.back().instanceCount += totalVertices;
    }

    for (auto& pair : paintPropertyBinders) {
        const auto it = patternDependencies.find(pair.first);
        if (it != patternDependencies.end()) {
            pair.second.populateVertexVectors(
                feature, vertices.elements(), index, patternPositions, it->second, canonical);
        } else {
            pair.second.populateVertexVectors(feature, vertices.elements(), index, patternPositions, {}, canonical);
        }
    }

    if (retainFeaturesById) {
        const auto vertexCount = vertices.elements() - vertexOffset;
        if (vertexCount > 0) {
            retainFeature(feature, vertexOffset, vertexCount);
        }
    }
}

void FillExtrusionBucket::upload([[maybe_unused]] gfx::UploadPass& uploadPass) {
    uploaded = true;
    // Layout is final: once these are in GPU buffers the CPU copies are dropped, unless the map
    // reads them back to report rendered features.
    if (retainFeaturesById) {
        return;
    }
    sharedVertices->release();
    sharedTriangles->release();
    for (auto& pair : paintPropertyBinders) {
        pair.second.release();
    }
}

bool FillExtrusionBucket::hasData() const {
    return !triangleSegments.empty();
}

float FillExtrusionBucket::getQueryRadius(const RenderLayer& layer) const {
    const auto& evaluated = getEvaluated<FillExtrusionLayerProperties>(layer.evaluatedProperties);
    const std::array<float, 2>& translate = evaluated.get<FillExtrusionTranslate>();
    return util::length(translate[0], translate[1]);
}

void FillExtrusionBucket::update(const FeatureStates& states,
                                 const GeometryTileLayer& layer,
                                 const std::string& layerID,
                                 const ImagePositions& imagePositions) {
    auto it = paintPropertyBinders.find(layerID);
    if (it != paintPropertyBinders.end()) {
        it->second.updateVertexVectors(states, layer, imagePositions);
        uploaded = false;

        sharedVertices->updateModified();
    }
}

std::array<float, 3> FillExtrusionBucket::lightColor(const EvaluatedLight& light) {
    const auto color = light.get<LightColor>();
    return {{color.r, color.g, color.b}};
}

std::array<float, 3> FillExtrusionBucket::lightPosition(const EvaluatedLight& light, const TransformState& state) {
    auto lightPos = light.get<LightPosition>().getCartesian();
    mat3 lightMat;
    matrix::identity(lightMat);
    if (light.get<LightAnchor>() == LightAnchorType::Viewport) {
        matrix::rotate(lightMat, lightMat, -state.getBearing());
    }
    matrix::transformMat3f(lightPos, lightPos, lightMat);
    return lightPos;
}

float FillExtrusionBucket::lightIntensity(const EvaluatedLight& light) {
    return light.get<LightIntensity>();
}

} // namespace mln
