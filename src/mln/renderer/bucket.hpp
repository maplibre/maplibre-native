#pragma once

#include <mln/layout/symbol_instance.hpp>
#include <mln/map/rendered_feature_properties.hpp>
#include <mln/style/image_impl.hpp>
#include <mln/style/layer_impl.hpp>
#include <mln/tile/geometry_tile_data.hpp>
#include <mln/text/cross_tile_symbol_index.hpp>
#include <mln/util/identity.hpp>

#include <atomic>
#include <cstdint>

namespace mln {

namespace gfx {
class UploadPass;
} // namespace gfx

class RenderLayer;
class CrossTileSymbolLayerIndex;
class OverscaledTileID;
class PatternDependency;
using PatternLayerMap = mln::unordered_map<std::string, PatternDependency>;
class Placement;
class RenderTerrain;
class TransformState;
class BucketPlacementData;
class RenderTile;

class Bucket {
public:
    Bucket(const Bucket&) = delete;
    Bucket& operator=(const Bucket&) = delete;
    virtual ~Bucket() = default;

    virtual void reserveFeatures(std::size_t vertexCount) { retainedFeatures.reserve(vertexCount); }

    // Feature geometries are also used to populate the feature index.
    // Obtaining these is a costly operation, so we do it only once, and
    // pass-by-const-ref the geometries as a second parameter.
    virtual void addFeature(const GeometryTileFeature&,
                            const GeometryCollection&,
                            const ImagePositions&,
                            const PatternLayerMap&,
                            std::size_t,
                            const CanonicalTileID&) {}

    virtual void update(const FeatureStates&, const GeometryTileLayer&, const std::string&, const ImagePositions&) {}

    virtual void recordSDFPattern(const std::string&, bool) {}
    virtual bool isSDFPattern(const std::string&) const { return false; }

    // As long as this bucket has a Prepare render pass, this function is
    // getting called. Typically, this only happens once when the bucket is
    // being rendered for the first time.
    virtual void upload(gfx::UploadPass&) = 0;

    virtual bool hasData() const = 0;

    virtual float getQueryRadius(const RenderLayer&) const { return 0; };

    bool needsUpload() const { return hasData() && !uploaded; }

    // The following methods are implemented by buckets that require cross-tile indexing and placement.

    // Returns a pair, the first element of which is a bucket cross-tile id
    // on success call; `0` otherwise. The second element is `true` if
    // the bucket was originally registered; `false` otherwise.
    // `getElevation` (null off terrain) lifts symbols onto the terrain for the index's viewport test.
    virtual std::pair<uint32_t, bool> registerAtCrossTileIndex(CrossTileSymbolLayerIndex&,
                                                               const RenderTile&,
                                                               const SymbolElevationFn* /*getElevation*/) {
        return std::make_pair(0u, false);
    }
    // Places this bucket to the given placement.
    virtual void place(Placement&, const BucketPlacementData&, std::set<uint32_t>&) {}
    virtual void updateVertices(const Placement&,
                                bool /*updateOpacities*/,
                                const TransformState&,
                                const RenderTile&,
                                std::set<uint32_t>&,
                                const RenderTerrain* /*terrain*/ = nullptr) {}

    const util::SimpleIdentity& getID() const { return bucketID; }

    /// Changes whenever what the bucket draws changes while its ID stays: an image source keeps one
    /// bucket and swaps its image or corners. A terrain drape folds it in to bake the bucket again.
    std::uint32_t getContentRevision() const { return contentRevision; }
    void markContentChanged() { ++contentRevision; }

#if MLN_SYMBOL_GUARDS
    virtual bool check(source_location) { return true; }
#else
    bool check(std::string_view = {}) { return true; }
#endif

    const std::optional<std::thread::id>& getRenderThreadID() const { return renderThreadID; }
    void setRenderThreadID(std::optional<std::thread::id> id) { renderThreadID = id; }

    void setRetainFeaturesById(bool value) { retainFeaturesById = value; }
    bool retainsFeaturesById() const { return retainFeaturesById; }
    void setRenderedFeatureProperties(RenderedFeatureProperties value) { renderedFeatureProperties = std::move(value); }
    void retainFeature(const GeometryTileFeature& feature, std::size_t vertexOffset, std::size_t vertexCount) {
        retainedFeatures.emplace_back(RetainedFeature{.featureId = getRetainFeatureID(feature),
                                                      .vertexOffset = vertexOffset,
                                                      .vertexCount = vertexCount,
                                                      .properties = renderedFeatureProperties.capture(feature)});
    }
    const auto& getRetainedFeatures() const { return retainedFeatures; }

    static std::string getRetainFeatureID(const GeometryTileFeature&);

protected:
    Bucket() = default;

    std::atomic<bool> uploaded{false};

    util::SimpleIdentity bucketID;
    std::uint32_t contentRevision = 0;

    std::optional<std::thread::id> renderThreadID;

    bool retainFeaturesById = false;
    RenderedFeatureProperties renderedFeatureProperties = RenderedFeatureProperties::all();

    struct RetainedFeature {
        std::string featureId;
        std::size_t vertexOffset;
        std::size_t vertexCount;
        std::shared_ptr<const PropertyMap> properties;
    };
    std::vector<RetainedFeature> retainedFeatures;
};

} // namespace mln
