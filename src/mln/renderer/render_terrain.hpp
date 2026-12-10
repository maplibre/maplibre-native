#pragma once

#include <mln/map/mode.hpp>
#include <mln/style/terrain_impl.hpp>
#include <mln/util/immutable.hpp>
#include <mln/util/image.hpp>
#include <mln/tile/tile_id.hpp>
#include <mln/util/color.hpp>
#include <mln/util/constants.hpp>
#include <mln/gfx/vertex_buffer.hpp>
#include <mln/gfx/index_buffer.hpp>
#include <mln/gfx/index_vector.hpp>
#include <mln/renderer/terrain_cache_policy.hpp>
#include <mln/renderer/texture_pool.hpp>
#include <mln/renderer/terrain_elevation_index.hpp>
#include <mln/util/mat4.hpp>
#include <mln/util/geo.hpp>
#include <mln/util/geometry.hpp>
#include <mln/util/tileset.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <memory>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <optional>
#include <functional>
#include <vector>
#include <cstdint>
#include <unordered_map>

namespace mln {

class LatLng;
class TransformState;
class UpdateParameters;
class RenderSource;
class PaintParameters;
class RenderTree;
class LayerGroupBase;
class TerrainLayerTweaker;
class DEMData;
using LayerGroupBasePtr = std::shared_ptr<LayerGroupBase>;
using UniqueChangeRequestVec = std::vector<std::unique_ptr<class ChangeRequest>>;

namespace gfx {
class Context;
class Drawable;
class ShaderRegistry;
class Texture2D;
} // namespace gfx

#if MLN_RENDER_BACKEND_OPENGL
namespace gl {
class Texture2DArray;
} // namespace gl
#endif

/**
 * @brief Manages 3D terrain rendering using DEM (Digital Elevation Model) data
 *
 * RenderTerrain is responsible for:
 * - Loading and caching DEM tiles from raster-dem sources
 * - Generating and caching terrain mesh geometry
 * - Providing elevation lookups for any coordinate
 * - Managing GPU resources for terrain rendering
 */
class RenderTerrain {
public:
    RenderTerrain(Immutable<style::Terrain::Impl>);
    ~RenderTerrain();

    /// The terrain mesh (and drape render target) tile set, computed as an
    /// elevation-aware, LOD-based ideal cover directly from the transform - like
    /// maplibre-gl-js `coveringTiles({tileSize: 512, terrain})` - rather than
    /// from the DEM source's loaded render tiles. This matters for sparse DEMs
    /// (e.g. mapterhorn), where high-zoom tiles 404 and native falls back to a
    /// lower-zoom DEM tile: deriving the mesh cover from that fallback set would
    /// drag the drape resolution down with it (large low-zoom drape targets =
    /// blurry roads) and leave uncovered areas as skirt until the DEM loads. The
    /// mesh cover instead stays at the view's ideal zoom; the DEM/drape textures
    /// fall back to ancestors per tile while exact tiles load. Needs the DEM
    /// source, so it is a member (not static). Returns {} when there is none.
    std::set<UnwrappedTileID> computeMeshCover(const TransformState& state,
                                               const std::shared_ptr<UpdateParameters>& updateParameters) const;

    /// Zoom levels the terrain mesh goes past the DEM source's maxzoom at most, in the modes whose
    /// TerrainLoadBudget::meshTargetZoom stops short of util::DEFAULT_MAX_ZOOM.
    static constexpr uint8_t maxMeshOverzoomLevels = 3;

    /// The deepest zoom of the terrain mesh over a DEM whose maxzoom is `demMaxZoom`: the load
    /// mode's TerrainLoadBudget::meshTargetZoom, never shallower than the DEM. A target of
    /// util::DEFAULT_MAX_ZOOM (Quality and Balanced) follows the view, as maplibre-gl-js's TerrainSourceCache
    /// does (to z22, clamping only the DEM lookup); a lower one goes at most
    /// maxMeshOverzoomLevels past the DEM. A mesh tile past the DEM samples its DEM ancestor
    /// through a sub-tile offset.
    static constexpr uint8_t meshMaxZoom(TerrainLoadMode mode, uint8_t demMaxZoom) {
        const uint8_t target = terrainLoadBudget(mode).meshTargetZoom;
        const int maxLevels = target >= util::DEFAULT_MAX_ZOOM ? target : static_cast<int>(maxMeshOverzoomLevels);
        const int levels = std::clamp(target - demMaxZoom, 0, maxLevels);
        return static_cast<uint8_t>(demMaxZoom + levels);
    }

    /// {scale, x offset, y offset} mapping a position in `tile` (0..EXTENT) into normalized
    /// coordinates (0..1) of `demTile`, the tile itself or an ancestor: u = x * scale + x offset.
    /// A tile past the DEM's maxzoom, or still waiting for its own DEM, takes the sub-square of
    /// an ancestor this way; it is the start of the demCoords the terrain mesh and the elevated
    /// layers hand to get_elevation().
    static std::array<float, 3> demTileMapping(const CanonicalTileID& tile, const CanonicalTileID& demTile);

    /// The point the mesh-tile cap measures distance from, in normalized web-mercator [0, 1]:
    /// the ground under the camera (the map centre when the map is not tilted).
    static std::array<double, 2> meshTileCapOrigin(const TransformState& state);

