#pragma once

#include <mln/tile/tile_id.hpp>
#include <mln/tile/tile_necessity.hpp>
#include <mln/util/range.hpp>

#include <map>
#include <optional>
#include <tuple>
#include <type_traits>
#include <unordered_set>
#include <utility>
#include <vector>

namespace mln {
namespace algorithm {

namespace detail {
/// A tile of updateRenderables' prefetched tiles, with its ID. Declared here rather than in the
/// function, so that its name and the names of the containers of it stay short.
template <typename Tile>
struct PrefetchedEntry {
    OverscaledTileID id;
    Tile* tile;
};
} // namespace detail

template <typename GetTileFn,
          typename CreateTileFn,
          typename RetainTileFn,
          typename RenderTileFn,
          typename IdealTileIDs,
          typename PrefetchedTileMap>
void updateRenderables(GetTileFn getTile,
                       CreateTileFn createTile,
                       RetainTileFn retainTile,
                       RenderTileFn renderTile,
                       const IdealTileIDs& idealTileIDs,
                       const PrefetchedTileMap& prefetchedTiles,
                       const Range<uint8_t>& zoomRange,
                       const std::optional<uint8_t>& maxParentOverscaleFactor = std::nullopt) {
    std::unordered_set<OverscaledTileID> checked;

    // The renderable tiles of `prefetchedTiles` by the tiles they lie under, so that finding the
    // ones under an ideal tile takes a lookup, not a walk of every tile there is. Built when a
    // first ideal tile finds nothing else to draw: with an elevation source over steep ground, a
    // few thousand ideal tiles are waiting to load against several thousand tiles held, and the
    // walk per ideal tile was 90 s of one CPU core on the phone. Candidates stay in the order of
    // the tile map, and a tile created during the update is added where it is renderable.
    using PrefetchedTile =
        std::remove_pointer_t<decltype(std::declval<const PrefetchedTileMap&>().begin()->second.get())>;
    using Prefetched = detail::PrefetchedEntry<PrefetchedTile>;
    using UnderKey = std::tuple<int16_t, uint8_t, uint32_t, uint32_t>;
    std::map<UnderKey, std::vector<Prefetched>> prefetchedUnder;
    bool prefetchedIndexed = false;
    const auto indexPrefetched = [&](const OverscaledTileID& id, PrefetchedTile* tile) {
        const auto& c = id.canonical;
        if (!tile->isRenderable() || c.z > zoomRange.max) return;
        // Under tile `a` at every zoom up to its own: it is a child of the tile at its own zoom
        // when it is an overscaled one, and of every zoom-0 tile.
        for (uint8_t a = 0; a <= c.z; ++a) {
            const auto shift = static_cast<uint32_t>(c.z - a);
            prefetchedUnder[{id.wrap, a, c.x >> shift, c.y >> shift}].push_back({id, tile});
        }
    };
    const auto createAndIndex = [&](const OverscaledTileID& id) {
        auto* created = createTile(id);
        if (created && prefetchedIndexed) indexPrefetched(id, created);
        return created;
    };

    bool covered = false;
    bool parentOrChildTileFound = false;
    int32_t overscaledZ = 0;

    // for (all in the set of ideal tiles of the source) {
    for (const auto& idealDataTileID : idealTileIDs) {
        assert(idealDataTileID.canonical.z >= zoomRange.min);
        assert(idealDataTileID.canonical.z <= zoomRange.max);
        assert(idealDataTileID.overscaledZ >= idealDataTileID.canonical.z);

        const UnwrappedTileID idealRenderTileID = idealDataTileID.toUnwrapped();
        auto tile = getTile(idealDataTileID);
        if (!tile) {
            tile = createAndIndex(idealDataTileID);
            // For source types where TileJSON.bounds is set, tiles outside the
            // bounds are not created
            if (tile == nullptr) {
                continue;
            }
        }

        // if (source has the tile and bucket is loaded) {
        if (tile->isRenderable()) {
            retainTile(*tile, TileNecessity::Required);
            renderTile(idealRenderTileID, *tile);
        } else {
            // We are now attempting to load child and parent tiles.
            bool parentHasTriedOptional = tile->hasTriedCache();
            bool parentIsLoaded = tile->isLoaded();

            // The tile isn't loaded yet, but retain it anyway because it's an ideal tile.
            retainTile(*tile, TileNecessity::Required);
            covered = true;
            parentOrChildTileFound = false;
            overscaledZ = idealDataTileID.overscaledZ + 1;
            if (std::cmp_greater(overscaledZ, zoomRange.max)) {
                // We're looking for an overzoomed child tile.
                const auto childDataTileID = idealDataTileID.scaledTo(overscaledZ);
                tile = getTile(childDataTileID);
                if (tile && tile->isRenderable()) {
                    retainTile(*tile, TileNecessity::Optional);
                    renderTile(idealRenderTileID, *tile);
                    parentOrChildTileFound = true;
                } else {
                    covered = false;
                }
            } else {
                // Check all four actual child tiles.
                for (const auto& childTileID : idealDataTileID.canonical.children()) {
                    const OverscaledTileID childDataTileID(overscaledZ, idealRenderTileID.wrap, childTileID);
                    tile = getTile(childDataTileID);
                    if (tile && tile->isRenderable()) {
                        retainTile(*tile, TileNecessity::Optional);
                        renderTile(childDataTileID.toUnwrapped(), *tile);
                        parentOrChildTileFound = true;
                    } else {
                        // At least one child tile doesn't exist, so we are
                        // going to look for parents as well.
                        covered = false;
                    }
                }
            }

            if (!covered) {
                // We couldn't find child tiles that entirely cover the ideal tile.
                for (overscaledZ = idealDataTileID.overscaledZ - 1; std::cmp_greater_equal(overscaledZ, zoomRange.min);
                     --overscaledZ) {
                    const auto parentDataTileID = idealDataTileID.scaledTo(overscaledZ);

                    // Request / render parent tile only if it's overscale
                    // factor is less than defined maximum.
                    if (maxParentOverscaleFactor &&
                        (idealDataTileID.overscaledZ - overscaledZ) > *maxParentOverscaleFactor) {
                        break;
                    }

                    if (checked.find(parentDataTileID) != checked.end()) {
                        // Break parent tile ascent, this route has been checked
                        // by another child tile before.
                        break;
                    } else {
                        checked.emplace(parentDataTileID);
                    }

                    tile = getTile(parentDataTileID);
                    if (!tile && (parentHasTriedOptional || parentIsLoaded)) {
                        tile = createAndIndex(parentDataTileID);
                    }

                    if (tile) {
                        if (!parentIsLoaded) {
                            // We haven't completed loading the child, so we
                            // only do an optional (cache) request in an attempt
                            // to quickly load data that we can show.
                            retainTile(*tile, TileNecessity::Optional);
                        } else {
                            // Now that we've checked the child and know for
                            // sure that we can't load it, we attempt to load
                            // the parent from the network.
                            retainTile(*tile, TileNecessity::Required);
                        }

                        // Save the current values, since they're the parent of
                        // the next iteration of the parent tile ascent loop.
                        parentHasTriedOptional = tile->hasTriedCache();
                        parentIsLoaded = tile->isLoaded();

                        if (tile->isRenderable()) {
                            renderTile(parentDataTileID.toUnwrapped(), *tile);
                            parentOrChildTileFound = true;
                            // Break parent tile ascent, since we found one.
                            break;
                        }
                    }
                }

                if (!parentOrChildTileFound) {
                    // Reuse prefetched tiles in order to avoid empty screen
                    if (!prefetchedIndexed) {
                        prefetchedIndexed = true;
                        for (const auto& prefetchedTileEntry : prefetchedTiles) {
                            indexPrefetched(prefetchedTileEntry.first, prefetchedTileEntry.second.get());
                        }
                    }
                    const auto under = prefetchedUnder.find({idealDataTileID.wrap,
                                                             idealDataTileID.canonical.z,
                                                             idealDataTileID.canonical.x,
                                                             idealDataTileID.canonical.y});
                    if (under != prefetchedUnder.end()) {
                        for (const auto& candidate : under->second) {
                            const UnwrappedTileID prefetchedRenderTileID = candidate.id.toUnwrapped();
                            if (candidate.tile->isRenderable() && candidate.id.canonical.z <= zoomRange.max &&
                                candidate.id.isChildOf(idealDataTileID)) {
                                retainTile(*candidate.tile, TileNecessity::Optional);
                                renderTile(prefetchedRenderTileID, *candidate.tile);
                            }
                        }
                    }
                }
            }
        }
    }
}

} // namespace algorithm
} // namespace mln
