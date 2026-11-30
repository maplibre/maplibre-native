#pragma once

#include <mln/style/layer_properties.hpp>
#include <mln/style/source_impl.hpp>
#include <mln/style/types.hpp>
#include <mln/tile/tile.hpp>
#include <mln/tile/tile_cache.hpp>
#include <mln/tile/tile_id.hpp>
#include <mln/tile/tile_observer.hpp>

#include <mln/util/chrono.hpp>
#include <mln/util/mat4.hpp>
#include <mln/util/feature.hpp>
#include <mln/util/range.hpp>

#include <deque>
#include <memory>
#include <set>
#include <unordered_map>
#include <vector>
#include <map>

namespace mln {

class PaintParameters;
class TransformState;
class RenderLayer;
class RenderedQueryOptions;
class SourceQueryOptions;
class TileParameters;
class SourcePrepareParameters;
class AsyncRequest;
class Response;
class Tileset;
struct TileWarmingShared;

namespace util {
struct TileCoverParameters;
} // namespace util

class TilePyramid {
public:
    TilePyramid(const TaggedScheduler& threadPool_);
    ~TilePyramid();

    bool isLoaded() const;

    void update(const std::vector<Immutable<style::LayerProperties>>& visibleLayers,
                bool needsRendering,
                bool needsRelayout,
                const TileParameters&,
                const style::Source::Impl&,
                uint16_t tileSize,
                Range<uint8_t> zoomRange,
                std::optional<LatLngBounds> bounds,
                std::function<std::unique_ptr<Tile>(const OverscaledTileID&, TileObserver*)> createTile,
                const Tileset* warmingTileset = nullptr);

    const std::map<UnwrappedTileID, std::reference_wrapper<Tile>>& getRenderedTiles() const { return renderedTiles; }
    /// The tiles the last update left out for building none of the layers
    const std::vector<UnwrappedTileID>& getEmptyTileIDs() const { return emptyTileIDs; }
    Tile* getTile(const OverscaledTileID&);
    const Tile* getRenderedTile(const UnwrappedTileID&) const;

    void handleWrapJump(float lng);

    std::unordered_map<std::string, std::vector<Feature>> queryRenderedFeatures(
        const ScreenLineString& geometry,
        const TransformState& transformState,
        const std::unordered_map<std::string, const RenderLayer*>&,
        const RenderedQueryOptions& options,
        const GlobalStateMap* globalState,
        const mat4& projMatrix,
        const mln::SourceFeatureState& featureState) const;

    std::vector<Feature> querySourceFeatures(const SourceQueryOptions&, const GlobalStateMap*) const;

    void setCacheEnabled(bool);
    void reduceMemoryUse();

    void setObserver(TileObserver*);
    void dumpDebugLogs() const;

    const std::map<OverscaledTileID, std::unique_ptr<Tile>>& getTiles() const { return tiles; }
    /// Tiles that left the cover, kept for when it comes back to them.
    const TileCache& getCache() const { return cache; }
    void clearAll();

    void updateFadingTiles();
    bool hasFadingTiles() const { return fadingTiles; }

private:
    void addRenderTile(const UnwrappedTileID& tileID, Tile& tile);

    // Proof of concept, see TileWarmingOptions: requests for the tiles the camera is heading for.
    // Nothing is decoded or held; the response goes to the file source's cache.
    struct Warming {
        std::unique_ptr<AsyncRequest> request;
        TimePoint started;
    };
    void updateWarming(const TileParameters&,
                       const style::Source::Impl&,
                       uint16_t tileSize,
                       Range<uint8_t> zoomRange,
                       const util::TileCoverParameters& viewCover,
                       const std::vector<OverscaledTileID>& idealTiles,
                       const Tileset*);
    /// keepViewCount: only the requests ahead are let go; the view's waiting tiles stay counted
    void cancelWarming(bool keepViewCount = false);
    void onWarmed(const CanonicalTileID&, const Response&);
    std::map<CanonicalTileID, Warming> warming;
    // The last tiles asked for ahead, so none is asked for twice in a row
    std::set<CanonicalTileID> warmed;
    std::deque<CanonicalTileID> warmedOrder;
    /// Those of `warmed` the view has since come to (counted once, for TileWarmingStats)
    std::set<CanonicalTileID> warmedUsed;
    // Tiles of the view whose request ahead arrived while they waited for it: made again at the
    // next update, so that they read the cache
    std::set<CanonicalTileID> warmedInView;
    std::shared_ptr<TileWarmingShared> warmingShared;
    // This update's: the camera is moving, and where it is heading these tiles are in view
    bool cameraHeading = false;
    std::set<CanonicalTileID> aheadIDs;
    // Tiles that came into view on their way out of it, not asked for (holdBackLeaving)
    std::set<CanonicalTileID> heldBack;
    std::optional<TimePoint> statsUpdated;
    // Tiles of the view waiting for their data at the last update, as counted into warmingShared
    std::size_t viewPending = 0;

    std::map<OverscaledTileID, std::unique_ptr<Tile>> tiles;
    TileCache cache;

    std::map<UnwrappedTileID, std::reference_wrapper<Tile>> renderedTiles; // Sorted by tile id.
    std::vector<UnwrappedTileID> emptyTileIDs;
    TileObserver* observer = nullptr;

    float prevLng = 0;

    bool fadingTiles = false;
    bool cacheEnabled = true;
};

} // namespace mln