    /// How many of the cover's finest tiles nearest the camera get a full-size drape target in a
    /// view that keeps moving, and the most that have one at once in any view.
    static constexpr size_t fullSizeDrapeNearest = 16;
    static constexpr size_t fullSizeDrapeMax = 24;

    /// The tiles of the cover that get a full-size drape target (1024 px, four times the memory of
    /// the half-size one every other tile has): the `nearest` tiles of the cover's finest zoom
    /// nearest `origin` (the ground under the camera, where it is magnified most), and then,
    /// nearest first, those of `hadFullSize` (tiles that have one now, of any zoom) until
    /// `fullSizeDrapeMax` are full size. A full-size target is therefore taken away only when
    /// that many nearer tiles displace it: replacing a target re-bakes the tile, and a view that
    /// pans over the rank boundary, or whose finest zoom changes as one tile appears or leaves,
    /// would otherwise swap the same targets back and forth.
    static std::set<UnwrappedTileID> fullSizeDrapeTilesOf(const std::set<UnwrappedTileID>& cover,
                                                          const std::array<double, 2>& origin,
                                                          const std::set<UnwrappedTileID>& hadFullSize,
                                                          size_t nearest = fullSizeDrapeNearest);

    /// What the drape pool is asked for in a frame.
    struct DrapeSizes {
        /// The tiles that get full-size targets (fullSizeDrapeTilesOf).
        std::set<UnwrappedTileID> fullSizeTiles;
        /// How many existing targets may change size (TexturePool::createRenderTargets); 0 = all.
        size_t maxResizes = 0;
    };

    /// The sizes of the drape targets for a frame of a map in `mode`, given the tiles that have a
    /// full-size target now and the load mode's cap on drape re-renders (`drapeCap`, <= 0 for none).
    /// A map that keeps moving keeps its targets steady: the earlier sizes count, and the cap
    /// paces the swaps, the rest following on the repaints it asks for. A still (a Static or Tile
    /// map) has no earlier frame to keep steady and no later one to finish deferred swaps, even on
    /// a renderer that drew other views before: it is decided from scratch, the nearest
    /// `fullSizeDrapeMax` tiles of the finest zoom at once, and every swap is made in the frame.
    static DrapeSizes drapeSizesFor(MapMode mode,
                                    int drapeCap,
                                    const std::set<UnwrappedTileID>& cover,
                                    const std::array<double, 2>& origin,
                                    const std::set<UnwrappedTileID>& hadFullSize);

    /// Whether a source leaves out the tiles that build none of its layers (on by default); a test
    /// turns it off to compare what it leaves out.
    static void setLeaveOutEmptyTilesForTesting(bool leaveOut);
    static bool leavesOutEmptyTiles();

    /// The cover with a one-ring dilation: every 8-neighbour of a tile, at that tile's zoom,
    /// except one that lies over, or under, a tile the cover already has (whatever its zoom).
    static std::set<UnwrappedTileID> dilateCover(const std::set<UnwrappedTileID>& cover);

    /// The `maxTiles` tiles whose centres lie nearest `origin` (normalized web-mercator), or all
    /// of them when there are no more than that or `maxTiles` is 0. computeMeshCover applies it
    /// with the frame's mesh-tile cap (meshTileCap), after coarsenFarMeshTiles.
    static std::set<UnwrappedTileID> nearestMeshTiles(std::set<UnwrappedTileID> tiles,
                                                      size_t maxTiles,
                                                      const std::array<double, 2>& origin);

    /// How much shallower than the zoom it was given coarsenFarMeshTiles may make a tile while far
    /// tiles that cannot merge are left to drop: two levels, a drape four times coarser than the
    /// view asked for. A camera on the ground with a wide field of view (a photo preview at a
    /// person's eye) has a cover of over a hundred tiles; merging without a limit took the ground
    /// in front of the camera from zoom 20 to the DEM's zoom 13, one drape texel over meters of
    /// the slope there, to keep tiles thousands of kilometers away.
    static constexpr uint8_t maxCoarseningLevels = 2;

    /// While there are more than `maxTiles` tiles (0: no limit), the group of sibling tiles
    /// farthest from `origin` gives way to its parent, never shallower than `minZoom`. Only
    /// siblings with nothing deeper inside merge, so detail goes first in the distance, where a
    /// tile covers little of the screen, and the tiles still cover all the ground they did.
    /// Whatever is still over `maxTiles`, nearestMeshTiles drops. The tile holding `origin` never
    /// gives way to a parent shallower than `originMinZoom` (meshZoomForEveryDEMPixel). When the
    /// cover also holds tiles at or below `minZoom`, which cannot merge, no tile goes more than
    /// `maxCoarseningLevels` shallower than the zoom it was given: those tiles lie beyond the
    /// deeper ones, so merging on would only blur the ground nearest the camera to keep far ground
    /// that covers little of the screen.
    static std::set<UnwrappedTileID> coarsenFarMeshTiles(std::set<UnwrappedTileID> tiles,
                                                         size_t maxTiles,
                                                         uint8_t minZoom,
                                                         const std::array<double, 2>& origin,
                                                         uint8_t originMinZoom = 0);

    /// The shallowest mesh zoom, up to `meshMaxZoom`, at which the mesh has a vertex for every
    /// pixel of a DEM of `demTileSize` px tiles that ends at `demMaxZoom`. At the DEM's own zoom a
    /// 256 px DEM tile has two pixels to each of the mesh's 128 cells, so the mesh skips every
    /// other height and can stand a meter or more off the height getElevation reads there.
    static uint8_t meshZoomForEveryDEMPixel(uint8_t demMaxZoom, uint16_t demTileSize, uint8_t meshMaxZoom);

