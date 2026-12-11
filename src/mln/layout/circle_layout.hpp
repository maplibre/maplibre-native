#pragma once
#include <mln/geometry/feature_index.hpp>
#include <mln/layout/layout.hpp>
#include <mln/renderer/bucket_parameters.hpp>
#include <mln/renderer/buckets/circle_bucket.hpp>
#include <mln/renderer/render_layer.hpp>
#include <mln/style/layers/circle_layer_impl.hpp>
#include <mln/util/containers.hpp>

namespace mln {

class CircleLayout final : public Layout {
public:
    CircleLayout(const BucketParameters& parameters,
                 const std::vector<Immutable<style::LayerProperties>>& group,
                 std::unique_ptr<GeometryTileLayer> sourceLayer_)
        : sourceLayer(std::move(sourceLayer_)),
          zoom(parameters.tileID.overscaledZ),
          mode(parameters.mode),
          retainFeaturesById(parameters.retainFeaturesById),
          renderedFeatureProperties(parameters.renderedFeatureProperties) {
        assert(!group.empty());
        auto leaderLayerProperties = staticImmutableCast<style::CircleLayerProperties>(group.front());
        const auto& unevaluatedLayout = leaderLayerProperties->layerImpl().layout;
        const bool sortFeaturesByKey = !unevaluatedLayout.get<style::CircleSortKey>().isUndefined();
        PropertyEvaluationParameters evaluationParameters(zoom);
        evaluationParameters.globalState = parameters.globalState;
        const auto& layout = unevaluatedLayout.evaluate(evaluationParameters);
        sourceLayerID = leaderLayerProperties->layerImpl().sourceLayer;
        bucketLeaderID = leaderLayerProperties->layerImpl().id;

        for (const auto& layerProperties : group) {
            const std::string& layerId = layerProperties->baseImpl->id;
            layerPropertiesMap.emplace(layerId, layerProperties);
        }

        const size_t featureCount = sourceLayer->featureCount();
        for (size_t i = 0; i < featureCount; ++i) {
            auto feature = sourceLayer->getFeature(i);
            if (!leaderLayerProperties->layerImpl().filter(style::expression::EvaluationContext(zoom, feature.get())
                                                               .withCanonicalTileID(&parameters.tileID.canonical)
                                                               .withGlobalState(parameters.globalState.get()))) {
                continue;
            }

            if (!sortFeaturesByKey) {
                features.push_back(
                    {.i = i, .feature = std::move(feature), .sortKey = style::CircleSortKey::defaultValue()});
                continue;
            }

            const auto& sortKeyProperty = layout.template get<style::CircleSortKey>();
            float sortKey = sortKeyProperty.evaluate(*feature, zoom, style::CircleSortKey::defaultValue());
            CircleFeature circleFeature{.i = i, .feature = std::move(feature), .sortKey = sortKey};
            const auto sortPosition = std::lower_bound(
                features.cbegin(), features.cend(), circleFeature); // NOLINT(modernize-use-ranges)
            features.insert(sortPosition, std::move(circleFeature));
        }
    }

    bool hasDependencies() const override { return false; }

    void createBucket(const ImagePositions&,
                      std::unique_ptr<FeatureIndex>& featureIndex,
                      mln::unordered_map<std::string, LayerRenderData>& renderData,
                      const bool,
                      const bool,
                      const CanonicalTileID& canonical) override {
        auto bucket = std::make_shared<CircleBucket>(layerPropertiesMap, mode, zoom);
        bucket->setRetainFeaturesById(retainFeaturesById);
        bucket->setRenderedFeatureProperties(renderedFeatureProperties);
        bucket->reserveFeatures(features.size());

        for (auto& circleFeature : features) {
            const auto i = circleFeature.i;
            const auto& feature = *circleFeature.feature;
            const GeometryCollection& geometries = feature.getGeometries();
            const auto vertexOffset = bucket->vertices.elements();

            addCircle(*bucket, feature, geometries, i, circleFeature.sortKey, canonical);

            if (retainFeaturesById) {
                const auto vertexCount = bucket->vertices.elements() - vertexOffset;
                if (vertexCount > 0) {
                    bucket->retainFeature(feature, vertexOffset, vertexCount);
                }
            }

            featureIndex->insert(geometries, i, sourceLayerID, bucketLeaderID);
        }

        if (!bucket->hasData()) return;

        for (const auto& pair : layerPropertiesMap) {
            renderData.emplace(pair.first, LayerRenderData{.bucket = bucket, .layerProperties = pair.second});
        }
    }

private:
    struct CircleFeature {
        friend bool operator<(const CircleFeature& lhs, const CircleFeature& rhs) { return lhs.sortKey < rhs.sortKey; }

        size_t i;
        std::unique_ptr<GeometryTileFeature> feature;
        float sortKey;
    };

    void addCircle(CircleBucket& bucket,
                   const GeometryTileFeature& feature,
                   const GeometryCollection& geometry,
                   std::size_t featureIndex,
                   float sortKey,
                   const CanonicalTileID& canonical) {
        constexpr const uint16_t vertexLength = 4;

        auto& segments = bucket.segments;
        auto& vertices = bucket.vertices;
        auto& triangles = bucket.triangles;

        for (auto& circle : geometry) {
            for (auto& point : circle) {
                auto x = point.x;
                auto y = point.y;

                // Do not include points that are outside the tile boundaries.
                // Include all points in Still mode. You need to include points from
                // neighbouring tiles so that they are not clipped at tile boundaries.
                if ((mode == MapMode::Continuous) && (x < 0 || x >= util::EXTENT || y < 0 || y >= util::EXTENT))
                    continue;

                if (segments.empty() ||
                    segments.back().vertexLength + vertexLength > std::numeric_limits<uint16_t>::max()) {
                    // Move to a new segments because the old one can't hold the geometry.
                    segments.emplace_back(vertices.elements(), triangles.elements(), 0ul, 0ul, 0ul, 1ul, sortKey);
                }

                // this geometry will be of the Point type, and we'll derive
                // two triangles from it.
                //
                // ┌─────────┐
                // │ 4     3 │
                // │         │
                // │ 1     2 │
                // └─────────┘
                //
                vertices.emplace_back(CircleBucket::vertex(point, -1, -1)); // 1
                vertices.emplace_back(CircleBucket::vertex(point, 1, -1));  // 2
                vertices.emplace_back(CircleBucket::vertex(point, 1, 1));   // 3
                vertices.emplace_back(CircleBucket::vertex(point, -1, 1));  // 4

                auto& segment = segments.back();
                assert(segment.vertexLength <= std::numeric_limits<uint16_t>::max());
                auto index = static_cast<uint16_t>(segment.vertexLength);

                // 1, 2, 3
                // 1, 4, 3
                triangles.emplace_back(index, index + 1, index + 2);
                triangles.emplace_back(index, index + 3, index + 2);

                segment.vertexLength += vertexLength;
                segment.indexLength += 6;
            }
        }

        for (auto& pair : bucket.paintPropertyBinders) {
            pair.second.populateVertexVectors(feature, vertices.elements(), featureIndex, {}, {}, canonical);
        }
    }

    std::map<std::string, Immutable<style::LayerProperties>> layerPropertiesMap;
    std::string bucketLeaderID;

    const std::unique_ptr<GeometryTileLayer> sourceLayer;
    std::list<CircleFeature> features;

    const float zoom;
    const MapMode mode;
    std::string sourceLayerID;
    bool retainFeaturesById = false;
    RenderedFeatureProperties renderedFeatureProperties = RenderedFeatureProperties::all();
};

} // namespace mln
