#pragma once

#include <mln/tile/tile_id.hpp>
#include <mln/util/color.hpp>
#include <mln/util/containers.hpp>
#include <mln/util/feature.hpp>
#include <mln/util/hash.hpp>

#include <cstddef>
#include <memory>
#include <string>

namespace mln {

namespace style {
class Style;
class SymbolLayer;
} // namespace style

namespace gfx {

struct RenderingStats {
    bool isZero() const;

    /// Frame CPU encoding time (seconds)
    double encodingTime = 0.0;
    /// Frame CPU rendering time (seconds)
    double renderingTime = 0.0;

    /// Number of frames rendered
    int numFrames = 0;
    /// Number of draw calls (`glDrawElements`, `drawIndexedPrimitives`, etc.) executed during the most recent frame
    int numDrawCalls = 0;
    /// Total number of draw calls executed during all the frames
    int totalDrawCalls = 0;

    /// Total number of textures created
    int numCreatedTextures = 0;
    /// Net textures
    int numActiveTextures = 0;
    /// Net texture bindings
    int numTextureBindings = 0;
    /// Number of times a texture was updated
    int numTextureUpdates = 0;
    /// Number of bytes used in texture updates
    std::size_t textureUpdateBytes = 0;

    /// Number of buffers created
    std::size_t totalBuffers = 0;
    /// Number of SDK-specific buffers created
    std::size_t totalBufferObjs = 0;
    /// Number of times a buffer is updated
    std::size_t bufferUpdates = 0;
    /// Number of times an SDK-specific buffer is updated
    std::size_t bufferObjUpdates = 0;
    /// Sum of update sizes
    std::size_t bufferUpdateBytes = 0;

    /// Number of active buffers
    int numBuffers = 0;
    /// Number of active offscreen frame buffers
    int numFrameBuffers = 0;

    /// Number of active index buffers
    int numIndexBuffers = 0;
    /// Sum of index buffers update sizes
    std::size_t indexUpdateBytes = 0;

    /// Number of active vertex buffers
    int numVertexBuffers = 0;
    /// Sum of vertex buffers update sizes
    std::size_t vertexUpdateBytes = 0;

    /// Number of active uniform buffers
    int numUniformBuffers = 0;
    /// Number of times a uniform buffer is updated
    int numUniformUpdates = 0;
    /// Sum of uniform buffers update sizes
    std::size_t uniformUpdateBytes = 0;

    /// Total texture memory
    int memTextures = 0;
    /// Total buffer memory
    int memBuffers = 0;
    /// Total index buffer memory
    int memIndexBuffers = 0;
    /// Total vertex buffer memory
    int memVertexBuffers = 0;
    /// Total uniform buffer memory
    int memUniformBuffers = 0;

    /// Number of stencil buffer clears
    int stencilClears = 0;
    /// Number of stencil buffer updates
    int stencilUpdates = 0;

    struct NDCBound {
        // NDC positive is up/right
        double minX = std::numeric_limits<double>::max();
        double maxX = std::numeric_limits<double>::lowest();
        double minY = std::numeric_limits<double>::max();
        double maxY = std::numeric_limits<double>::lowest();

        /// Expand to include the other bounds
        void include(const NDCBound& other) {
            minX = std::min(minX, other.minX);
            maxX = std::max(maxX, other.maxX);
            minY = std::min(minY, other.minY);
            maxY = std::max(maxY, other.maxY);
        }
    };

    struct FeatureInfo {
        // The bounding box for this feature
        NDCBound ndcBound;

        // The tiles in which this item was rendered (including overdraw)
        mln::unordered_set<OverscaledTileID> tileIDs;

        // Source properties captured when the tile was loaded. Empty when property capture is disabled.
        std::shared_ptr<const PropertyMap> properties;

        void mergeFrom(const NDCBound& bound,
                       const mln::unordered_set<OverscaledTileID>& ids,
                       const std::shared_ptr<const PropertyMap>& props) {
            ndcBound.include(bound);
            tileIDs.insert(ids.begin(), ids.end());
            if (!properties && props) {
                properties = props;
            }
        }
        void mergeFrom(const FeatureInfo& other) { mergeFrom(other.ndcBound, other.tileIDs, other.properties); }
    };

    struct SourceLayerID {
        std::string sourceID;
        std::string layerID;

        bool operator<(const SourceLayerID& other) const {
            return std::tie(sourceID, layerID) < std::tie(other.sourceID, other.layerID);
        }
        bool operator==(const SourceLayerID& other) const = default;
    };
    struct SourceLayerIDHash {
        std::size_t operator()(const SourceLayerID& id) const noexcept {
            return mln::util::hash(id.sourceID, id.layerID);
        }
    };

    /// Collected feature information by layer, if enabled via `Map::setCaptureRenderedFeatureInfo()`
    using LayerFeaturesMap = mln::unordered_map<std::string, FeatureInfo>;
    using FrameRenderedFeaturesMap = mln::unordered_map<SourceLayerID, LayerFeaturesMap, SourceLayerIDHash>;
    FrameRenderedFeaturesMap frameRenderedFeatures{};

    RenderingStats& operator+=(const RenderingStats&);

#ifndef NDEBUG
    std::string toString(std::string_view separator) const;
#endif
};

class RenderingStatsView final {
public:
    struct Options {
        float updateInterval = 0.25f;
        bool verbose = false;
        Color textColor = Color::red();
        float textSize = 4.0f;
    };

    RenderingStatsView() = default;
    RenderingStatsView(const Options& options_)
        : options(options_) {}
    ~RenderingStatsView() = default;

    void create(style::Style& style);
    void destroy(style::Style& style);

    mln::style::SymbolLayer* getLayer(style::Style& style);

    void update(style::Style& style, const gfx::RenderingStats& stats);

protected:
    const std::string layerID = "rendering-stats";
    const std::string sourceID = layerID + "-source";

    Options options;

    double lastUpdate = 0.0;
    uint32_t frameCount = 0;
    double encodingTime = 0.0;
    double renderingTime = 0.0;
};

} // namespace gfx
} // namespace mln