    /// Tiles a source may cover per tile of the mesh-tile cap (TileParameters::coverTileLimit).
    static constexpr size_t sourceTilesPerMeshTile = 4;

    /// The most mesh tiles a frame may have (computeMeshCover; 0 = no limit): `modeCap`
    /// (TerrainLoadBudget::maxMeshTiles), or twice that for a view whose cover has one zoom
    /// (`oneZoom`: no level of detail, the pitch at or under the threshold) and whose top edge is
    /// on the ground (`pitch` plus half of `fieldOfView`, in radians, short of the horizon). The
    /// cap is for the far tiles a steep pitch or a wide field of view pulls in; such a view has
    /// none, and every tile dropped from it is a hole on screen. Twice the cap holds a phone's
    /// view at every pitch up to the threshold (68 tiles at most); a wider frame, or a wide field
    /// of view short of the horizon, can still need more and lose its farthest tiles.
    static size_t meshTileCap(size_t modeCap, double pitch, double fieldOfView, bool oneZoom);

    /// How far below its min zoom a source still covers the ground (TileParameters::coverMinZoomReach).
    /// The default level of detail puts ground at a zoom about one and a half below the scale it
    /// is drawn at, so with a reach of two a source ends about where the ground is drawn one and
    /// a half zooms under the source's min zoom. A reach of one ends it in view at a pitch of 65
    /// degrees when the map is at the source's min zoom.
    static std::optional<uint8_t> sourceMinZoomReach();
    /// Whether a source ends there (on by default); a test turns it off to cover all the ground
    /// in view.
    static void setSourcesEndBelowMinZoomForTesting(bool end);

    /// Resolve the DEM render source from the orchestrator if not yet bound.
    /// Renderer::Impl::render calls this before building the frame's drape-target
    /// pool from computeMeshCover: the source is otherwise first bound inside
    /// update(), which runs after the pool is built, so the FIRST frame after a
    /// style (re)load computed an empty cover -> zero drape targets -> update()
    /// created no terrain drawables -> terrain rendered nothing. Continuous
    /// rendering hid this (frame 2 recovers); single-frame still renders - the
    /// render tests - stayed blank.
    void prepareSource(class RenderOrchestrator& orchestrator);

    /// Cache the mesh cover Renderer::Impl computed for this frame, so update()
    /// meshes exactly the tile set the drape-target pool was built from, and does
    /// not compute it again. A set that differed from the pool's would miss the
    /// getRenderTarget() lookup for each tile the pool lacks, and those tiles
    /// would get no terrain drawable.
    void setFrameMeshCover(std::set<UnwrappedTileID> cover) { frameMeshCover = std::move(cover); }

    /**
     * @brief Update terrain rendering (create/update drawables)
     * @param orchestrator Render orchestrator for accessing render sources
     * @param shaders Shader registry for getting terrain shader
     * @param context Graphics context for creating drawables and layer groups
     * @param state Transform state
     * @param updateParameters Update parameters
     * @param renderTree Render tree
     * @param changes Vector to collect change requests
     */
    void update(class RenderOrchestrator& orchestrator,
                gfx::ShaderRegistry& shaders,
                gfx::Context& context,
                const TexturePool& texturePool,
                const TransformState& state,
                const std::shared_ptr<UpdateParameters>& updateParameters,
                const RenderTree& renderTree,
                UniqueChangeRequestVec& changes);

    /**
     * @brief Move tile-local coordinates outside [0, EXTENT) onto the neighbouring tile
     *
     * Geometry that crosses a tile edge - a label placed along a line, or a map centre
     * near a boundary - asks for elevation beyond the tile it started in. Clamping such a
     * coordinate to the tile edge answers with the wrong elevation and looks plausible;
     * resolving it to the tile that actually contains the point does not. Mirrors
     * maplibre-gl-js `OverscaledTileID.normalizeCoordinates` (#7040).
     *
     * @param tileID [in,out] the tile the coordinates are relative to; replaced by the tile
     *               that contains them, wrapping around the antimeridian
     * @param x [in,out] x relative to the tile, may start outside [0, EXTENT)
     * @param y [in,out] y relative to the tile, may start outside [0, EXTENT)
     * @return false when the point lies past a pole, where there is no tile to resolve to
     */
    static bool normalizeTileCoordinates(UnwrappedTileID& tileID, float& x, float& y);

    /// Overrides the DEM texture cache cap (default 96) for every RenderTerrain, so a test can
    /// reach the eviction with a few tiles. Pass 0 to restore the default.
    static void setMaxDEMTexturesForTesting(size_t cap);

    /// Drops the mesh tiles `keep` returns false for, after the cap, so a test can leave the mesh
    /// a frontier. An empty function (the default) keeps them all.
    static void setMeshCoverFilterForTesting(std::function<bool(const UnwrappedTileID&)> keep);

    /// Which edges of `tile` have another tile of `cover` beside them, as a mask: north 1, east 2,
    /// south 4, west 8. The neighbor may be of the same zoom, a coarser tile that contains the
    /// adjacent area, or any finer tile that touches the edge. TerrainSkirtLength::Shared hangs
    /// a skirt on these edges only.
    static uint8_t skirtEdges(const UnwrappedTileID& tile, const std::set<UnwrappedTileID>& cover);

