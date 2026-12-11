#pragma once

#include <mln/actor/scheduler.hpp>
#include <mln/map/mode.hpp>
#include <mln/tile/tile_id.hpp>
#include <mln/tile/tile_observer.hpp>
#include <mln/util/mat4.hpp>
#include <mln/util/geo.hpp>
#include <mln/util/geojson.hpp>
#include <mln/util/feature.hpp>
#include <mln/style/source_impl.hpp>
#include <mln/style/layer_properties.hpp>

#include <map>
#include <memory>
#include <unordered_map>
#include <vector>

namespace mln {

class CollisionIndex;
class ImageManager;
class ImageSourceRenderData;
class PaintParameters;
class RenderedQueryOptions;
class RenderItem;
class RenderLayer;
class RenderSourceObserver;
class RenderTile;
class Scheduler;
class SourceQueryOptions;
class Tile;
class TileParameters;
class TransformParameters;
class TransformState;
class UpdateParameters;

namespace gfx {
class UploadPass;
} // namespace gfx

class SourcePrepareParameters {
public:
    const TransformParameters& transform;
    const MapDebugOptions& debugOptions;
    const ImageManager& imageManager;
    const std::string sourceName;
};

using RenderTiles = std::shared_ptr<const std::vector<std::reference_wrapper<const RenderTile>>>;

class RenderSource : protected TileObserver {
public:
    static std::unique_ptr<RenderSource> create(const Immutable<style::Source::Impl>&, const TaggedScheduler&);
    ~RenderSource() override;

    const std::string& getId() const;

    bool isEnabled() const;
    virtual bool isLoaded() const = 0;

    virtual void update(Immutable<style::Source::Impl>,
                        const std::vector<Immutable<style::LayerProperties>>&,
                        bool needsRendering,
                        bool needsRelayout,
                        const TileParameters&) = 0;
    // Note: calling of this method might reset the contained render data.
    virtual std::unique_ptr<RenderItem> createRenderItem() = 0;
    // Creates the render data to be passed to the render item.
    virtual void prepare(const SourcePrepareParameters&) = 0;
    virtual void updateFadingTiles() = 0;
    virtual bool hasFadingTiles() const = 0;
    // If supported, returns a shared list of RenderTiles, sorted by tile id and
    // excluding tiles hold for fade; returns nullptr otherwise.
    virtual RenderTiles getRenderTiles() const { return nullptr; }
    // If supported, returns a shared list of RenderTiles, sorted in opposite y
    // position, so tiles with overlapping symbols are drawn on top of each other,
    // with lower symbols being drawn on top of higher symbols; returns nullptr otherwise.
    virtual RenderTiles getRenderTilesSortedByYPosition() const { return nullptr; }
    // If supported, returns pointer to image data; returns nullptr otherwise.
    virtual const ImageSourceRenderData* getImageRenderData() const { return nullptr; }
    virtual const Tile* getRenderedTile(const UnwrappedTileID&) const { return nullptr; }
    virtual Immutable<std::vector<RenderTile>> getRawRenderTiles() const;
    /// The tiles left out of the cover for building none of the layers (TileParameters::leaveOutEmptyTiles),
    /// empty for every layer though not among the render tiles.
    virtual const std::vector<UnwrappedTileID>& getEmptyTileIDs() const;

    virtual std::unordered_map<std::string, std::vector<Feature>> queryRenderedFeatures(
        const ScreenLineString& geometry,
        const TransformState& transformState,
        const std::unordered_map<std::string, const RenderLayer*>& layers,
        const RenderedQueryOptions& options,
        const GlobalStateMap* globalState,
        const mat4& projMatrix) const = 0;

    virtual std::vector<Feature> querySourceFeatures(const SourceQueryOptions&, const GlobalStateMap*) const = 0;

    virtual FeatureExtensionValue queryFeatureExtensions(const Feature&,
                                                         const std::string&,
                                                         const std::string&,
                                                         const std::optional<std::map<std::string, Value>>&) const {
        return {};
    }

    virtual void setFeatureState(const std::optional<std::string>&, const std::string&, const FeatureState&) {}

    /// Goes up each time a feature state change reaches the source's tiles.
    virtual uint64_t getFeatureStateVersion() const { return 0; }

    virtual void getFeatureState(FeatureState&, const std::optional<std::string>&, const std::string&) const {}

    virtual void removeFeatureState(const std::optional<std::string>&,
                                    const std::optional<std::string>&,
                                    const std::optional<std::string>&) {}

    virtual void setCacheEnabled(bool) {}

    virtual void setFastPFOREnabled(bool) {}

    virtual void reduceMemoryUse() = 0;

    virtual void dumpDebugLogs() const = 0;

    virtual uint8_t getMaxZoom() const;

    /// The tile size the source selects tiles with, which decides the zoom its cover lands on.
    /// Not necessarily the size its tiles decode to.
    virtual uint16_t getTileSize() const;

    void setObserver(RenderSourceObserver*);

    Immutable<style::Source::Impl> baseImpl;

protected:
    RenderSource(Immutable<style::Source::Impl>);
    RenderSourceObserver* observer;

    bool enabled = false;

    void onTileChanged(Tile&) override;
    void onTileError(Tile&, std::exception_ptr) final;
    void onTileAction(OverscaledTileID, std::string, TileOperation) override;
    void onSymbolError(const std::string&) override;
};

} // namespace mln
