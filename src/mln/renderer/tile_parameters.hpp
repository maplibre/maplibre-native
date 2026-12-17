#pragma once

#include <mln/actor/scheduler.hpp>
#include <mln/map/mode.hpp>
#include <mln/map/rendered_feature_properties.hpp>
#include <mln/util/feature.hpp>
#include <mln/tile/tile_id.hpp>
#include <mln/util/geo.hpp>

#include <array>
#include <memory>
#include <numbers>
#include <optional>
#include <vector>

#include <mapbox/std/weak.hpp>

namespace mln {

class TransformState;
class FileSource;
class AnnotationManager;
class ImageManager;
class GlyphManager;
class LayoutResourceManager;

namespace gfx {
class DynamicTextureAtlas;
using DynamicTextureAtlasPtr = std::shared_ptr<gfx::DynamicTextureAtlas>;
} // namespace gfx

namespace util {
class TileElevationProvider;
} // namespace util

class TileParameters {
public:
    const float pixelRatio;
    const MapDebugOptions debugOptions;
    const TransformState& transformState;
    std::shared_ptr<FileSource> fileSource;
    const MapMode mode;
    mapbox::base::WeakPtr<AnnotationManager> annotationManager;
    std::shared_ptr<ImageManager> imageManager;
    std::shared_ptr<GlyphManager> glyphManager;
    const uint8_t prefetchZoomDelta;
    TaggedScheduler threadPool;
    double tileLodMinRadius = 3;
    double tileLodScale = 1;
    double tileLodPitchThreshold = (60.0 / 180.0) * std::numbers::pi;
    double tileLodZoomShift = 0;
    TileLodMode tileLodMode = TileLodMode::Default;
    gfx::DynamicTextureAtlasPtr dynamicTextureAtlas;
    std::shared_ptr<const GlobalStateMap> globalState = nullptr;
    /// Terrain elevation for the tile cover; null when there is no terrain, which
    /// leaves the cover flat. See util::TileElevationProvider.
    const util::TileElevationProvider* elevationProvider = nullptr;
    /// Where the distance-based level of detail measures from (normalized web-mercator), in place
    /// of the map centre; see util::TileCoverParameters::tileLodOrigin.
    std::optional<std::array<double, 2>> tileLodOrigin = std::nullopt;
    bool isUpdateSynchronous = false;
    bool captureRenderedFeatures = false;
    /// Keep ancestors of the ideal cover, up to this many zoom levels, that are already loaded
    /// (in use or in the cache), never rendered and never requested. Used for the 3D-terrain DEM
    /// source so layers drawn from shallower tiles (overzoomed low-maxzoom sources, far-field
    /// distance LOD) can bind a DEM tile that covers them whole; where none has loaded,
    /// RenderTerrain::elevationSampler reads the deeper tiles point by point.
    uint8_t retainAncestorLevels = 0;
    /// With terrain on: the most tiles one source covers (ideal and prefetch covers each),
    /// keeping those nearest `coverTileLimitOrigin`. A source whose minzoom is deeper than the
    /// far field needs is covered at that minzoom to the horizon, thousands of tiles at a steep
    /// pitch however few the mesh draws there. 0 = no limit.
    size_t coverTileLimit = 0;
    /// Where coverTileLimit measures from (normalized web-mercator): the ground under the
    /// camera, RenderTerrain::meshTileCapOrigin, the same point the mesh-tile cap uses.
    std::array<double, 2> coverTileLimitOrigin{{0.0, 0.0}};
    /// For the terrain's DEM source: the tiles the terrain mesh is drawn for
    /// (RenderTerrain::computeMeshCover). The mesh draws each of its tiles from the DEM tile of
    /// the same id or the nearest loaded ancestor, so the source covers a tile only where it is one
    /// of those, or an ancestor of one. A tile of the cover that is neither, such as the many
    /// far tiles a ground-level view reaches to the horizon where the mesh is a few coarse tiles,
    /// holds its heights in memory and is never drawn. Null or empty = the whole cover.
    std::shared_ptr<const std::vector<UnwrappedTileID>> meshTiles{};
    /// Positions the source asks a tile for as well, wherever the view is: the ground under the
    /// camera's eye, which is often behind or below the view and so outside the frustum the cover
    /// is taken from, and the ground under the map's center, which a camera low over high ground
    /// cannot see but whose height the center clamp needs. Nothing is asked for where the cover
    /// already holds a tile over it.
    std::vector<LatLng> alsoCover{};
    /// With terrain on: leave out the tiles that build none of the source's layers, every layer being
    /// outside its zoom range for them (GeometryTile::setLayers). They draw nothing.
    bool leaveOutEmptyTiles = false;
    /// With terrain on: util::TileCoverParameters::minZoomReach for the source's covers.
    std::optional<uint8_t> coverMinZoomReach = std::nullopt;
    RenderedFeatureProperties renderedFeatureProperties = RenderedFeatureProperties::all();
    // Shared by the tiles of a map. A tile without one makes its own.
    std::shared_ptr<LayoutResourceManager> layoutResourceManager = nullptr;
};

} // namespace mln