    /**
     * @brief Get elevation at a specific tile coordinate
     * @param tileID The tile containing the coordinate
     * @param x X coordinate within the tile, may be outside [0, EXTENT)
     * @param y Y coordinate within the tile, may be outside [0, EXTENT)
     * @return Elevation in meters (or 0 if no DEM data available)
     */
    float getElevation(const UnwrappedTileID& tileID, float x, float y) const;

    /**
     * @brief Get elevation with exaggeration applied
     * @param tileID The tile containing the coordinate
     * @param x X coordinate within the tile
     * @param y Y coordinate within the tile
     * @return Elevation in meters with exaggeration multiplier applied
     */
    float getElevationWithExaggeration(const UnwrappedTileID& tileID, float x, float y) const;

    /**
     * @brief Exaggerated height (metres) of the rendered terrain surface at a geographic
     * coordinate, sampled from the deepest loaded DEM tile that contains it: rendered tiles and
     * the ancestors retained for elevation lookups alike, so a point outside the rendered cover
     * still reads its height. Render-thread only.
     *
     * @param latLng the position to sample
     * @param from if given, set to the loaded DEM tile the height was read from
     * @return nullopt when terrain is off or no loaded DEM tile covers the point yet
     */
    std::optional<double> getElevationForLatLng(const LatLng& latLng, UnwrappedTileID* from = nullptr) const;

    /**
     * @brief Coordinate of the draped surface under a screen pixel (y-down view pixels, as
     * rendered-feature queries use). The pixel's view ray is marched from just below the camera
     * down to sea level, sampling the terrain height at each candidate plane, and the first
     * crossing (the nearest surface, so a ridge in front wins) is bisected. Inverse of
     * Map::pixelForLatLng(latLng, elevation). Samples the height copy (getElevationIndex), so it
     * answers as Map::latLngForPixelOnTerrain does. nullopt without terrain or loaded heights,
     * without a camera altitude, when the camera is inside the terrain, or when the ray never meets
     * the surface.
     */
    std::optional<LatLng> pickLatLng(const TransformState& state, const ScreenCoordinate& pixel) const;

    /**
     * @brief Bring the map side's copy of the terrain heights (getElevationIndex) up to date.
     * Cheap when nothing changed: it rebuilds only when the loaded DEM tiles, the mesh tiles drawn
     * or the exaggeration differ from the last call, copying just the DEM tiles it has not copied
     * before, and drops the copy while terrain is off. Render-thread only.
     * @return true when getElevationIndex changed, so the map needs the new one
     */
    bool updateElevationIndex();

    /// The map side's copy of the terrain heights, as of the last updateElevationIndex; null while
    /// terrain is off or no DEM tile is loaded.
    const std::shared_ptr<const TerrainElevationIndex>& getElevationIndex() const { return elevationIndex; }

    /// Zoom levels of already-loaded DEM ancestors kept above the cover
    /// (TileParameters::retainAncestorLevels). The cover follows the declared maxzoom (16 with
    /// overzoom), while layers can draw from tiles as shallow as ~z9 (far-field distance LOD,
    /// low-maxzoom sources), so reach eight levels up; none is requested for it.
    static constexpr uint8_t demAncestorLevels = 8;

    /**
     * @brief Per-tile elevation sampler for CPU-side symbol projection (line-placed labels):
     * tile-local point -> exaggerated metres, from the DEM tile covering `tileID` or its
     * closest loaded ancestor, and for points past that DEM tile's edge from the neighbouring one
     * (getElevation). Where neither has loaded (a tile shallower than the DEM cover), from the
     * deepest loaded tile under each point, through the height copy. Valid for the current frame
     * only. nullopt without DEM data.
     */
    std::optional<std::function<float(const Point<float>&)>> elevationSampler(const UnwrappedTileID& tileID) const;

    /**
     * @brief Get the terrain exaggeration multiplier
     */
    float getExaggeration() const;

    /**
     * @brief The map's distance haze (Map::setTerrainHaze) as of the last update; range 0 is none
     */
    const Color& getHazeColor() const { return hazeColor; }
    float getHazeRange() const { return hazeRange; }

    /// The distance haze as the shaders take it in this view: the color, premultiplied and clear
    /// when there is no haze, and the ramp, haze = clamp(ramp[0] - ramp[1] / view depth, 0, 1)^2.
    struct Haze {
        Color color;
        std::array<float, 2> ramp{{0.0f, 0.0f}};
    };
    Haze getHaze(const TransformState& state) const;

    /**
     * @brief Get the source ID providing DEM data
     */
    const std::string& getSourceID() const;

    /**
     * @brief Check if terrain is enabled and has DEM data
     */
    bool isEnabled() const;

    /**
     * @brief Remove the terrain's mesh layer group from the orchestrator.
     *
     * Must be queued (and the changes processed) before this RenderTerrain is
     * destroyed. activateLayerGroup() registers the mesh layer group with the
     * orchestrator, which then holds its own reference; dropping RenderTerrain
     * alone leaves that group behind, so the orchestrator keeps drawing an
     * orphaned terrain surface (a second, floating terrain layer appears after
     * the user toggles 3D terrain off and back on).
     */
    void deactivate(UniqueChangeRequestVec& changes);

    /**
     * @brief Get the DEM unpack vector for the source's raster-dem encoding
     */
    const std::array<float, 4>& getDEMUnpackVector() const { return demUnpackVector; }

