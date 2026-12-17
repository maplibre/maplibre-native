#pragma once

#include <mln/tile/geometry_tile.hpp>
#include <mln/util/feature.hpp>

#include <cstdint>

namespace mln {
namespace style {
class GeoJSONData;
} // namespace style

class TileParameters;

// NOTE: Any derived class must invalidate `weakFactory` in the destructor
class GeoJSONTile final : public GeometryTile {
public:
    GeoJSONTile(const OverscaledTileID&,
                std::string sourceID,
                const TileParameters&,
                std::shared_ptr<style::GeoJSONData>,
                TileObserver* observer = nullptr);

    void updateData(std::shared_ptr<style::GeoJSONData> data, bool needsRelayout, bool runSynchronously);

    bool isComplete() const override { return !awaitingTileData && GeometryTile::isComplete(); }

    void querySourceFeatures(std::vector<Feature>& result,
                             const SourceQueryOptions&,
                             const GlobalStateMap* globalState) override;

private:
    std::shared_ptr<style::GeoJSONData> data;
    bool workerNeedsData = true;
    bool awaitingTileData = false;
    std::uint64_t tileDataRequest = 0;
    mapbox::base::WeakPtrFactory<GeoJSONTile> weakFactory{this};
    // Do not add members here, see `WeakPtrFactory`
};

} // namespace mln
