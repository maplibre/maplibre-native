#include <mln/renderer/query.hpp>
#include <mln/renderer/tile_parameters.hpp>
#include <mln/style/sources/geojson_source.hpp>
#include <mln/tile/geojson_tile.hpp>
#include <mln/tile/geojson_tile_data.hpp>
#include <mln/util/instrumentation.hpp>
#include <utility>

namespace mln {

using TileFeatures = style::GeoJSONData::TileFeatures;

GeoJSONTile::GeoJSONTile(const OverscaledTileID& overscaledTileID,
                         std::string sourceID_,
                         const TileParameters& parameters,
                         std::shared_ptr<style::GeoJSONData> data_,
                         TileObserver* observer_)
    : GeometryTile(overscaledTileID, std::move(sourceID_), parameters, observer_) {
    updateData(std::move(data_), false /*needsRelayout*/, parameters.isUpdateSynchronous);
}

void GeoJSONTile::updateData(std::shared_ptr<style::GeoJSONData> data_, bool needsRelayout, bool runSynchronously) {
    MLN_TRACE_FUNC();

    const auto request = ++tileDataRequest;
    data = std::move(data_);
    if (!data) {
        awaitingTileData = false;
        if (workerNeedsData) {
            // Complete the layout with the last rendered features, or an empty tile
            // if the first request was cancelled before it rendered.
            const auto* renderedData = getData();
            workerNeedsData = false;
            setData(renderedData ? renderedData->clone() : nullptr);
        }
        return;
    }

    if (needsRelayout) {
        reset();
        workerNeedsData = true;
    }
    // An older layout can finish while the new tile data is still being fetched.
    awaitingTileData = true;
    data->getTile(
        id.canonical,
        [this, self = weakFactory.makeWeakPtr(), request](TileFeatures features) {
            if (auto guard = self.lock(); self && tileDataRequest == request) {
                awaitingTileData = false;
                workerNeedsData = false;
                setData(std::make_unique<GeoJSONTileData>(std::move(features)));
            }
        },
        runSynchronously);
}

void GeoJSONTile::querySourceFeatures(std::vector<Feature>& result,
                                      const SourceQueryOptions& options,
                                      const GlobalStateMap* globalState) {
    MLN_TRACE_FUNC();

    // Ignore the sourceLayer, there is only one
    if (auto tileData = getData()) {
        if (auto layer = tileData->getLayer({})) {
            auto featureCount = layer->featureCount();
            for (std::size_t i = 0; i < featureCount; i++) {
                auto feature = layer->getFeature(i);

                // Apply filter, if any
                if (options.filter && !(*options.filter)(style::expression::EvaluationContext{
                                          static_cast<float>(this->id.overscaledZ), feature.get()}
                                                             .withGlobalState(globalState))) {
                    continue;
                }

                result.push_back(convertFeature(*feature, id.canonical));
            }
        }
    }
}

} // namespace mln