    /**
     * @brief {scale, x offset, y offset, DEM dim} mapping a terrain drawable's
     * tile-local position (0..EXTENT) into its bound DEM texture's normalized
     * space, for the shader's get_elevation() (see the demCoords built in update)
     */
    /// The edges a tile's skirt hangs from (skirtEdges): all four unless the map's skirt setting
    /// is TerrainSkirtLength::Shared.
    float getDrawableSkirtEdges(const OverscaledTileID& tileID) const {
        const auto it = skirtEdgeMasks.find(tileID);
        return it != skirtEdgeMasks.end() ? static_cast<float>(it->second) : 15.0f;
    }

    std::array<float, 4> getDrawableDemCoords(const OverscaledTileID& tileID) const {
        const auto it = drawableDemCoords.find(tileID);
        return it != drawableDemCoords.end()
                   ? it->second
                   : std::array<float, 4>{{1.0f / util::EXTENT, 0.0f, 0.0f, static_cast<float>(demDim)}};
    }

    /**
     * @brief Per-tile DEM binding data for layers that sample elevation in their
     * vertex shaders (the native analog of maplibre-gl-js terrain.getTerrainData)
     */
    struct TerrainData {
        std::shared_ptr<gfx::Texture2D> demTexture;
        /// scale and x/y offset mapping tile-local coordinates (0..EXTENT) of the
        /// requested tile into normalized coordinates (0..1) of the DEM tile
        std::array<float, 4> demCoords;
        float demDim;
    };

    /**
     * @brief Get the DEM texture and coordinate mapping covering the given tile,
     * from the matching DEM tile or its closest available ancestor. A tile with no
     * DEM tile of its own or above it, as when the DEM is more detailed than the tile's
     * source, is covered by the DEM tiles loaded under it (see finerDEMTexture).
     */
    std::optional<TerrainData> getTerrainData(const UnwrappedTileID&, gfx::Context&);

    /// A DEM tile and where it sits, for composeDEM
    struct DEMPiece {
        UnwrappedTileID id;
        const DEMData* data;
    };

    /// Starts a DEM frame as update() does, with `tiles` as what the DEM source holds, so a test can
    /// drive getTerrainData without a map. The data must outlive this object.
    void startDEMFrameForTesting(gfx::Context&, std::vector<DEMPiece> tiles);

    /**
     * @brief The DEM image of `tileID` put together from DEM tiles deeper than it (`pieces`, in any
     * order; a deeper one wins where they overlap) over `ancestor`, a shallower tile that
     * covers it whole, or 0 m without one. Each texel of the tile takes the height at its middle as the
     * mesh reads it, from the finer tile or else the ancestor: decoded, interpolated in metres and packed
     * again, since the packed Terrain-RGB or Terrarium bytes cannot be averaged. Tiles of another size
     * than `dim` are left out.
     */
    static PremultipliedImage composeDEM(const UnwrappedTileID& tileID,
                                         int32_t dim,
                                         Tileset::RasterEncoding encoding,
                                         const std::vector<DEMPiece>& pieces,
                                         const DEMPiece* ancestor);

    /**
     * @brief A 1x1 DEM texture of 0 m bound when no DEM tile is available, so shaders
     * that declare the DEM sampler always have a valid binding. The texel is the one that
     * decodes to 0 m under the unpack vector in force (the encoding of the DEM tiles loaded
     * so far): an all-zero texel would decode to minus the vector's offset, 10 km or 32 km
     * below sea level.
     */
    const std::shared_ptr<gfx::Texture2D>& getPlaceholderDEMTexture(gfx::Context&);

    /**
     * @brief Get the terrain implementation
     */
    const Immutable<style::Terrain::Impl>& getImpl() const { return impl; }
    void setImpl(Immutable<style::Terrain::Impl> impl_) {
        impl = std::move(impl_);
        depthDirty = true;
    }
    /// Whether anything is held that was built from DEM tiles
    bool holdsDEMData() const { return !demTextures.empty() || !elevationGrids.empty(); }

    /**
     * @brief Get the terrain mesh for a specific tile
     *
     * Returns a cached mesh or generates a new one. The mesh is a regular grid
     * that will be displaced by DEM data in the vertex shader.
     *
     * @param tileID The tile ID (unused currently - same mesh for all tiles)
     * @return Pointer to vertex buffer and index buffer
     */
    struct TerrainMesh {
        std::shared_ptr<gfx::VertexBuffer<float>> vertexBuffer;
        std::shared_ptr<gfx::IndexBuffer> indexBuffer;
        size_t vertexCount;
        size_t indexCount;
        std::vector<int16_t> vertices; // Raw vertex data (x, y pairs as short2)
        // One immutable index vector and uploaded GPU buffer shared by all surface/depth tiles.
        gfx::IndexVectorBasePtr indices;
    };

    const TerrainMesh& getMesh(gfx::Context& context);

    /// Mesh used by the instanced depth pass. Aliased to the full terrain mesh for now;
    /// the coarser depth-only mesh optimization from the source PR can be pulled separately.
    const TerrainMesh& getDepthMesh(gfx::Context& context);

    /**
     * @brief Get the layer group for terrain drawables
     */
    const LayerGroupBasePtr& getLayerGroup() const { return layerGroup; }

    /**
     * @brief Render the terrain depth pass: the terrain meshes drawn with the
     * depth-packing shader into a viewport-sized render target, sampled by the
     * symbol shaders for occlusion (maplibre-gl-js calculate_visibility)
     */
    void renderDepth(RenderOrchestrator&, const RenderTree&, PaintParameters&);

    /**
     * @brief Ensure the depth render target exists for this frame's size.
     *
     * Must run before the upload phase so the symbol tweaker binds the real
     * depth texture rather than the far-plane placeholder; renderDepth then
     * renders into it later the same frame, before the symbols draw.
     */
    void prepareDepthTarget(PaintParameters&);

    /// The packed-RGBA terrain depth texture for the current frame, or a 1x1
    /// far-plane placeholder while the depth pass has not rendered yet
    const std::shared_ptr<gfx::Texture2D>& getDepthTexture(gfx::Context&);

    /// The depth texture once the depth pass has drawn into a target of `size`, else null. A custom
    /// layer is handed this rather than getDepthTexture(), which may still return the 1x1 far-plane
    /// placeholder, and for which no backend texture exists before the first draw.
    gfx::Texture2D* getDrawnDepthTexture(gfx::Context&, const Size& size);

    /// Layer group holding the terrain depth-pass drawables (not part of the
    /// orchestrator; rendered only by renderDepth)
    const LayerGroupBasePtr& getDepthLayerGroup() const { return depthLayerGroup; }

    /**
     * @brief Get the terrain layer tweaker
     */
    TerrainLayerTweaker* getTweaker() const { return tweaker.get(); }

    // Immutable terrain configuration
    Immutable<style::Terrain::Impl> impl;

private:
    /**
     * @brief Generate terrain mesh geometry
     *
     * Creates a regular grid mesh (default 128x128) with border frames
     * to prevent stitching artifacts between tiles.
     */
    void generateMesh(gfx::Context& context);

    /**
     * @brief Activate or deactivate the layer group
     */
    void activateLayerGroup(bool activate, UniqueChangeRequestVec& changes);

    // Terrain mesh (shared across all tiles)
    std::optional<TerrainMesh> mesh;
    // The skirt setting the cached mesh was built with. update() drops the mesh and every
    // tile drawable built from it when the map's setting no longer matches.
    TerrainSkirtLength meshSkirtLength = TerrainSkirtLength::Auto;
    // The map's distance haze, taken from each update for the tweaker.
    Color hazeColor;
    float hazeRange = 0.0f;

    // Layer group for terrain drawables
    LayerGroupBasePtr layerGroup;

    // Layer group and viewport-sized target for the terrain depth pass
    LayerGroupBasePtr depthLayerGroup;
    std::shared_ptr<RenderTarget> depthRenderTarget;
    // The depth pass output only changes when the camera moves or the terrain mesh
    // set changes, so it is re-rendered only then (as maplibre-gl-js's maybeDrawDepth
    // does) instead of every frame. depthDirty is set when depth drawables are added
    // or removed; lastDepthProjMatrix detects camera movement.
    bool depthDirty = true;
    // Of maxCompositesMadePerFrame. Declared here to fill the padding after depthDirty.
    uint32_t compositesMadeThisFrame = 0;
    std::optional<mat4> lastDepthProjMatrix;
    // The group the depth target currently holds; re-attached (and the pass re-run) only when
    // the target or the group is new, not on every frame
    const LayerGroupBase* depthLayerGroupAttached = nullptr;
    // See getDepthTexture
    std::shared_ptr<gfx::Texture2D> placeholderDepthTexture;

    // Terrain layer tweaker for UBO updates
    std::unique_ptr<TerrainLayerTweaker> tweaker;

    // Mesh drawables by tile, with the DEM they were built on (tier: 0 = placeholder/flat,
    // 1 = ancestor fallback, 2 = own DEM, plus that DEM's zoom); a drawable is replaced
    // whenever terrain::shouldRebind says a better DEM can be bound - a higher tier, or a
    // deeper ancestor within the fallback tier - or terrain::drapeTextureReplaced says the
    // tile's drape target was replaced (it changed size) and so has a new texture
    std::unordered_map<OverscaledTileID, terrain::DEMBinding> tilesWithDrawables;

    // Per-drawable scale/offset into the bound DEM texture ({1,0,0,0} unless
    // an ancestor tile's DEM is bound); read by the terrain layer tweaker
    std::map<OverscaledTileID, std::array<float, 4>> drawableDemCoords;
    // skirtEdges of each tile of this frame's mesh cover, filled for TerrainSkirtLength::Shared only
    std::map<OverscaledTileID, uint8_t> skirtEdgeMasks;
#if MLN_RENDER_BACKEND_OPENGL
    // Per-tile demTextureArray layer (own or ancestor DEM), -1 when the tile has no packed DEM;
    // feeds the instanced depth pass (see rebuildInstancedDepthDrawable / depthInstances).
    std::map<OverscaledTileID, float> drawableDemLayer;
#endif

    // Mesh resolution (grid cells per side)
    static constexpr size_t MESH_SIZE = TerrainElevationIndex::meshCells;

    // Log the camera eye's clearance over the rendered terrain (throttled), so tests can report
    // when the sea-level-anchored camera dips below terrain (TERRAIN.md Phase 4). See the .cpp.
    void logAboveGroundMargin(const TransformState& state);
    double lastAboveGroundLog = 0.0;
    static constexpr double kAboveGroundLogInterval = 0.25; // seconds
    // Only log when the eye is within this clearance of the terrain (or below it); above this,
    // stay silent to keep normal viewing noise-free. Also filters DEM-miss (groundM==0) rows.
    static constexpr double kAboveGroundAlertM = 1000.0; // metres

    // The mesh-tile cap now comes from the per-map TerrainLoadMode
    // (TerrainLoadBudget::maxMeshTiles) rather than a single constant, so Quality keeps a long
    // terrain render distance while Balanced/Performance trade it for frame time. See
    // computeMeshCover.

    // Cached DEM source
    RenderSource* demSource = nullptr;
    /// Mesh cover for the current frame, set by Renderer::Impl before the drape
    /// target pool is built; consumed (and cleared) by update()
    std::optional<std::set<UnwrappedTileID>> frameMeshCover;

    // DEM decode vector for the source's encoding (default: Mapbox Terrain-RGB)
    std::array<float, 4> demUnpackVector = {{6553.6f, 25.6f, 0.1f, 10000.0f}};
    // The encoding demUnpackVector decodes; the placeholder DEM texel follows it
    Tileset::RasterEncoding demEncoding = Tileset::RasterEncoding::Mapbox;

    // DEM tile inner dimension (e.g. 256/512), source-constant; rides in
    // dem_coords.w so the shader's get_elevation() knows the texel grid
    int32_t demDim = 0;

    // DEM textures by tile, for elevation sampling by non-draped layers
    struct DEMTextureEntry {
        std::shared_ptr<gfx::Texture2D> texture;
        int32_t dim;
        uint64_t lastUsed = 0;
        // DEMData::getBorderRevision() of the image the texture holds
        uint32_t borderRevision = 0;
        // The DEM data the texture was made from. Only compared, never read: the source may have
        // dropped the tile by the time a layer asks for the texture.
        const DEMData* data = nullptr;
        // demUpdateCounter of the last frame an elevated layer (symbol, circle, heatmap,
        // fill-extrusion) bound this texture through getTerrainData. Mutable because that
        // lookup is const and runs after update(), in the frame's draw.
        mutable uint64_t sampledAt = 0;
    };
    std::map<UnwrappedTileID, DEMTextureEntry> demTextures;

    // A DEM texture for a tile that is shallower than the DEM tiles loaded under it, put together
    // from them (finerDEMTexture). An elevated layer binds one DEM texture per tile, so a tile whose
    // source stops at zoom 12 over a DEM that goes on to zoom 13 has no texture of its own to bind.
    struct DEMComposite {
        std::shared_ptr<gfx::Texture2D> texture;
        int32_t dim = 0;
        // The DEM data it was made from (DEMTextureEntry::data), to tell when one of them changes
        struct Source {
            UnwrappedTileID id;
            const DEMData* data;
        };
        std::vector<Source> sources;
        // demUpdateCounter of the last frame an elevated layer bound it
        uint64_t sampledAt = 0;
    };
    std::map<UnwrappedTileID, DEMComposite> demComposites;
    // Empty outside tests (startDEMFrameForTesting)
    std::vector<DEMPiece> demTilesForTesting;
    // What every DEM frame starts with
    void beginDEMFrame();
    // The most put-together textures kept (about 1 MB each); the ones bound longest ago go first
    static constexpr size_t maxDEMComposites = 32;
    // How many are made in one frame (one is a few milliseconds of CPU and a 1 MB upload); the
    // rest keep the texture they have, or the ancestor's, for a frame or two
    static constexpr uint32_t maxCompositesMadePerFrame = 1;
    DEMComposite* finerDEMTexture(const UnwrappedTileID& tileID,
                                  gfx::Context& context,
                                  const UnwrappedTileID* ancestorID);
    // Retention cap for demTextures (~1MB per 514x514 DEM texture); entries not
    // used in the current frame are evicted least-recently-used first beyond
    // this, preventing unbounded growth while browsing (previously reached 2GB+)
    static constexpr size_t defaultMaxDEMTextures = 96;
    uint64_t demUpdateCounter = 0;

    /// Per-tile height copies behind elevationIndex, kept across rebuilds so a new tile set
    /// copies only its new tiles. `source` identifies the DEM the copy was taken from, and
    /// `borderRevision` its border then: a neighbour that loads later backfills the border in
    /// place, which the pointer cannot show, and the copy reads the border near the tile's edge.
    struct ElevationGridCopy {
        const DEMData* source = nullptr;
        uint32_t borderRevision = 0;
        std::shared_ptr<const TerrainElevationIndex::Grid> grid;

        bool isCopyOf(const DEMData* dem) const;
    };
    std::unordered_map<UnwrappedTileID, ElevationGridCopy> elevationGrids;
    /// The tiles of the last mesh cover update() drew, whose ground elevationIndex answers
    std::vector<UnwrappedTileID> drawnMeshTiles;
    std::shared_ptr<const TerrainElevationIndex> elevationIndex;

#if MLN_RENDER_BACKEND_OPENGL
    // OpenGL-only: the same DEM tiles packed into one GL_TEXTURE_2D_ARRAY so the
    // depth pass (and later the surface pass) can sample a per-instance layer in a
    // single instanced draw instead of one draw per tile. Populated alongside the
    // per-tile textures above (which remain the source of truth for CPU elevation
    // and non-instanced sampling); a simple free-list recycles layer slots as tiles
    // come and go. The array holds a layer per mesh tile of the largest cover the load mode can
    // hold (twice its cap, see meshTileCap), and at least minDEMArrayLayers, so a mesh tile is not
    // left without a layer, and so without depth. A switch to a larger load mode remakes the array.
    static constexpr uint32_t minDEMArrayLayers = 64;
    uint32_t maxDEMArrayLayers = minDEMArrayLayers;
    std::unique_ptr<gl::Texture2DArray> demTextureArray;
    std::map<UnwrappedTileID, uint32_t> demArrayLayer; // tile -> array layer index
    std::vector<uint32_t> demArrayFreeLayers;          // recycled layer slots
    uint32_t demArrayNextLayer = 0;                    // next never-used slot
    void packDEMArrayLayer(gfx::Context&, const UnwrappedTileID&, const DEMData&);
    void freeDEMArrayLayer(const UnwrappedTileID&);

    // Instanced depth pass: one draw covers every mesh tile, sampling each tile's DEM from
    // its demTextureArray layer (see terrain_depth.vertex / TerrainDepthInstanceUBO). Rebuilt
    // when the tile set changes; the per-instance transform matrix is refreshed every frame in
    // updateInstancedDepthUBO (renderDepth), since it depends on the camera.
    // The uniform block holds at most this many instances, so a larger tile set is drawn in
    // several instanced drawables of up to this many each (one uniform buffer per drawable).
    static constexpr uint32_t maxDepthInstances = 64; // must match TERRAIN_MAX_INSTANCES in shader
    struct DepthInstance {
        OverscaledTileID tileID;
        std::array<float, 4> demCoords; // scale, x/y offset, dem_dim (.w)
        float demLayer;                 // demTextureArray layer for this tile (own or ancestor)
        float skirtEdges;
    };
    std::vector<DepthInstance> depthInstances; // current tile set, index == a_instance / gl_InstanceID
    std::size_t depthInstanceSignature = 0;    // hash of the tile set the instanced drawable was built for
    static constexpr std::string_view depthDrawableNamePrefix = "terrain-depth-instanced-";
    std::vector<gfx::UniformBufferPtr>
        depthInstanceUBOs; // TerrainDepthInstanceUBO[64] per drawable, refreshed per frame
    void rebuildInstancedDepthDrawable(gfx::Context&, gfx::ShaderRegistry&);
    void updateInstancedDepthUBO(PaintParameters&);
#endif

    // See getPlaceholderDEMTexture
    std::shared_ptr<gfx::Texture2D> placeholderDEMTexture;
    // The encoding the placeholder's texel is for
    Tileset::RasterEncoding placeholderDEMEncoding = Tileset::RasterEncoding::Mapbox;

    /// The DEM texture a mesh tile with no DEM of its own or of an ancestor is drawn on: a coarse
    /// surface that updateGroundPlaceholders spans across the ground around the tile. Drawn at sea
    /// level, a far tile of hilly ground still on its way left the sky showing above it. The texture
    /// changes in place as the ground around does, so the tile's drawable keeps it until the tile's
    /// own or an ancestor's DEM arrives.
    const std::shared_ptr<gfx::Texture2D>& groundPlaceholderTexture(gfx::Context&, const UnwrappedTileID&);
    /// Drops the placeholders of tiles no longer drawn on one, and spans each other across the
    /// loaded DEM at five points along each of its edges, so it meets the ground drawn there. An
    /// edge point with none stands at the mean of the tile's others; a tile with none at all at the
    /// mean of the waiting tiles around it that have a height, so a stretch of waiting tiles stands
    /// at the height of the ground at its edge; otherwise at nearbyDEMHeight.
    void updateGroundPlaceholders();
    /// The middle of the range of the loaded DEM inside a tile's ancestors up to three zoom levels
    /// above it, or 0. Not further: the z0 range spans every place the map has been, so a view
    /// reached by a jump from the Alps would stand at 2.6 km, over the camera.
    double nearbyDEMHeight(const UnwrappedTileID&) const;
    /// Pixels a side of a placeholder DEM, which rides in the tile's dem coordinates for get_elevation
    static constexpr int placeholderGrid = 8;
    struct GroundPlaceholder {
        std::shared_ptr<gfx::Texture2D> texture;
        /// The texture's image, to tell when it changes
        std::vector<uint8_t> image;
    };
    /// By mesh tile, for the tiles drawn on one
    std::unordered_map<UnwrappedTileID, GroundPlaceholder> groundPlaceholders;

    // Layer index (terrain renders early in 3D pass, use negative index)
    static constexpr int32_t TERRAIN_LAYER_INDEX = -1000;

    /**
     * @brief Create a DEM texture from DEMData
     * @param context Graphics context
     * @param demData DEM elevation data
     * @return Shared pointer to created texture
     */
    std::shared_ptr<gfx::Texture2D> createDEMTexture(gfx::Context& context, const DEMData& demData);

    /**
     * @brief Create a terrain drawable for a specific tile
     * @param context Graphics context
     * @param shaders Shader registry
     * @param tileID Tile ID for this drawable
     * @param demTexture DEM texture for elevation data
     * @return Unique pointer to created drawable
     */
    std::unique_ptr<gfx::Drawable> createDrawableForTile(gfx::Context& context,
                                                         gfx::ShaderRegistry& shaders,
                                                         const OverscaledTileID& tileID,
                                                         std::shared_ptr<gfx::Texture2D> demTexture,
                                                         std::shared_ptr<gfx::Texture2D> mapTexture,
                                                         bool depthPass = false);
};

} // namespace mln
