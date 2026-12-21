# Terrain Rendering

This document describes the 3D terrain rendering implementation for MapLibre Native.

## Continuing this work

- The reference implementation is upstream **maplibre-gl-js**; when in doubt,
  match its behaviour - it has been in production a long time. Key files:
  `src/render/terrain.ts`, `src/render/render_to_texture.ts` (render-to-texture
  draping), `src/geo/projection/covering_tiles.ts` (elevation-aware tile cover),
  `src/ui/camera.ts` (`_elevateCameraIfInsideTerrain`), and the terrain vertex
  prelude.
- Most development and testing has been on **Android / OpenGL**; the other
  renderers are implemented but far less exercised. Build a specific renderer
  flavour rather than `assembleDebug` (which fans out to every flavour and
  currently fails on WebGPU's Gradle config):
  - `cd platform/android && ./gradlew :MapLibreAndroidTestApp:installOpenglDebug -Pmaplibre.abis=<abi>`
    (`arm64-v8a` for a phone, `x86_64` for the emulator). `assembleOpenglDebug`
    builds without installing; `:MapLibreAndroid:assembleVulkanDebug` /
    `assembleMetalDebug` to check the other backends build.
- Android test activities (the five "3D Terrain" entries under `activity/style`,
  in the app's Style section; all five share the `TerrainTestOptions` overflow
  menu - see Performance below):
  - `TerrainActivity` - self-contained style with color-relief + hillshade over
    3D terrain (Matterhorn); a bright hypsometric colour ramp to show color-relief.
  - `TerrainVectorMapActivity` - a full-planet vector basemap (OpenFreeMap
    Liberty) draped over terrain, DEM/hillshade/terrain added at runtime.
  - `TerrainOsmRasterActivity` - OSM raster draped over terrain (Innsbruck);
    exercises the raster-draping cases.
  - `TerrainDebugTilesActivity` - the gl-js terrain debug-tiles style (numbered
    tiles over synthetic terrain), for comparing tile zoom / draping against
    gl-js.
  - `TerrainFlightActivity` - an automated FPV "drone" camera flight starting on
    the ground at Innsbruck and touring the surrounding Alps, sweeping a range of
    zoom / altitude / pitch / rotation over terrain (baked, elevation-planned
    path that stays above ground); useful for eyeballing draping, occlusion, and
    frame pacing in motion, especially with the rendering-stats HUD on.

## Overview

Terrain rendering enables draping the map over 3D elevation data from Digital Elevation Model (DEM) tiles. This feature provides a 3D visualization of geographic terrain with realistic elevation. The architecture follows maplibre-gl-js (`src/render/terrain.ts`, `src/render/render_to_texture.ts`).

## Features

- **All Backends**: OpenGL, Metal, Vulkan, and WebGPU
- **DEM Support**: raster-dem tiles in Mapbox Terrain-RGB or Terrarium encoding,
  decoded via the source's unpack vector like hillshade and color-relief
- **Layer Draping**: background, fill, line, raster, hillshade, and color-relief
  layers render into per-tile render targets draped over the terrain mesh
- **Elevated Layers**: symbol, circle, heatmap, and fill-extrusion layers sample the
  DEM in their vertex shaders and are displaced by the terrain elevation, on all four
  backends. The wall pattern of a patterned fill-extrusion is still shifted against
  maplibre-gl-js.
  **Heatmap caveat:** kernels are elevated by their centre only, and the colour-ramp
  composite is still a screen-space pass that draws over everything.
  **Circle and heatmap occlusion:** a circle or heatmap kernel whose centre is behind terrain is
  hidden, from the packed terrain depth texture in the vertex shader (`calculate_visibility`, as
  for symbols). maplibre-gl-js does this for circles but not for heatmap kernels, so the heatmap
  half goes past GL JS. All four backends.
- **Exaggeration**: styled vertical exaggeration multiplier (1.0 = true scale)
- **Shared Elevation Function**: a `get_elevation()` helper in every backend's
  shader prelude

## Style Configuration

### Basic Example

```json
{
  "version": 8,
  "sources": {
    "osm": {
      "type": "raster",
      "tiles": ["https://tile.openstreetmap.org/{z}/{x}/{y}.png"],
      "tileSize": 256,
      "maxzoom": 19,
      "attribution": "&copy; OpenStreetMap Contributors"
    },
    "terrainSource": {
      "type": "raster-dem",
      "url": "https://tiles.mapterhorn.com/tilejson.json"
    }
  },
  "terrain": {
    "source": "terrainSource",
    "exaggeration": 1.5
  },
  "layers": [
    {
      "id": "background",
      "type": "raster",
      "source": "osm"
    }
  ]
}
```

**Give the raster-dem source a `url`, not an inline `tiles` array.** The TileJSON
carries `encoding`, `tileSize` and `bounds`, and the source picks all three up; hand-
rolling them instead is the easiest way to get a blank map with no error in the log.
`tileSize` is the sharp edge - declaring 256 for a source that serves 512px tiles
meshes the cover at a shallower zoom than the DEM is loaded at, so mesh and DEM never
line up. This is the pattern the
[demo terrain tiles](https://github.com/maplibre/demotiles/tree/gh-pages/terrain-tiles#how-to-use-the-demo-terrain-tiles)
and every terrain test activity use.

Two DEM sources are used across this work:

| | coverage | encoding | tile size |
|---|---|---|---|
| [Mapterhorn](https://mapterhorn.com/data-access/) `tiles.mapterhorn.com/tilejson.json` | worldwide | terrarium | 512 |
| demotiles `demotiles.maplibre.org/terrain-tiles/tiles.json` | N047E011 only, to z12 | Terrain-RGB | 512 |

The Android test activities all use Mapterhorn, for planet-wide coverage to test
against. The demotiles DEM is the narrower option: it is fine around Innsbruck
(11.404, 47.265) and 404s everywhere else, even though its `tiles.json` advertises
worldwide `bounds`.

For the basemap, note that `demotiles.maplibre.org/tiles/{z}/{x}/{y}.png` does not
exist - that demotiles set is vector-only. Use OSM raster (above), or the full-planet
OpenFreeMap Liberty vector basemap (`TestStyles.OPENFREEMAP_LIBERTY`) that
`TerrainVectorMapActivity` drapes.

### Terrain Properties

| Property | Type | Default | Description |
|----------|------|---------|-------------|
| `source` | string | (required) | ID of a raster-dem source to use for terrain |
| `exaggeration` | number | 1.0 | Vertical exaggeration multiplier for elevation |

### Sharing a source between terrain and hillshade

maplibre-gl-js recommends giving terrain its own raster-dem source (even with
the same tile URLs as a hillshade/color-relief source) because gl-js keeps a
separate terrain source cache, and sharing one source between the terrain and
a hillshade layer makes two caches with different retention fight over one
tile set.

MapLibre Native does not have that constraint: there is exactly one tile
pyramid per style source, and terrain, hillshade, and color-relief consume the
same `RasterDEMTile`s and share the decoded DEM data, so sharing a source is
coherent and avoids downloading and decoding the tiles twice. A terrain-only
source (no layer attached) also works; the render orchestrator marks the
terrain's DEM source as needing rendering.

For styles that must also run on maplibre-gl-js, follow the gl-js
recommendation and declare separate sources; the test app examples do this.

## DEM Encoding

Terrain decodes elevations with the same per-source unpack vector used by the
hillshade and color-relief layers (`DEMData::getUnpackVector()`), so both
supported raster-dem encodings work:

- **Mapbox Terrain-RGB** (`"encoding": "mapbox"`, the default):
  `elevation = -10000 + ((R * 256 * 256 + G * 256 + B) * 0.1)`
- **Terrarium** (`"encoding": "terrarium"`):
  `elevation = (R * 256 + G + B / 256) - 32768`

Terrarium encodes "no data" as RGB(0, 0, 0), which decodes to -32768 m.
`DEMData::get()` reads that back as 0 rather than letting a void drag the tile's
elevation range - and the frustum test built on it - below the sea floor
(maplibre-gl-js #6982). The GPU decode in `get_elevation()` is unguarded, as it is
in gl-js, so a void still displaces the mesh; only the CPU-side range and elevation
queries are protected.

## Implementation Details

### Architecture

The terrain system consists of several key components:

1. **Style Configuration** (`style::Terrain`)
   - Parses terrain from style JSON
   - Stores source ID and exaggeration
   - Notifies observers of changes

2. **Render Manager** (`RenderTerrain`)
   - Generates terrain mesh geometry (128×128 grid)
   - Provides elevation lookups
   - Manages DEM source references

3. **Terrain Shaders** (`TerrainShader`, all four backends)
   - Vertex shader samples the DEM texture and displaces vertices by elevation
   - Fragment shader samples the draped render-to-texture map tile
   - Applies the styled exaggeration multiplier

4. **Render-to-Texture Draping** (`TexturePool`, `RenderTarget`)
   - Each terrain tile has a persistent render target; the orchestrator's draped
     layer groups render into every target their tiles overlap (they are not
     moved out of the orchestrator)
   - Targets are cleared to the map background color and carry depth **and
     stencil** attachments; every overlapping source tile is drawn and the layer
     groups' tile clipping masks resolve parent/child overlap
     (`PaintParameters::clipMatrixForTile` builds the masks with the drape
     placement)
   - A content-hash render cache (`RenderTarget::DrapeCoverage`) skips
     re-rendering a target whose draped content, zoom, and evaluated properties
     are unchanged, so panning does not re-render every drape every frame

5. **Terrain tile cover** (`RenderTerrain::expandToDeepestCover`,
   `util::frustumCull`, `DEMElevationProvider`)
   - Mesh tiles come from the DEM source's render tiles expanded to the ideal
     cover, then frustum-culled with each tile's DEM min/max elevation so
     relief facing the camera is kept and off-screen low-zoom tiles are dropped
   - The same elevation feeds `Frustum::intersectsElevated` in `util::tileCover`,
     so every source requests the tiles the terrain mesh needs

6. **Symbol occlusion** (`TerrainDepthShader`, `RenderTerrain::renderDepth`)
   - A depth pass of the terrain mesh is packed into an RGBA texture; symbol
     shaders fade labels that fall behind the terrain

7. **Elevated (non-draped) Layers** (`RenderTerrain::getTerrainData`)
   - Symbol, circle, and fill-extrusion tweakers bind the covering DEM tile's
     texture per drawable, with ancestor-tile fallback and a 1x1 placeholder
     when no tile is loaded. A tile shallower than the DEM tiles loaded under it
     (a label source that stops at zoom 12 over a DEM that goes to zoom 13) has
     none of its own, so a texture is put together from those DEM tiles, up to
     three zoom levels down (`RenderTerrain::finerDEMTexture`)
   - Their vertex shaders call the shared `get_elevation()` prelude helper,
     which does manual bilinear interpolation on DEM pixel centers using the
     2px backfilled tile border, matching maplibre-gl-js. The four corner texels are
     addressed exactly with `texelFetch` and an explicit clamp to `textureSize - 1`
     (gl-js #8145) rather than by normalised coordinates through a NEAREST sampler;
     the clamp is what keeps the 1x1 placeholder DEM in range, since an out-of-range
     `texelFetch` is undefined where the sampler's clamp-to-edge was not.

8. **CPU Elevation Queries** (`RenderTerrain::getElevation`)
   - DEM tile lookup with ancestor fallback and bilinear interpolation,
     mirroring maplibre-gl-js `Terrain.getDEMElevation`

### Key files

Not exhaustive - terrain touches many layers/shaders across four backends, and
the git history is the source of truth. The main pieces:

**Style:** `style/terrain.{hpp,cpp}`, `style/terrain_impl.hpp`,
`style/terrain_observer.hpp`, `style/conversion/terrain.{hpp,cpp}`.

**Rendering:**
- `renderer/render_terrain.{hpp,cpp}` - mesh generation, DEM caching, mesh tile
  cover, depth pass, elevation lookups
- `renderer/render_target.{hpp,cpp}`, `renderer/texture_pool.{hpp,cpp}` - drape
  render targets (depth+stencil), the content-hash render cache
- `renderer/dem_elevation_provider.{hpp,cpp}`, `util/tile_cover.*`,
  `util/bounding_volumes.*` - elevation-aware tile cover and frustum cull
- `renderer/paint_parameters.{hpp,cpp}` - drape clip-mask matrix
  (`clipMatrixForTile`)
- `renderer/layers/terrain_layer_tweaker.{hpp,cpp}` and the circle/symbol/
  fill-extrusion tweakers - per-drawable DEM binding and elevation
- `renderer/render_orchestrator.*`, `renderer/update_parameters.hpp` - integration

**Shaders:** `shaders/terrain*.glsl` and `shaders/terrain_depth*.glsl` (GL
sources), `shaders/{mtl,vulkan,webgpu}/terrain{,_depth}.*`, the shared
`get_elevation()` / `apply_drape_transform()` helpers in each backend's prelude,
`shaders/terrain_layer_ubo.hpp`, `shaders/manifest.json`.

**Build:** `bazel/core.bzl` and the top-level `CMakeLists.txt` both list terrain
sources explicitly - new `src/`/`include/` files must be added to both.

### Mesh Generation

Terrain uses a regular 128×128-quad grid mesh (129×129 = 16,641 vertices, 32,768 triangles):

- Vertices span from (0,0) to (EXTENT, EXTENT) where EXTENT = 8192
- Z coordinate (elevation) is 0 in mesh data
- Vertex shader displaces Z based on DEM sampling
- Mesh is shared across all tiles for efficiency

### Shader Integration

Every backend's shader prelude defines a shared elevation helper. Unlike
maplibre-gl-js (which uses global terrain uniforms), MapLibre Native carries the
DEM binding per drawable, so the values are passed as arguments:

```glsl
float ele = get_elevation(pos, u_dem, u_dem_coords, u_dem_unpack,
                          u_dem_dim, u_dem_exaggeration, u_dem_enabled);
```

Layers opt in by adding the `dem_*` fields to their drawable UBO, binding the
DEM texture in their layer tweaker via `RenderTerrain::getTerrainData()`, and
calling the helper in their vertex shader (see the circle, symbol, and
fill-extrusion layers for the pattern).

## Current Status

Implemented:

- Terrain shaders and registration for all four backends (OpenGL, Metal, Vulkan, WebGPU)
- DEM decoding via the source's unpack vector (Mapbox Terrain-RGB and Terrarium)
- Layer draping for background, fill, line, raster, hillshade, and color-relief,
  with depth+stencil attachments on the drape render targets. Every overlapping
  tile is drawn and the layer groups' tile clipping masks resolve parent/child
  overlap (gl-js `coordsAscending`), so a drape target is only ever empty when
  the source genuinely has no tile for it - no more black-while-panning.
- Elevation-aware tile cover: covering tiles are tested against the frustum with
  the height of their DEM, so relief leaning towards the camera is requested
  (`DEMData` min/max, `util::TileElevationProvider` / `DEMElevationProvider`,
  `Frustum::intersectsElevated`), and the terrain mesh is frustum-culled so a
  sparse DEM's low-zoom ancestor tiles are not meshed off-screen.
- Elevation for the non-draped layers: symbol (icon/SDF/text-and-icon), circle,
  heatmap, and fill-extrusion on all four backends, via the shared `get_elevation()`
  prelude helper and per-drawable DEM bindings
- `symbol-height-offset` and `symbol-height-anchor` (gl-js 6.6.0): each symbol's
  anchor is raised by its offset in meters. The offset may depend on the feature; it
  is evaluated at layout and carried per vertex (`a_height_offset`) and per symbol for
  placement. With the default `ground` anchor the offset is added to the terrain
  height under the symbol, as in the shader, the collision index and line labels;
  with `absolute` it is measured from sea level and the DEM is not sampled for that
  layer (the occlusion test against the terrain still applies). Collision debug boxes
  take a layer-wide offset only
- Style parsing of the `terrain` root property (`source`, `exaggeration`) per the
  style spec, with exaggeration applied as styled (1.0 = true scale)
- CPU elevation queries (`RenderTerrain::getElevation`) with DEM tile ancestor
  fallback and bilinear interpolation
- Line antialiasing gamma handled per drawable (1.0 when draped into a terrain
  render target, perspective ratio otherwise)
- Mesh skirts on all four backends: each tile edge is extruded into a curtain
  that hangs below the surface by `u_elevation_offset` (gl-js `u_ele_delta`),
  hiding the cracks/stitches between neighbouring tiles at different zoom
  levels. The skirt flag rides in the mesh vertex's z (native analog of gl-js
  `a_pos3d.z`); the terrain depth pass drops the skirts too so they occlude
  correctly. Skirts can be turned off per map with `Map::setTerrainSkirtLength`
  (`TerrainSkirtLength::Auto` / `None`; Android `MapLibreMap.setTerrainSkirtLength`,
  iOS and macOS `MLNMapView.terrainSkirtLength`),
  matching gl-js's `MapOptions.terrainSkirtLength`. `None` suits a transparent
  background, where the skirts would otherwise show as vertical artifacts, at the
  cost of visible stitches; it builds the bare grid rather than shortening the
  curtain, and changing it at runtime rebuilds the mesh and every tile drawable.
  Render tests `terrain/skirts-auto` and `terrain/skirts-none` select it through the
  `terrainSkirtLength` test-metadata field, but do **not** currently cover it - their
  baselines hold no terrain, so both render identically either way (see Testing).
- The terrain **mesh** vertex shader now samples the DEM through the shared
  `get_elevation()` prelude helper (backfilled 2px border, exact `texelFetch` +
  post-decode bilinear on pixel centres), the same path the elevated layers
  use, matching maplibre-gl-js
- Hillshade prepare-target lifetime fixed (no more OOM / monotonic GPU-memory
  growth while panning terrain with a hillshade layer - see Performance below)

## Backend parity (audited 2026-07-29, Android)

Terrain work has been developed and tested almost entirely on **OpenGL**. A first
audit against the other backends found the following. Only GL and Vulkan are
buildable/testable in this environment (Metal needs macOS; WebGPU builds via the
`webgpuDawn`/`webgpuWgpu` flavours but has not been run). The **Metal** column was
filled in by @daviani on an iPhone 16 Pro Max / iOS 26.6, built for device with
`--//:renderer=metal` ([#4190 review](https://github.com/maplibre/maplibre-native/pull/4190#issuecomment-5491176380)).

| | OpenGL | Vulkan | Metal | WebGPU |
|---|---|---|---|---|
| builds | yes | yes | **yes** (bazel, for device) | yes (Dawn) |
| terrain renders | yes | **yes, verified on device** | **yes, verified on device** | untested |
| terrain off->on (all 3 load modes) | yes | **yes, verified** | **yes** (via style JSON; load modes not separated) | untested |
| symbol occlusion | yes | same scheme as GL and Metal ([#4559](https://github.com/maplibre/maplibre-native/pull/4559)); shaders compile to SPIR-V, not yet re-checked on a device. The earlier "looks correct on device" was with the gl-js ramp of 500, which cannot fire at native's 1 px near plane | verified on the iOS simulator (2026-09-05) after scaling the fade ramp to native's 1 px near plane and packing the depth as exact base-256 digits | same scheme as GL and Metal ([#4559](https://github.com/maplibre/maplibre-native/pull/4559)); untested |
| **fill-extrusion elevation** | yes | **yes** (2026-08-01, render test pixel-matches the GL baseline) | **yes** (2026-08-02, shaders sample the DEM; CI confirmation pending) | yes |
| instanced depth pass | yes (GL-only by design) | n/a (per-tile path) | n/a | n/a |

**Fill-extrusion terrain elevation on Metal/Vulkan (history; both now fixed).** Metal and
Vulkan use the instanced fill-extrusion path
(`MLN_USE_FILL_EXTRUSION_INSTANCING = METAL || VULKAN`, from upstream `1b6ed35`
"Vulkan fill extrusion instancing" #4310). Its layout vertex is
`<pos, decimals_ed>` with no `centroid`, so those shaders never sample the DEM:
buildings render at sea level while the terrain is elevated, i.e. they float
above / sink below it. GL and WebGPU (non-instanced path) are correct.

**Not a recent regression.** Checked out `c2d28b9` (2026-07-21, "fix-terrain-3d-memory-leak")
and built the Vulkan flavour: buildings float there too. That commit already has
Vulkan on the instanced path with no `get_elevation` in its FE shader, so the gap
dates from whenever Vulkan moved onto that path (`1b6ed35`, #4310) - not from any
of this session's terrain work.

**An attempted fix was reverted (`5864482` -> `fbf87d9`).** Adding `centroid` to
the instanced layout vertex changed its stride from 8 to 12 bytes and broke the
Vulkan instance/SSBO buffer outright - fill-extrusion stopped rendering
altogether (no extrusions with terrain on OR off; a colour diagnostic in the
shader emitted no fragments at all). Reverting restored the buildings, verified
on device.

**Second attempt, also reverted - the real trigger is the sampler, not the
stride.** A follow-up tried elevation *without* touching the instance record:
sample the DEM at each vertex's own outline position (`p1`/`p2`, already in the
shader), leaving `OutlineInstance` at 8 bytes. Buildings disappeared again,
exactly as before. Since that change altered no stride, the common factor across
both failures is **declaring a `sampler2D` in the plain instanced Vulkan FE
shader** (`DRAWABLE_IMAGE_SET_INDEX` binding 0) plus registering a `TextureInfo`
for it. The instanced path evidently has no image descriptor set bound for that
drawable, so adding the binding breaks pipeline creation / the draw and nothing
renders.

**2026-08-01 - FIXED on Vulkan (render test passes against the GL baseline).**
Both prior failures are now fully explained; neither was the elevation maths:

1. **Vulkan binds drawable textures by texture-id slot, not TextureInfo order.**
   `vulkan::ImageDescriptorSet::update` uses the drawable texture array index as
   `dstBinding` and never consults `getSamplerLocation`. The attempts declared
   `dem_sampler` at GLSL `binding = 0` while the tweaker set the DEM at
   `idFillExtrusionDEMTexture` (= 1), so the sampler read the backend's dummy
   texture - which unpacks to a ~1.6e6 m elevation and moved every building out
   of the frustum. They were never "not rendering"; they were in orbit. The
   pattern shader only worked because `idFillExtrusionImageTexture` happens to
   be 0. The DEM sampler must be declared at `binding = 1`.
2. **The OutlineInstance SSBO is the bucket's shared vertex buffer, aliased.**
   `vulkan::Drawable::setSharedBuffers` binds the raw vertex buffer as the
   storage buffer - there is no repacking. The GLSL struct must match
   `FillExtrusionLayoutVertex` byte-for-byte. The centroid therefore packs two
   int16 into one 32-bit word exactly like `pos` (C++ 12 B == std430 stride
   12 B); an `ivec2` would std430-align to 8 and desync the stride - the actual
   failure mode of attempt one.

Implementation (all verified via `terrain/fill-extrusion` on the local Windows
Vulkan runner, pixel-matching the GL baseline): centroid added to the
instancing-path `FillExtrusionLayoutVertex` (8->12 B) and packed by the bucket
on both paths; roof shader samples the DEM at a per-vertex `in_centroid`
attribute (location 5); wall shader reads `centroid_pos` from the aliased
instance record; both declare `dem_sampler` at binding 1 with
`TextureInfo{1, idFillExtrusionDEMTexture}`; same base/height lift as GL
(including the 10 m basement drop gated on dem_enabled). The plain FE suite on
Vulkan: 28 passed, 1 failed (`fill-extrusion-pattern/tile-buffer`) - confirmed
failing identically on the pre-change build, pre-existing.

**2026-08-02 - Metal done too.** Metal respects TextureInfo/getSamplerLocation,
so none of the Vulkan binding trickery applies: the DEM is declared
`texture2d<float, access::sample> demTexture [[texture(0)]]` +
`sampler demSampler [[sampler(0)]]` on the vertex function (mtl::Texture2D::bind
binds to both stages), registered as `TextureInfo{0, idFillExtrusionDEMTexture}`.
The roof shader reads a new per-vertex `short2 centroid [[attribute(5)]]`
(`AttributeInfo{5, Short2, fillExtrusionUBOCount + 0, idFillExtrusionCentroid
VertexAttribute}` - same buffer index as pos/decimals_ed, since all three are
interleaved in the bucket's 12-byte shared vertex); the wall shader reads
`centroid_pos` from the aliased `OutlineInstance` record (synced in 62e1fdc).
Both apply the GL lift verbatim. `mtl::circle.hpp` is the precedent for a
vertex-stage DEM sampler on Metal, including the terrain-off case: the tweaker
only calls `setTexture` when `parameters.terrain` exists, and `get_elevation`
early-returns on `dem_enabled == 0`, so the declared-but-unbound argument is
never sampled.

*(Superseded by #5103: the pattern FE variants now elevate on every backend. Their wall
pattern is still shifted against maplibre-gl-js.)*

*(Historical analysis below, kept for the record.)*

**So the first thing to fix is the texture binding on instanced FE drawables**,
not the elevation maths. Check whether `FillExtrusionLayerTweaker`'s
`drawable.setTexture(..., idFillExtrusionDEMTexture)` actually reaches the
instanced drawables, and whether the Vulkan backend allocates an image
descriptor set for a drawable whose shader declares textures on that path
(`FillExtrusionInstancedShaderSource::textures` was empty before these
attempts - the pattern-instanced variant does have one, so compare against it).
Once a texture can be bound at all, either elevation approach (per-vertex
outline position, or a real centroid) becomes viable.

Lessons for the next attempt:
- **Do not change the instanced vertex stride.** The Vulkan `OutlineInstance`
  SSBO and the C++ layout vertex must agree, and the backend builds that buffer
  from the registered instance attributes; the packing was never confirmed.
  Prefer carrying the centroid somewhere that does not resize the instance
  record (e.g. the drawable UBO, since the whole extrusion shares one centroid
  per polygon... note that is per-drawable, not per-polygon, so it may need a
  different approach), or fix the buffer description first.
- **Verify on device with terrain OFF first** - extrusions must still draw
  before elevation can be judged.
- A quick way to tell the failure modes apart: colour the extrusion fragments by
  `dem_enabled` / sampled elevation. No fragments at all means the draw is
  broken, not the elevation.

**Depth-convention divergence.** GL's terrain depth pass now packs clip-space NDC
z and its `unpack_depth()` does no `*2-1` remap; Metal/Vulkan/WebGPU still pack
window depth (`FragCoord.z`) and keep the remap. Each backend is internally
consistent, so occlusion works on each, but only GL has the corrected convention
and the tuned soft ramp - worth converging.

**Shared-code changes validated only on GL.** The opaque depth-tested terrain
surface (`setEnableDepth(true)`), the depth-pass gate (`depthDirty`/camera-moved)
and the per-mode mesh-tile cap all live in `render_terrain.cpp` and apply to every
backend. Vulkan was spot-checked (renders, re-enable OK); Metal/WebGPU were not.

**Low-end device result (US828, MediaTek GPU, OpenGL, 2026-07-30, git 5864482).**
The load-mode budgets do **not** help on the device they were designed for:

| mode | fps mean | worstMs med/p95/max | jank/s | enc p95/max |
|---|---|---|---|---|
| quality | 8.0 | 262/722/983 | 6.01 | 768/1354 |
| balanced | 8.2 | 265/732/990 | 6.14 | 735/1297 |
| performance | 8.2 | 270/701/865 | 6.23 | 698/1324 |

(Measured when Balanced meshed to z15; it has since been changed to follow the view as
Quality does, and the table was not re-run.)

All three modes are within noise of each other, even though the per-mode tile
cap meant Performance drew 24 mesh tiles against Quality's 64 - a 62% cut in
terrain tiles for no measurable gain. Encode is 700-1350ms per frame and the
whole scene runs at ~8 fps (the Adreno 750 does ~105 fps on the same build).

This is the experiment the `TerrainLoadMode` budgets existed to justify, and it
says they do not work: the bottleneck on this hardware is not the number of
terrain mesh tiles or how many drapes re-render per frame. Something else
dominates - the drape targets (1024x1024 for the nearest tiles, see "Drape target
size"), the DEM uploads, or the non-terrain
layers - and should be measured before any more tuning of the budgets. Consider
whether Balanced/Performance earn their complexity at all in their current form.

**Vulkan performance** (SM-S948U, same flight/benchmark as GL, 90s/mode) is well
ahead of GL: quality 115.2 fps / 2.66 jank-per-s vs GL's 105.0 / 5.38, performance
113.9 / 2.58 vs 86.9 / 10.87.

**Open: one intermittent Vulkan crash.** A `SIGSEGV` in the render thread during a
Balanced-mode benchmark run (0 samples captured). Not reproduced in four
subsequent launches, so it is rare; no backtrace captured yet.

**Symbol occlusion on Metal: code-complete, still unverified on screen.** An audit
by @daviani alongside the device run above found the Metal path whole -
`src/mln/shaders/mtl/terrain_depth.cpp` is the same shape as the Vulkan and WebGPU
ones, all three symbol shaders bind `idSymbolDepthTexture` (slots 2/2/3 against
Vulkan's 3/3/3, which is Metal numbering without the gap Vulkan leaves for the icon
texture), and nothing in `render_terrain.cpp` branches away from Metal. What is
missing is a test that can *see* an occluded marker: markers placed along a line are
raised onto the surface and so are never behind it, and packing them across a ridge
puts them in a narrow band near the horizon at high pitch where out-of-frame and
occluded look alike. The Android answer is `TerrainFlightActivity`'s baked,
elevation-planned path (probes placed by querying terrain elevation rather than by
guessing coordinates); an iOS equivalent would fill this row.

**Metal performance** (iPhone 16 Pro Max, iOS 26.6, z12 Innsbruck, camera rotating
at 24 deg/s, 8 s per pass after a 2 s warm-up, `MLNRenderingStats`; two runs).
The cost scales with pitch, and it is not all extra tiles:

| pitch | fps, terrain | fps, no terrain | delta | encode CPU | draw calls |
|---|---|---|---|---|---|
| 25 deg | 54.8 / 58.8 | 61.2 / 58.9 | -11% / -0% | x1.39 / x1.50 | 6 vs 6 |
| 45 deg | 40.9 / 42.1 | 60.5 / 59.6 | -32% / -29% | x1.73 / x1.82 | 8 vs 8 |
| 65 deg | 21.5 / 22.0 | 53.8 / 56.2 | -60% / -61% | x2.35 / x2.30 | 28 vs 19 |

At 25 and 45 degrees the draw call count is *identical* with and without terrain,
yet encode time is still x1.4-1.8 - so that share of the cost is per-drawable work
(drape targets, tweakers, UBO churn), not tile count. Only at 65 degrees does the
cover itself grow, +47%, as the horizon pushes out. Caveats from the reporter: the
no-terrain passes sit on the 60 Hz vsync ceiling, so the deltas are a **lower
bound**; the style keeps a `hillshade` layer in both arms, so this is terrain *on
top of* hillshade rather than against a bare map; and memory counters were left out
as process-wide gauges that could not be attributed to a pass.

**FIXED - replacing terrain at runtime orphaned the old mesh.** Reported from the
same session: raising `exaggeration` behaved, lowering it blanked the map, and
neither turning terrain off nor any gesture brought it back - only restarting the
app did. That is not the Phase 4 camera-anchoring item it resembles.
`RenderOrchestrator::createRenderTree` dropped and rebuilt `RenderTerrain` whenever
the terrain impl changed, but called `deactivate()` only on the *removal* path. The
mesh layer group is a `shared_ptr` the orchestrator holds in
`layerGroupsByLayerIndex`, a **multimap**, so each replacement stacked a new group
beside the old one instead of evicting it, and every orphan kept drawing with its
own stale exaggeration and a drape texture the new terrain's pool had already
recycled. Every symptom follows: the orphans accumulate one per slider step; turning
terrain off removes only the current group and leaves the pile; per-frame cost grows
until the iOS main-thread render loop stalls and takes the gestures with it. So does
the direction asymmetry - raising exaggeration hides the shorter stale surfaces
behind the new one, while lowering it leaves them towering over and occluding the
real terrain. No Android test activity changes exaggeration at runtime (all five use
a fixed value and toggle only on/off, which took the working path), which is why
device testing never hit it. `TerrainTestOptions` now carries exaggeration controls
and an `exag_sweep_*` ramp so all five activities exercise the replacement path.
The orphaning itself is settled from the code and the fix is in; the symptom chain
above is inference from it and still wants a re-run on Metal to confirm.

## Remaining Work for Production

The reference for each phase is the maplibre-gl-js implementation
(`src/render/terrain.ts`, `src/render/render_to_texture.ts`, `src/shaders/_prelude.vertex.glsl`).

### Drape routing rework (implemented on all backends; OpenGL device-tested)

Implemented following gl-js `render_to_texture.ts` semantics. Draped layer
groups stay in the orchestrator; each drape `RenderTarget` renders every
draped drawable whose tile overlaps its target tile. The drape projection is
orthographic, so placement into a zoom-mismatched target is an affine
transform in NDC, applied in the vertex shader (`apply_drape_transform` in
the prelude): the drawable's tile rides in the unused third column of its
tile-local drape matrix, and the target tile is carried in
`GlobalPaintParamsUBO::drape_tile` via a per-target copy of the global paint
params bound in the target's own render pass. On top of that:

- Every overlapping tile is drawn into the target and the layer groups' own
  tile clipping masks resolve parent-over-child overlap, exactly as gl-js does
  (`coordsAscending` + `renderTileClippingMasks`). This is what fixed drape
  targets rendering black when their exact tile was not loaded: a parent tile
  standing in for unloaded children now reaches every child target it covers.
  It required giving drape targets a **stencil** attachment (gl-js's RTT
  framebuffer has one) and building the masks with the drape placement rather
  than the camera matrix - `PaintParameters::clipMatrixForTile` evaluates the
  `apply_drape_transform` affine CPU-side, and the mask cache is invalidated on
  entering/leaving a drape (it is keyed only on the tile set). This replaced an
  earlier "pick one consistent tile per layer group" heuristic that returned
  nothing, hence black, whenever a target's tile was outside the loaded set.
- A drape target keeps its previously rendered content while the available
  coverage is temporarily worse than what is already baked in, so panning
  does not degrade already-seen detail (`RenderTarget::DrapeCoverage`).
- Terrain mesh tiles stay at the ideal cover (`RenderTerrain::expandToDeepestCover`),
  then are **frustum-culled** (`util::frustumCull`) so a sparse DEM's large
  low-zoom ancestor tile is not meshed across its off-screen extent - those
  off-screen meshes had no on-screen source to drape and rendered near-black.
  Only DEM/drape textures fall back to ancestors while tiles load.

Backend status:

- **OpenGL**: complete (per-target GlobalPaintParams copy bound per pass).
- **Metal**: complete (same mechanism; globals bind per encoder, so the
  per-target buffer swap works).
- **Vulkan**: complete, but the target tile travels in the **push constants**
  next to the consolidation `ubo_index` (32-byte range in the general
  pipeline layout, `PaintParameters::currentDrapeTile` at draw-record time):
  the global descriptor set is one per frame-in-flight with a dirty flag, so
  a per-target buffer swap would be silently ignored.
- **WebGPU**: complete (same per-target buffer mechanism as GL/Metal). This
  works because drawables currently rebuild their bind groups on every draw,
  picking up the per-pass buffer swap; if bind-group caching is introduced
  later, drape targets will need per-target bind groups or dynamic uniform
  offsets instead.

### Tile cover and LOD divergence from maplibre-gl-js (2026-09-07)

Two independent, confirmed differences in how the two engines choose terrain tiles. Neither
explains `terrain/default` on its own, but both are systematic and affect every terrain scene.

**1. gl-js covers terrain one zoom level shallower, deliberately.** `TerrainTileManager`:

```js
this.deltaZoom = 1;
this.tileSize = tileManager._source.tileSize * 2 ** this.deltaZoom;  // source size x 2
```

with the comment "raster-dem tiles will load for performance the actualZoom - deltaZoom
zoom-level". Since `coveringTiles` uses `zoom + log2(transform.tileSize / options.tileSize)`,
doubling the tile size subtracts one zoom level. Native has no equivalent -
`computeMeshCover` passes `demSource->getTileSize()` straight through:

| DEM source tileSize | gl-js cover size / zoom | native cover size / zoom |
|---|---|---|
| 256 | 512 -> `zoom + 0` | 256 -> `zoom + 1` |
| 512 (Mapterhorn) | 1024 -> `zoom - 1` | 512 -> `zoom + 0` |

So native meshes terrain one level deeper than gl-js in every case. Measured on
`terrain/default` at zoom 13: native computes `overscaled = 14` where gl-js gets 13. There it
is masked, because the DEM's `maxzoom: 12` clamps both to 12 - but wherever maxzoom is not
binding the extra level stands, and this is the most likely mechanism behind both the
long-standing "native over-requests ancestors" note above and the zoom-0 relief/hillshade
intensity bug under Phase 3.

**2. gl-js replaced its LOD algorithm; native still runs the older one by default.** gl-js
#5719 ("LOD Control") introduced `createCalculateTileZoomFunction`, which picks a per-tile
zoom from the camera FOV, that tile's pitch relative to the camera, and a total tile-count
budget - `maxZoomLevelsOnScreen = 9.314`, `tileCountMaxMinRatio = 3.0`, integrating
`cos^p` across the visible pitch range. Native's default (`TileLodMode::Default`) is still the
classic quadtree heuristic: split when `longestDim * tileLodScale < radius + 2^(maxZoom - z) - 2`,
measured from the map *centre*, with no pitch or FOV term at all. Native does have a
pitch-aware `TileLodMode::Distance`, but it is not the default and uses its own formula
(`pitchExponent = 0.5`, "constant screen area"), not gl-js's.

Measured on `terrain/default`, both native modes select the same tiles (10 x z14) for the
test's own - underground - camera, so the LOD mode is not what makes that test differ. The
spread only appears once the centre is clamped onto the terrain, where the draped set fans out
across z8-z14. Whether that fan-out is correct for a camera 5.5 km up, or the inverted-LOD
symptom, is still open.

gl-js commits worth reading before changing any of this: **#5719** (LOD Control, the
replacement), **#4779** (level of detail at high pitch), **#4988** (overscaledZ at least tile
Z), **#7932** (grow tile culling bounds near the horizon), and for globe only **#5865**,
**#4937**, **#8187**.

#### Convergence with the globe PR (#4533), 2026-09-07

Raised on #4533 after this document was referenced there, and it sharpens the second
divergence above. **gl-js puts the Mercator cover on the variable-zoom function whenever
terrain is set, not only at high pitch.** Verified in
`mercator_covering_tiles_details_provider.ts`:

```js
const maxConstantZoomPitch = clamp(78.5 - zfov / 2, 0.0, 60.0);
return (!!options.terrain || transform.pitch > maxConstantZoomPitch);
```

So with terrain on, gl-js picks a *per-tile* zoom from FOV, that tile's pitch and a tile-count
budget, on every frame at every pitch. Native's terrain cover uses the single constant desired
zoom from the old heuristic. That is a deeper difference than "native has no pitch term", and
it applies to `terrain/default` and to every terrain scene, not just steep ones.

**The function is now available to us.** Globe commit `e3e2043` lifts it out of the globe cover
into `src/mln/util/tile_lod.hpp`, projection-agnostic:

- `TileZoomFunction(fovDegrees, maxZoomLevelsOnScreen = 9.314, tileCountMaxMinRatio = 3.0)`,
  called as `(requestedCenterZoom, distanceToTile2D, distanceToTileZ, distanceToCenter3D)` -
  gl-js `createCalculateTileZoomFunction`, with `test/util/tile_lod.test.cpp` pinning six
  values against gl-js's own function to 1e-9.
- `elevationForTileCulling(pitchDegrees, fovDegrees, centerElevation, maxContentElevation)` -
  gl-js `getElevationForTileCulling` (#7932). **`centerElevation` is exactly what
  `RenderTerrain::getElevationForLatLng` returns**, so the terrain side of that already exists.
  Confirmed on #4533 and checked here on both sides: the elevation is *exaggerated* in each
  engine, so the two compose without a unit mismatch - gl-js `Terrain.getElevation` returns
  `getDEMElevation(...) * exaggeration` and feeds `transform.elevation` into the culling term,
  and native's `getElevationForLatLng` ends in `getElevationWithExaggeration`. Had one side
  been raw DEM the culling elevation would be wrong by the exaggeration factor, and only at
  pitch near the horizon. The call is
  `elevationForTileCulling(pitch, fov, terrain.getElevationForLatLng(center))`, with
  `maxContentElevation` left at 0 until something declares one.

Wiring `computeMeshCover` to it touches no globe code - in the globe PR the functions are
*called* only inside `namespace globe`. That is the next concrete step on this branch, and it
supersedes any thought of porting #5719 from TypeScript ourselves.

Two things it does **not** cover, which stay terrain-side: the `deltaZoom` gap above, and the
centre-clamped camera.

**Merge shape** (dry run of this branch onto the globe head reported on #4533, not independently checked
here): 170 files touched by both, 93 conflicts, of which 66 are the single position line in
vertex shaders - terrain wraps it in `apply_drape_transform`, globe in `projectTile` - and one
is an include in `tile_cover.cpp`. The globe prelude already defines `projectTileWithElevation`
and `projectTileFor3D` with gl-js's signatures, which is where the terrain mesh shader and the
elevated layers compose; the drape is orthographic per tile, so it composes after projection.
Whichever branch lands first owns that seam; the globe PR has offered to adapt on the terrain side.

The remaining structural gap is the cover loop itself: gl-js runs one `coveringTiles` with a
per-projection details provider and terrain plugs into the bounding volume for both
projections, where globe phase 7 cloned the loop instead. Converging those is a real refactor
and is being left as a follow-up to the globe PR.

#### Working plan agreed 2026-09-07

Both PRs are large and contentious, so neither branch takes a dependency on the other for now.
Splitting `tile_lod` into its own PR was considered and dropped: with the globe PR under heavy
review, carving a piece out invites the reading that it is being slipped through ahead of
scrutiny, and vendoring it here would add someone else's in-flight code to a branch already
facing its own review. So:

- **Do the terrain-only work first** - `deltaZoom` (below) and the centre-clamped camera. Both
  are defensible on their own merits and touch no globe code.
- **Consume `TileZoomFunction` / `elevationForTileCulling` from `main`** once either PR lands,
  whichever it is. That turns the coordination problem into a plain include.
- The plan is on record on #4533 so reviewers can see why the extraction is worth keeping.

#### Superseded 2026-09-08: the extraction is on this branch, temporarily

Both halves of the plan above moved, in opposite directions.

The globe PR's author now *wants* `tile_lod` split into its own PR - header, `.cpp`, test and
two build lines, pure functions with a gl-js oracle at 1e-9, and the globe caller staying put -
and would rather it not be vendored into either branch. The reason for not opening it yet is
queue management, not doubt: one more PR before #4533 has a review is one more "which do I read
first" for reviewers. Once #4533 has a verdict the split is a cherry-pick away.

Meanwhile this branch needs the functions now, so `e3e2043` is cherry-picked onto a
`feature/tile-lod` branch off `main` (authorship preserved, and without the `tile_cover.cpp`
hunk, which only removes the functions from a globe cover this branch does not have) and merged
here with `--no-ff`. It builds and all three oracle tests pass.

**That merge is temporary and must not reach a submitted branch.** It exists so the cover work
can proceed before the upstream split lands; when it does, drop the merge and take main's copy.
The whole point of keeping it on its own branch is that this is one `git revert` of a merge
commit, not an unpick.

#### An open decision the extraction does not make for us

Native already has pitch-aware LOD in `TileLodMode::Distance` (#4057). Whether gl-js's tile
zoom function becomes a **third mode** or **replaces `Distance` on Mercator** is a terrain-side
call, deliberately left out of the prep PR. It has to be answered before the cover is wired,
because it decides whether the terrain cover opts into a new mode or changes what an existing
one means for every Mercator source.

**A trap to expect when wiring it.** The tile zoom function asks for the next zoom's tiles
nearest the camera - the `cos(fov/2)` term puts the center about 0.07 zoom ahead - so just
below an integer zoom the cover requests tiles finer than the nominal one. `TilePyramid` caps a
**bounded** source's `TileRange` at the nominal zoom, so those come back out of bounds,
`updateRenderables` skips a refused ideal tile with no parent fallback, and the parents it
would have replaced stop being retained: the layer blinks to the background. This was diagnosed
on the globe side as #4533's zoom-6 flicker and fixed there by sizing the range to the source's
max zoom, which is what `TileLodMode::Distance` already does on Mercator for the same reason.
Our DEM sources declare a `maxzoom` (the JAXA set stops at 12), so they are bounded in exactly
this sense and will hit it.

#### deltaZoom: what the port actually involves

**It is not the one-line change it looks like.** The comment above `terrainCoverTileSize` in
`computeMeshCover` records the trap the hard way: meshing *shallower* than the DEM leaves the
DEM tiles as descendants of the mesh tiles, `getElevation` only ever walks up to an ancestor,
so every lookup misses and the mesh renders flat off the placeholder. Simply doubling the cover
tile size walks straight into that.

gl-js avoids it by shifting the DEM source too, not just the cover (`TerrainTileManager`):

```js
this.deltaZoom = 1;
this.tileSize = tileManager._source.tileSize * 2 ** this.deltaZoom;
tileManager.usedForTerrain = true;
tileManager.tileSize = this.tileSize;   // the source itself now covers at the doubled size
```

so mesh and DEM move together and stay on compatible zooms. (`getSourceTile` then takes the DEM
a further `deltaZoom` shallower than the terrain tile - a separate performance step, and the
safe direction for an ancestor lookup, so it can follow later.)

Native has no `usedForTerrain` equivalent, but it has the same single injection point:
`RenderRasterDEMSource::updateInternal` passes `resolveTileSize(impl().getTileSize())` into
`tilePyramid.update`, and `TilePyramid::update` derives `coveringZoomLevel` from it. So the
shape is:

1. A `usedForTerrain` flag on `RenderRasterDEMSource`, set from `RenderTerrain::prepareSource`
   (which already runs early enough in the frame, having been extracted for exactly that).
2. `getTileSize()` returns the doubled size when the flag is set, and `updateInternal` uses
   `getTileSize()` rather than re-deriving it - so the pyramid and `computeMeshCover`, which
   already calls `demSource->getTileSize()`, cannot disagree.

**Two things to watch when doing it.** It changes terrain tile selection everywhere, so the
terrain render tests move and need a before/after. And a DEM source shared with a hillshade or
color-relief layer would have *its* tile selection changed too - which is precisely why gl-js
warns against sharing a source between hillshade and terrain (see "Sharing a source between
terrain and hillshade" above). Check the 51 hillshade render tests either side.

**Attempted 2026-09-08 exactly as described above, measured, and reverted.** A
`usedForTerrain` flag on `RenderRasterDEMSource`, `getTileSize()` returning the doubled size,
and `updateInternal` reading it back so the pyramid and `computeMeshCover` cannot disagree -
set from `prepareSource`, cleared in `deactivate`. It builds and the coupling works. The
results did not justify keeping it:

| | before | after |
|---|---|---|
| terrain / hillshade / color-relief render tests | 58 pass, 3 fail | 56 pass, **5 fail** |
| `terrain/default` | blank (850 bytes) | blank (850 bytes), unchanged |
| 51 hillshade + 8 color-relief | all pass | all pass |

So it fixed nothing measurable and regressed `skirts-auto` and `skirts-none`, which went from
drawing the draped geojson to drawing **nothing at all** (one unique colour). That is a real
defect, not the known fixture gap: the run reports no cache misses, so the tiles it wants are
present. Their DEM source declares `tileSize: 512` and no `maxzoom`, so doubling moves the
cover from z9 to z8 at the test's zoom 9.64.

Worth noting what was *not* disproven: the hillshade side of the shared-source worry never
materialised here, because no render test puts terrain and hillshade on one source - the flag
is never set in those tests. And the actual motivation, the zoom-0 relief intensity bug, has
no repro in this suite, so the change could not be judged on the thing it was meant to fix.
Anyone retrying this needs a zoom-0 case first, and an explanation for the skirts blanking.

**It is also not the cause of the ancestor requests.** A second run measured the cache-miss
list for `skirts-none` with and without the flag: the same eleven tiles either way, the z10
ring and the `6-11-25 -> 9-95-201` chain alike. `deltaZoom` moves which zoom the cover lands
on; it does not stop the cover descending from z0. An earlier note here read "8 vs 11" and was
wrong - a truncated pipe, not a shorter list.


### Convergence with maplibre-gl-js (ask before doing)

Places where the native implementation reaches gl-js behavior through
different mechanisms. Each is working; converging would simplify review
against the gl-js reference, but the native variant may actually be the
better fit for the drawable architecture — **discuss/decide before spending
time on any of these**:

- **Terrain tile cover** — **done** (`RenderTerrain::computeMeshCover`). Native
  used to derive terrain mesh tiles from the DEM source's `TilePyramid` render
  set and reverse-engineer the ideal cover out of it (`expandToDeepestCover`,
  now removed). It now computes the mesh/drape cover directly from the transform
  via `util::tileCover` with the DEM elevation provider and the frame's LOD
  params - an elevation-aware, LOD-based ideal cover, the way every other source
  is covered and the way gl-js's `coveringTiles({tileSize: 512, terrain})` does.
  Both the drape-target allocation (`Renderer::Impl`) and the mesh build
  (`RenderTerrain::update`) call it with the same `state`/`updateParameters`, so
  the two sets stay in lockstep. This fixed draped roads going blurry over a
  **sparse DEM** (e.g. mapterhorn): high-zoom DEM tiles 404 and native falls
  back to a lower-zoom DEM tile, and the old cover inherited that low zoom, so
  the fixed-size drape target spread over too much ground. The mesh cover now
  stays at the view's ideal zoom and only the DEM/drape *textures* fall back to
  ancestors per tile while exact tiles load. The LOD *zoom selection* inside
  `tileCover` is still not itself elevation-aware (see the near/bottom frontier
  skirt under Phase 3).
- **Drawable tile id transport**: the tile id rides in the unused third
  column of the drape matrix to avoid a 12-struct UBO layout sweep across
  four backends. Explicit `drape_tile` UBO fields would be the boring,
  reviewable version. (gl-js needs neither: WebGL sets `u_matrix` per draw
  call; native's prebaked-UBO/deferred-recording architecture cannot.)

### Performance target

Downstream users include real-time applications (e.g. aviation/flight
planning on Android) where sustained frame rate matters more than fast
initial load. The content-hash render cache (above) already skips re-rendering
unchanged drape targets. Remaining levers: the per-frame CPU work in
`RenderTarget::computeDrapeCoverage` / `renderDrapedLayerGroups` (drawable
visits scale with targets × drawables, run even on a cache hit), the hardcoded
512x512 drape target size, and DEM texture upload scheduling. Real-device
profiling welcome.

**Progressive loading budgets + `TerrainLoadMode` API.** Zoom-in / tilt / pan
that reveals new coverage otherwise stalls a frame while a burst of new tiles
build their drawables and dirty drape targets all re-render at once (measured
on PowerVR GE8320: worst interaction frames 713ms/233ms). Two per-frame budgets
spread that work across frames (`gfx::Context::allowNewTileBuild` for new-tile
drawable builds; the drape re-render cap in `Renderer::Impl::render` via
`RenderTarget::render`'s `canRerender`), each requesting a follow-up frame so
deferred work catches up. Because the trade (initial-load sharpness / a bit of
progressive fill-in vs smoother interaction) is hardware-dependent, it is a
per-map API knob, not a style property: `Map::setTerrainLoadMode` /
`TerrainLoadMode { Quality, Balanced, Performance }` (`include/mln/map/mode.hpp`,
`terrainLoadBudget()` maps each mode to its budgets). Default **Quality =
unlimited** = the historical sharp snap-load, so nothing regresses; Balanced =
32 tiles / 16 drapes per frame, Performance = 8 / 4. The mode also sets the mesh-tile
cap (`maxMeshTiles`: 64 / 48 / 24) and how deep the mesh goes past a coarse DEM
(`meshTargetZoom`: Quality and Balanced follow the view as gl-js does; Performance z14,
at most three levels past the DEM), so it changes the final image too: close-up
sharpness, and detail in the distance in tilted views. Exposed on Android
(`MapLibreMap.setTerrainLoadMode`, `TerrainLoadMode` enum). All five "3D Terrain"
test activities share a `TerrainTestOptions` overflow menu that toggles terrain,
switches load mode, toggles the built-in rendering-stats HUD (FPS + frame
timings + counts), and toggles an above-ground-margin debug log (off by default,
gated so the sampling does not cost anything when unused); the same controls are
driveable over adb (`am broadcast ... --es cmd terrain_toggle`, plus launch
extras) for on-device testing. On iOS and macOS it is `MLNMapView.terrainLoadMode`
(`MLNTerrainLoadMode`).

**Fixed - runtime terrain re-enable left the map blank until panned.** Toggling
`style.setTerrain(null)` then back on over an otherwise static map left the map
blank until the view moved (re-entering the activity rebuilt correctly). Root
cause was *not* the draped `renderToTerrain` routing: on the first frame after
re-enable, `RenderTerrain::update` - which resolves the DEM source
`computeMeshCover` needs - has not run yet, so the drape cover is empty and no
drape targets are created; with nothing else loading, the map idles blank. Two
fixes in `Renderer::Impl::render`: (1) request a bounded number of follow-up
frames while an enabled terrain has an empty cover, so the next frame (DEM source
now resolved) covers normally; (2) force a drape re-bake on the frame the cover
reappears - the draped drawables still hold screen-space UBOs from rendering to
screen while terrain was off, so the tweakers must re-run before the fresh
targets are baked or the drape signature cache serves stale (blank) content.
Only observable on this branch (the drape signature cache is what serves the
stale content; upstream terrain-3d re-bakes every frame and never showed it).

**Fixed - hillshade prepare-target memory leak / OOM (`1efc0db`).** On a
terrain style with a hillshade layer, `RenderHillshadeLayer` appended every
per-tile "prepare" render target (a 512x512 Sobel target + its 514x514 DEM
input) to `activatedRenderTargets`, a list only cleared by the edge-triggered
`markLayerRenderable()`. While panning, the layer stays continuously
renderable, so the list was never cleared: live texture count climbed
monotonically (measured 175→634 in ~45s on PowerVR) until the process was
OOM-killed. This also degraded frame rate on lower-end GPUs as the working set
grew. Now `activatedRenderTargets` is reconciled against the tiles still in the
cover each frame (departed tiles' targets released, new ones registered, diffed
by identity so persistent tiles cause no churn), and
`RenderOrchestrator::addRenderTargets` drops any non-drape target it is the
sole owner of as a backstop. After the fix the same run plateaus and oscillates
within a band instead of growing.

### Phase 2 - Symbol occlusion (done, all backends)

Implemented following gl-js: a depth pass of the terrain mesh is rendered into a
packed-RGBA texture, and the symbol shaders fade symbols that are behind the
terrain (`calculate_visibility`), so labels no longer show through mountains.

- `TerrainDepthShader` re-renders the terrain meshes (same DEM displacement as
  the terrain shader, sharing its UBO layout) into a viewport-sized target,
  packing the fragment depth into RGBA8. It is driven by
  `RenderTerrain::renderDepth` before the render targets, so a heatmap kernel
  can read it, from a depth twin of
  each mesh drawable held in a separate layer group; the existing terrain
  tweaker fills both groups' UBOs.
- `RenderTerrain::getDepthTexture` hands symbol tweakers the packed texture, or
  a 1x1 far-plane placeholder (everything visible) before the pass has run.
- Symbol drawables bind it at `idSymbolDepthTexture`; the test reuses the
  `dem_enabled` flag, since occlusion is exactly terrain-enabled.

**Backend note - the depth lookup's V coordinate is not the same everywhere.**
OpenGL samples the depth texture with the unflipped `ndc * 0.5 + 0.5`; Metal and
WebGPU have y-up NDC but a top-left texture origin, so they flip V; Vulkan needs
no flip because its y-down NDC and top-left origin agree, provided the position
is taken after `applySurfaceTransform()` (which is where its symbol shaders
already compute fade opacity). The convention was confirmed per backend against
the existing `heatmap_texture` shaders, which sample a render target the same
way: GL flips `a_pos.y`, Metal and WebGPU do not.

**2026-07-19/20 update - Vulkan occlusion debugged and fixed on device; GL now
suspected broken by the same change.** Occlusion had *never* actually worked on
Vulkan (the "verified... on OpenGL" note above was accurate, but Vulkan/Metal/
WebGPU following "the same structure" turned out not to be enough). On-device
debugging (screenshots + targeted shader probes) found six independent Vulkan
defects, all now fixed:

1. The terrain depth layer group is never registered with the orchestrator (by
   design - it's rendered only from `RenderTerrain::renderDepth`), so the
   general upload pass skipped it: its drawables had no vertex buffers, and
   Vulkan's `bindAttributes` failed silently every frame. Fix: upload it
   explicitly in `Renderer::Impl::render`. GL builds attribute state at draw
   time, so it never hit this.
2. `RenderTerrain::renderDepth` created the depth render target lazily, after
   the symbol tweaker had already bound `getDepthTexture()` for the frame -
   symbols got the 1x1 far-plane placeholder for that frame, permanently so in
   single-frame renders (the render tests). Fix: `prepareDepthTarget()` runs
   before the upload phase now.
3. Vulkan's `unpack_depth` returned the stored `[0,1]` depth as-is, but symbol
   matrices carry no `[-1,1]->[0,1]` remap (only the terrain/drape matrices do
   - see Phase 2's original z-remap note above), so the compared z was still
   GL-convention and the comparison almost never fired. Fixed to `*2-1`,
   matching GL and Metal.
4. The visibility test was a hard binary z compare; on-surface labels z-fought
   it. Replaced with gl-js's actual `depthOpacity()`: a small bias, a soft fade
   over ~0.002 NDC, and a second sample above the anchor (a label just behind a
   ridge still shows if its glyphs poke above it). Ported to all four backends.
5. Occlusion was gated on `dem_enabled` (does *this tile* have DEM data), so
   labels from tiles outside the terrain cover - exactly the distant labels
   that pierce mountains near the horizon - skipped occlusion entirely. Added
   a global `depth_enabled` flag (terrain on) in `SymbolDrawableUBO`'s former
   padding slot; `dem_enabled` still gates only the elevation.
6. The position compared against the depth texture was `gl_Position` - for
   screen-aligned text that's post label-plane/`coord_matrix`, a different clip
   space than the depth pass (and than gl-js, which compares its tile-projected
   `projectedPoint`). Switched all four backends to pass `projectedPoint`, with
   Vulkan additionally running it through a new `surface_transformed()` helper
   (same transform `applySurfaceTransform()` applies to `gl_Position`).

Verified on Android/Vulkan on-device (`TerrainVectorMapActivity`, planet-vector
basemap over the Alps): distant city labels correctly hide behind the
Nordkette at both steep and shallow pitch, with gl-js's soft fade at ridge
crests. Committed as `aaa145cc85df`.

**Known issue - GL regressed by the same fix (#6 above), unconfirmed cause.**
After the Vulkan fix landed, GL symbol occlusion - previously verified working
on device - stopped hiding labels behind terrain (OpenGL flavour,
`TerrainVectorMapActivity`, reported on device 2026-07-20). Fixes #1-3 are
Vulkan/Metal-specific dead code on GL (its `unpack_depth` already had the
`*2-1`, and GL builds attribute state at draw time so #1 never applied), and
#4/#5 only *broaden* when occlusion applies, so they're unlikely culprits. The
prime suspect is #6: GL's occlusion was implemented and tuned against
`gl_Position` (the final label-plane-adjusted screen position), and switching
its `calculate_visibility` argument to `projectedPoint` (the raw tile-projected
anchor, matching gl-js and fixing Vulkan's shallow-pitch failure) may not be
correct for GL's particular label-plane/pitch/rotation pipeline, or may expose
a second, GL-specific bug that `gl_Position` happened to mask. Not yet
diagnosed on device - `projectedPoint` is provably what gl-js itself compares,
so the fix is more likely to find *why* it fails on GL than to revert it.
Next step: run the local `terrain/occlusion-debug` render test (committed in
`c9fea76` at `metrics/integration/render-tests/terrain/occlusion-debug/`)
against a GL build to check whether the depth texture populates on GL the way
it was confirmed to on Vulkan (see the diagnostic pattern in the aaa145c commit
message / this session's history), before assuming the coordinate-space
hypothesis is right.

**2026-07-23 - RESOLVED on GL, confirmed on device.** Symbol occlusion works on
the Android OpenGL flavour (`TerrainVectorMapActivity`, mapterhorn vector map):
distant city labels fade out completely as the camera approaches a mountain
that comes between them and the viewer, and no labels bleed through foreground
ridges. The earlier "GL regressed" report did not reproduce on the current
build - it was most likely against a build that predated one of the six Vulkan/
GL occlusion fixes (the `projectedPoint` / `depth_enabled` changes in
`aaa145c`). The GL and Vulkan occlusion paths are now both verified on device.
This known issue is closed.

### Phase 3 - Seams and quality

- **Drape target size** (`Renderer::Impl::texturePool`). Now `drapeTileSize *
  drapeQualityFactor` = 512 * 2 = **1024x1024** for the finest tiles of the cover and 512x512 for the rest.
  maplibre-gl-js renders its render-to-texture tiles at `tileSize * qualityFactor` (a fixed
  `qualityFactor = 2`) *specifically* so draped thin lines are not pixelated/
  aliased when the mesh magnifies them (`src/render/terrain.ts`,
  `src/webgl/render_to_texture.ts` `rttSize`). This was the fix for draped roads
  looking aliased/"not antialiased": the line AA band is sized to the screen's
  device pixel ratio, so at 512 (qualityFactor 1) it fell sub-texel in the
  lower-res target and produced no effective AA. Like gl-js, this is a fixed
  factor independent of `pixelRatio`, so at very high DPR in the foreground the
  1024 target can still be below screen resolution (softer, but no longer
  aliased); `drapeQualityFactor` is the single knob to raise it (each step is 4x
  GPU memory per target) or drop back to 1 on constrained devices. Was the
  long-standing `// TODO: tile size`. Only the nearest tiles get that size now
  (`RenderTerrain::fullSizeDrapeTilesOf`): the 16 tiles of the cover's finest zoom nearest the
  ground under the camera, plus tiles that already had it, until 24 are full size (a still
  takes the nearest 24 at once); every other tile's target is 512x512, a quarter of the memory,
  and a tile that changes between the two gets a new target, paced by the drape re-render cap.
- Camera-terrain collision: a collision-only fix was prototyped and reverted
  (felt worse - it corrected only after the gesture); the real fix is the
  terrain-anchored camera in Phase 4
- **Zoom-0 intensity bug (terrain *and* hillshade)**: at zoom 0 the relief is
  rendered far more intense than at zoom 1+ - terrain elevation looks
  over-exaggerated and the existing hillshade layer is over-shaded; zooming in
  past zoom 1 both look normal. Long-standing: the hillshade version predates
  this terrain work, so it is likely one shared cause - a zoom-dependent scale in
  the elevation/derivative math (e.g. a metres-per-pixel or DEM-derivative term
  that blows up when the whole world is a single tile at zoom 0), not something
  specific to terrain. Reproduces on device; gl-js does not show it. Worth fixing
  for both layers together. Not yet investigated.
- Coordinate picking against the terrain (gl-js coords/depth framebuffers)
- Elevation for CPU-projected along-line labels in viewport alignment
  (gl-js applies it in the CPU symbol projection)
- **Fill-extrusion (buildings) are not occluded by terrain** (reported on
  device 2026-07-24): a building behind a hill renders *through* the hill
  instead of being hidden by it. Unlike symbols - 2D billboards that needed the
  explicit depth-texture `calculate_visibility` path - fill-extrusions are real
  3D geometry, so this is more likely a depth-test / draw-order gap against the
  terrain surface (the elevated building geometry not depth-testing against the
  nearer terrain mesh) than a need for the symbol depth-texture path.
  - **Attempted and reverted (2026-07-29).** A per-fragment version of the symbol
    path was tried: `unpack_depth()`/`depth_opacity()` added to the *fragment*
    prelude, the fill-extrusion vertex forwarding its clip position, and the
    fragment discarding where the packed terrain depth is nearer. Per fragment
    (not per drawable) so a ridge can cut through a building, keeping the part
    that pokes above - which is the behaviour we want. It compiled and ran, but
    on device it discarded **every** building fragment while terrain was on
    (buildings vanished entirely; they returned with terrain off), so it was
    reverted.
  - Prime suspect for the next attempt: the comparison is in the wrong space.
    The fill-extrusion drawable's matrix is built with `nearClipped = true`
    (`FillExtrusionLayerTweaker`), so its clip-space z is not on the same scale
    as the terrain depth pass's packed z; the symbol path compares a
    `projectedPoint` that does match. Verify the two depths agree (e.g. render
    the sampled depth as colour) *before* wiring the discard, and note the depth
    pass now packs clip-space NDC z with no `*2-1` remap.
  - **Fixed (2026-10-17): it was the depth space.** With terrain on,
    `FillExtrusionLayerTweaker` now projects extrusions the way the mesh is
    projected (default near plane, and the same clip z remap to [0, 1] off GL), so
    terrain in front of an extrusion hides it per fragment in the ordinary depth
    test. `terrain/fill-extrusion-occluded` (a block behind a ridge) covers it,
    graded against a linux-opengl baseline.
- The terrain mesh/drape cover is now a direct elevation-aware ideal cover
  (`RenderTerrain::computeMeshCover`, see the tile-cover item above), but only
  *visibility* is elevation-aware. Native's tile LOD system
  (`tileLodMinRadius`/`tileLodScale`/`tileLodPitchThreshold`) still drives the
  *zoom* selection and is not elevation-aware.
- **Frontier skirt at the near/bottom screen edge under steep pitch — partially
  mitigated; the residual is Phase 4.** (Diagnosed on device 2026-07-24,
  mapterhorn vector map, 60° pitch.) At high pitch the near-bottom terrain rises
  into view but the tile there is not in the cover, so the last meshed row's
  skirts hang into the gap (with a sliver of background) until a pan pulls the
  tile in. On-device logging established the mechanism precisely: the cover is
  always fully meshed (`noDrawable=0`) but too *small* — the tile is not in the
  cover at all. `util::tileCover` is a top-down DFS that only descends into tiles
  whose **flat (z=0)** ancestor intersects the frustum, so a frontier tile whose
  terrain is in view but whose flat footprint is outside the sea-level frustum is
  never even visited.
  - **Mitigation (done, `computeMeshCover`):** a one-ring dilation of the cover
    (all 8 neighbours), trimmed by `util::frustumCull` with `DEMElevationProvider`
    reporting a conservative range for not-yet-loaded tiles. This re-tests the
    neighbours the DFS skipped, keeping the ones whose elevation-extended bounds
    intersect the frustum; the elevation *sign* picks the side, so it is correct
    for terrain above or below sea level (bathymetry) without hardcoding a
    direction, and the trim keeps it from tripling the cover. Measured: at zoom
    12 the skirt shrank from ~40% of the frame to a thin sliver at near-zero cost
    (+1–2 tiles). Drop the `frustumCull` line for a pure uniform 1-ring (kills the
    sliver but ~2.7× the cover).
  - **Residual (Phase 4):** at higher zoom over tall relief the gap is *several*
    tiles, not one, because the cover frustum is built from a camera anchored at
    z=0 while the true view is from high on the terrain — the near tiles fall well
    outside the sea-level frustum, and `frustumCull` correctly trims the dilated
    neighbours there, so no ring count fixes it (a big skirt plus a white gap at
    the very bottom, the near-rays-miss-terrain signature). This is the
    terrain-anchored-camera work in Phase 4; the dilation only covers the moderate
    (roughly one-tile) case.
- Other transitional artifacts while panning/zooming: brief flat/empty far-field
  areas before a tile loads, and re-resolve flicker when the LOD migrates an
  area between zoom levels. The content-hash render cache and the ideal cover
  reduce these.

### Phase 4 - Terrain-anchored camera (needs a complete fix)

At high pitch over tall terrain the near (bottom) part of the view goes black:
the camera sits at or below the terrain surface, so the near rays hit nothing
and clear to the background. (A blank map that *also* kills gestures and survives
turning terrain off is a different bug - the orphaned-mesh one fixed under Backend
parity above, not this.) This is a camera-model problem, not a tile/drape
one — confirmed on device with a clean tile diagnostic (all tiles covered, mesh
== drawables) while the bottom of the frame was black below a terrain silhouette.

Research into why a quick fix is not enough (2026-07, Innsbruck, Android GL):

- **maplibre-gl-js** decouples `center` (a fixed lng/lat anchor) from `elevation`
  (the terrain height at that anchor). "Centre clamped to ground"
  (`getCenterClampedToGround`, default on) sets `transform.elevation =
  terrain.getElevationForLngLatZoom(center)` each terrain update, so the whole
  view rides the terrain surface and the camera stays above it. A separate
  safety, `_elevateCameraIfInsideTerrain`, lifts the camera via a fully
  recomputed `CameraOptions` (`calculateCameraOptionsFromTo`) only when it dips
  below terrain.

- **maplibre-native** has no such decoupling. `TransformState` defines the map
  centre as *where the camera ray meets the z=0 sea-level plane*
  (`updateStateFromCamera`, which also forces centre altitude back to 0), and
  the projection treats `z` as `cameraToSeaLevelDistance = cameraToCenterDistance
  + |z|/cos(pitch)`. Feeding a terrain height into `setCenterAltitude` therefore
  interacts with the sea-level-anchored model so that the resolved centre shifts,
  which re-samples a higher elevation, which shifts it again — a runaway pan
  (observed: the centre jumping ~40 km per frame, "the map pans as soon as you
  touch it").

So a correct "camera rides the terrain" feature (the gl-js
`getCenterClampedToGround` behaviour) requires teaching native's camera model
that the centre sits on terrain rather than sea level — a real change to
`TransformState`'s centre/plane math, not a wrapper around `setCenterAltitude`.
That is the Phase 4 work.

The **collision-only** subset (gl-js `_elevateCameraIfInsideTerrain`: recompute a
consistent `CameraOptions` and `jumpTo` only when the camera is below terrain,
which never touches the core plane math) was prototyped and then reverted - it
kept panning stable and did not run away, but only corrected *after* the gesture
(a brief black flash while zooming in, then a pop back out), which felt worse
than leaving the camera alone. A render→map elevation channel
(`RendererObserver::onTerrainCameraCollision`, forwarded per platform) plus
`TransformState::getCameraLatLng` / `getCameraAltitude` /
`cameraCollisionCorrection` and `RenderTerrain::getElevationForLatLng` were the
building blocks; see the reverted commits for the reference implementation. The
right Phase 4 fix is the terrain-anchored centre above, which prevents the camera
from entering the terrain in the first place rather than correcting afterwards.

**Correction to the note above (2026-09-06):** `updateStateFromCamera` does not force the
centre altitude to 0 as such - it walks the camera ray until it meets z = 0
(`travel = -position[2] / dz`) and derives the altitude from that intersection, which comes
out at 0 *because* the centre is defined as the sea-level hit. Same conclusion, but the
mechanism is what has to change: `z` is a by-product of the centre definition, not an
independent anchor, which is why feeding a terrain height into `setCenterAltitude` fights
the derivation instead of moving the camera.

#### What maplibre-gl-js has done since this was written

The research above dates from 2026-07. Upstream has since hardened this exact path, and the
shape of the fix is now clearer than `getCenterClampedToGround` alone suggested:

- **#8230** changed *where* the centre elevation is sampled - from
  `getElevationForLngLatZoom(center, tileZoom)` to `getElevationForLngLat(center, transform)`.
  Their reasoning matches the drift seen here: the centre elevation was read from the DEM at
  the transform's tile zoom, which can differ from the drawn terrain surface, so at the end of
  a gesture the recalculated centre and the next frame disagreed and the camera moved
  vertically. The fix is to sample **the rendered surface**, not a zoom-picked DEM tile.
- **#8213** made elevation lookups sample that same surface, so `project()` round-trips
  `unproject()`.
- **#8025**, plus #8230's `resetElevationCache` guard (reset only when the renderable tile set
  actually changes), is what makes a per-frame centre-elevation query affordable.
- **#8158** replaced the coords-framebuffer picking with a CPU raycast; **#8067** keeps the
  grabbed terrain point through pan/zoom gestures; **#7267** / **#7135** add elevation to
  `jumpTo` and to bounds calculations.

#### The dependency Phase 4 shares with elevated labels

Phase 4 and the open "elevation for CPU-projected along-line labels" item are the same
problem underneath: both need a CPU elevation query that is correct and cheap. Native's
`RenderTerrain::getElevation` is currently neither, and has **no callers outside**
`render_terrain.cpp` (only the above-ground debug log), so none of this is exercised today:

1. It scans every DEM render tile linearly on each call to find the covering tile. Fine for
   one debug line per frame; unusable per glyph or per frame. This is what #8025 addresses.
2. Coordinates outside `[0, EXTENT)` are **clamped to the tile edge** rather than resolved to
   the neighbouring tile, so it returns a plausible wrong elevation instead of an obvious
   zero. gl-js #7040 (`OverscaledTileID.normalizeCoordinates`) is the fix; it matters for the
   camera too, as soon as the centre sits near a tile edge.
3. It samples the DEM **cover**, not the surface actually meshed and drawn - precisely the
   distinction #8213 / #8230 identify as the source of frame-to-frame disagreement.

For the label side the hook points are few and clean once that query exists:
`symbol_projection.cpp`'s `project()` hardcodes `z = 0` and has 7 call sites, plus three
projection primitives in `collision_index.cpp`. The word "elevation" appears nowhere in the
2,747 lines of `placement.cpp` / `collision_index.cpp` / `symbol_projection.cpp`.

#### Order of work

1. **Fix the elevation query** - neighbour-tile resolution, a coverage index in place of the
   linear scan, and sampling the rendered surface. Unit-testable, no visual risk, and it is
   the floor both other items stand on.
   - **(done 2026-09-06)** Neighbour-tile resolution:
     `RenderTerrain::normalizeTileCoordinates` resolves coordinates outside `[0, EXTENT)`
     onto the tile that contains them, wrapping across the antimeridian and reporting
     failure past a pole; `getElevation` runs it first. Covered by `TerrainElevation.*` in
     `test/renderer/terrain_elevation.test.cpp`. The in-DEM `px`/`py` clamp is still there,
     but it is now a bound on the ancestor sub-tile mapping rather than the thing quietly
     answering out-of-tile queries with an edge elevation.
   - **(deferred, deliberately)** The coverage index. The obvious cache - tile id to
     `const DEMData*`, rebuilt per frame - is a use-after-free waiting to happen: the
     DEMData is owned by a `unique_ptr` bucket on the tile, so a tile evicted between
     frames leaves a dangling entry, and the placement ordering trap below means a
     consumer would read the index a frame before `update()` refreshes it. The per-call
     linear scan is only a problem once there are hot callers, so build the cache with the
     first real consumer, scoped to a frame, rather than inventing the hazard ahead of
     need.
   - **(open)** Rendered-surface sampling. Worth confirming how much divergence native
     actually has before porting #8213's machinery: gl-js picked its DEM tile by *zoom*,
     where `getElevation` already walks the DEM render set for the deepest covering tile -
     which may already be what the GPU draws. Measure before building.
2. **Phase 4 proper** - give `TransformState` a decoupled elevation (centre as a lng/lat
   anchor plus a terrain height) and then the centre-clamped-to-ground behaviour.
   - **(measured 2026-09-06) The decoupled elevation already exists and works.** `z` *is*
     the orbit-centre height: `updateCameraState` orbits the camera about `(x, y, z)`, and
     `CameraOptions::centerAltitude` sets it and is interpolated by `easeTo`/`flyTo`.
     Probed on a static map at pitch 60: setting `centerAltitude` to 1500 m held the centre
     lat/lng and zoom bit-stable over ten frames, and survived five pans and three zooms
     unchanged. **The runaway pan described above does not reproduce through `jumpTo` /
     gestures**, so the premise that this needs "a real change to `TransformState`'s
     centre/plane math" is wrong as a blanket claim - whatever the reverted prototype hit,
     it was not the core model.
   - **(fixed 2026-09-06)** One path did break it, and only one: `updateStateFromCamera`,
     reached solely from `setFreeCameraOptions` when the position or orientation actually
     changes. It re-derived the centre from the ray's **sea-level** intersection, which
     both zeroed the altitude and moved the centre - measured at 1500 m -> 0 m and a 2.6 km
     latitude jump from a single nudge. It now intersects the plane at the current centre
     altitude and derives zoom from the height above that plane, which makes
     get/setFreeCameraOptions an exact round trip. This is the path an FPV/flight camera
     drives every frame (`TerrainFlightActivity`), so it matters well before terrain is
     wired in. Pinned by `Map.FreeCameraPreservesCentreAltitude`, which fails on the old
     code on altitude, latitude and zoom.
   - **(done 2026-09-06)** The feature: `Map::setCenterClampedToGround` (on by default then,
     as in gl-js; off by default since 2026-09-10, because the jump it makes lands
     asynchronously, part-way through gestures too, and browsing with it on ran away).
     `RenderTerrain::getElevationForLatLng` samples the rendered surface under
     the centre; `Renderer::Impl` reports it through the new
     `RendererObserver::onTerrainCenterElevationChanged`, gated so a still map does not
     post a message per frame; `Map::Impl` applies it as a `centerAltitude` jump, ignoring
     sub-metre changes. No ordering trap here - the sample is taken after
     `RenderTerrain::update` in the same frame, unlike placement. Exposed on Android
     alongside the skirt option, with a "Centre on ground" toggle and `clamp_*` adb
     commands. Covered by `TerrainCamera.*`, which drive a synthesised flat 1000 m DEM;
     all three fail if the observer call is removed except the one asserting the feature
     is off.

     Two traps worth remembering. `RendererObserver` is marshalled onto the map thread by
     a per-signal forwarding class in `android_renderer_frontend.cpp`, so a new callback
     that is not added there compiles everywhere and silently never arrives on Android.
     And `Projection::project` is overloaded on the zoom argument's *type*: the `int32_t`
     overload returns tile units, the `double scale` one returns pixels. Taking the wrong
     one puts the sample in tile (0, 0) and reads 0 m with no error.
   - **(#4711)** Gestures anchor the centre on the terrain once, when they start
     (`Map::anchorCenterOnTerrain`, called by `MLNMapView`): the centre slides along the line
     of sight onto the ground and the zoom follows, so the camera stays where it is. Removing
     the terrain brings the centre back to sea level the same way. Two differences from gl-js,
     both deliberate:
     - **Not gated on the clamp.** gl-js anchors gestures (`putCenterBackOnTerrain`,
       `moveCenterOntoTerrain`) and resets the elevation to 0 when terrain is removed
       (`applyTerrainChange`) only with `centerClampedToGround` on, its default. Here the
       clamp is off by default, and gating on it would bring back gestures that turn round a
       sea-level point under the hills. The anchor is a one-off at a gesture's start that keeps
       the view; the clamp is the continuous follow.
     - **Removing terrain keeps the eye.** gl-js sets the elevation to 0 and keeps the centre
       and zoom, so the camera drops by the centre's altitude. Here the centre
       slides back down the line of sight and the zoom follows, so the camera does not move.
       Only where the zoom limits or the bounds refuse that move does it keep the centre and
       zoom, as gl-js does.
     - **The app's own moves keep the gesture's altitude.** `easeTo`, `flyTo` and `jumpTo`
       without `centerAltitude` keep the current one, so after a gesture over a ridge a fly to a
       town in a valley puts the town rise · tan(pitch) towards the camera (about 3 km for
       1,800 m at pitch 60). gl-js takes the terrain height at the target as it flies
       (`_prepareElevation`); that needs a height lookup on the map thread (#4558). Until then
       the app sets the altitude itself (#4712 exposes it on iOS and Android).
     - **Not every zoom gesture anchors on iOS yet.** `MLNMapView` anchors pan, pinch, rotate
       and two-finger drag, but not the one-finger quick zoom, double tap or two-finger tap.
       Android anchors quick zoom too (#4712, through `onScaleBegin`). A follow-up.
3. **Elevated line labels** - thread the query through placement, then gl-js #7040's
   coordinate normalisation on top.

Ordering trap for step 2: placement runs at `RenderOrchestrator::update` (~line 561) but
`renderTerrain->update()` does not run until `updateLayers` (~line 1052), so anything reading
terrain during placement sees the previous frame's state - the same first-frame ordering bug
`prepareSource()` was extracted to fix. Resolve that before wiring either consumer.

### Cleanup before merging

- **(done)** Removed the TEMP terrain diagnostics: the throttled drape-coverage
  warning and `DrapeCoverage::emptyGroups` in render_target.cpp, and the
  per-frame terrain-summary / `skippedNoDEM` logs in render_terrain.cpp.
- **(done)** Removed the terrain bring-up debug scaffolding: the `TERRAIN:`
  texture/upload logs in mtl/drawable.cpp and the `getName() == "terrain"` logs
  in mtl/layer_group.cpp (both back to their upstream bodies bar the
  `renderToTerrain` constructor arg); the checkerboard `createTestMapTexture`
  fallback, the dead `findDEMSource`, and the no-op `update(UpdateParameters)`
  in render_terrain.cpp; the opt-in `MLN_VALIDATE_UNIFORM_BLOCK_BINDINGS` block
  in gl/drawable_gl.cpp; and the Metal terrain shader's elevation-gradient debug
  fallback (it now samples the drape texture like the GL/Vulkan/WebGPU shaders).
  The `// TEMP: Disable depth testing` comment is gone — the drape pass not
  testing/writing the main depth buffer is intentional and unchanged. The
  duplicated DEM sub-tile mapping (`dz`/`scale`/`dx`/`dy`) in render_terrain.cpp
  is now a single `demSubTileOffset` helper. The remaining logs in
  render_terrain.cpp are one-time warning/error logs; terrain_layer_tweaker.cpp
  has no per-frame logging.
- Extend the draped-flag gamma handling to the line gradient/pattern/SDF variants
- **(done)** Heatmap is elevated, not draped, as in gl-js (which does not drape it): each
  kernel is lifted to the DEM height at its centre in the kernel vertex shader, and the
  colour-ramp composite stays a screen-space pass.

## Testing

### Which render tests are oracles, and which measure us against ourselves

Only some of `metrics/integration/render-tests/terrain/` is a check against maplibre-gl-js.
Measured 2026-09-08 by comparing each `expected.png` with gl-js's:

| test | in gl-js | our baseline vs gl-js |
|---|---|---|
| `default` | yes | **byte-identical** - a true oracle |
| `occlusion-debug` | now yes, generated by gl-js | oracle as of this change |
| `fill-extrusion` | now yes, generated by gl-js | oracle as of this change (was 60% off) |
| `pitched-world` | yes | oracle as of this change (was 30% off) |
| `skirts-auto` | yes | oracle as of this change; style adopted too (was 29% off) |
| `skirts-none` | yes | oracle as of this change; style adopted too (was 26% off) |

So four of the six green/red results were, until now, native compared with native. `default` is
the one long-standing oracle - which is why its failure matters and why its baseline must not be
refreshed to make it pass.

**Generating gl-js references.** The two tests that had no gl-js counterpart were ported into a
`terrain-oracles` branch of a gl-js checkout and rendered there, which works because gl-js
already ships every fixture they need: the `terrain-shading` DEM tiles at 12-2178-1434/1435 and
12-2179-1434/1435 - the same four native requests - and `number/{z}.png`. Recipe:

```
npm ci --engine-strict=false     # .npmrc forces engine-strict; a dev dep wants a newer node
npm run build-dev                # without this every test times out waiting for maplibregl
UPDATE=true npx vitest run test/integration/render/render.test.ts -t "terrain"
```

Test ids come from `path.dirname`, so on Windows they contain backslashes and a filter like
`-t "terrain/default"` silently matches nothing - filter on one segment. Check the harness before
trusting what it makes: that run regenerated all 84 existing gl-js terrain baselines
byte-identically, which is what makes the new ones credible.

**All six terrain tests now run gl-js's styles against gl-js's baselines (2026-09-08).** Parity
with gl-js was the point of these tests, so they should not be graded against pictures of our
own output. `pitched-world` and `fill-extrusion` needed only the baseline - their styles already
matched. `skirts-auto` and `skirts-none` needed the style too: ours had been changed to a
different DEM source (`jaxa/` at `tileSize: 512` where gl-js uses `terrain/` at 256), so they
were not the same test at all.

The suite now reads **0 pass / 6 fail**, where it read 3 pass / 3 fail against local baselines.
That is the honest number: of the three that were green, two passed against baselines with no
terrain in them and the third sat 60% away from gl-js.

#### The skirts fixture was decoding as 840 km of terrain

Adopting gl-js's skirts style turned a vague failure into a precise one, and then into a
different finding altogether. The `terrain/` fixture folder holds **two encodings**: eleven
terrarium tiles and five terrain-RGB. A style declares one encoding for a whole source, and
these tests declared none, so both engines took the spec default, `mapbox`. The four tiles the
skirts tests actually use are terrarium ones, and read as terrain-RGB they decode to
838,947..888,534 m.

So the gl-js baselines these tests were graded against are pictures of a Grand Canyon some
840 km tall - which is why there is no terrain in them, and why a test named for skirt
artifacts showed no skirts. Declaring `encoding: terrarium` moves native's own render by 16.9%
and *away* from the gl-js baseline (25.4% differing, against 13.7%), because the baseline bakes
the wrong encoding in.

Both engines are now on a JAXA AW3D30 set instead: one encoding throughout, z0-z12 global
coverage, and `encoding`, `tileSize` and `maxzoom` all declared rather than defaulted. Both
repos hold the same tiles from the same build, verified pixel-identical - native as the WebP
the source serves, gl-js re-encoded to lossless PNG. Fixture provenance is worth being strict
about here: a DEM carries elevation in the low bits, so a lossy re-encode does not soften the
image, it moves the ground.

**The cache misses were not evidence about the DEM.** Native's ancestor chain (`6-11-25`,
`7-23-50`, `8-47-100`, `9-94-200`) is byte-for-byte identical whether the encoding is declared
correctly or not, so it is not the absurd elevations driving it. It is the structural thing:
the source declared no `maxzoom`, so `computeMeshCover` runs `zoomRange{0, meshMaxZoom(mode, getMaxZoom())}`, which is z22 here, and
the cover DFS descends from z0. That divergence is still open - it just no longer stops these
tests from running.

#### What is left is one number

On the JAXA set the tests render, and the two engines render the same scene. The difference is
a **whole-scene vertical translation of 13 px**: native's terrain sits lower.

| measurement (`skirts-none`) | mean abs error |
|---|---|
| native vs gl-js, as rendered | 10.01 |
| native vs gl-js, after translating dy=+13 | 1.37 |
| native vs gl-js, `exaggeration: 0` | 1.02 |

With terrain flattened the best alignment is dx=dy=0, and the two engines agree to 1.02 - so
the camera, the projection, the drape and the geometry rasterisation all match. Correcting the
13 px brings the terrain case to 1.37, essentially that same floor. The entire remaining gap
between the engines on this test is therefore **a single scalar elevation**, not a difference
in shape, tile selection or projection.

The diff image says the same thing: the polygon and line interiors are unchanged and only their
outlines light up.

Two candidates, both already on the list above: the centre-clamp ordering (gl-js clamps the
camera centre to the terrain before it draws, native a frame later) and the DEM sampling zoom
(`deltaZoom`). This is now the sharpest test available for both - it is one number, on an
identical style, against a DEM both engines decode the same way.

**`occlusion-debug` now actually tests occlusion.** As written it used `exaggeration: 0.45`, and
the relief was gentle enough that nothing stood in front of the labels - all 25 rendered, and it
would have passed with occlusion disabled. At `exaggeration: 3` ridges hide seventeen of them and
eight survive. `text-allow-overlap` and `text-ignore-placement` were already set, so collision
cannot hide any; rendering the same camera with the terrain flattened shows all 25 again, which
is what proves the missing ones are occluded rather than off screen.

- **Render tests**: `metrics/integration/render-tests/terrain/` contains
  `default`, `pitched-world`, `skirts-auto`, `skirts-none` (all ported from
  maplibre-gl-js) and `occlusion-debug` (the local symbol-occlusion diagnostic,
  `c9fea76`). They are un-ignored (no terrain entries left in `metrics/ignores/`)
  and run as part of the normal render-test suite, with native-rendered baselines
  captured on-device (`default`/`pitched-world` un-ignored in `5b17c5a`, skirts in
  `5303d65`; `pitched-world`'s baseline refreshed in `5d39f97`).
  - **2026-08-01 - ROOT CAUSE of the blank renders FOUND AND FIXED.** The prior
    explanation below (missing fixture tiles) was incomplete: still renders drew
    terrain **entirely blank** even where every needed tile was cached. The real
    cause was a first-frame ordering bug: `Renderer::Impl::render` builds the
    frame's drape-target pool from `computeMeshCover()` *before*
    `RenderTerrain::update()` runs, but `demSource` was only bound inside
    `update()` - so on the first frame after a style load the cover was empty,
    zero drape targets existed, `update()` then found no render target for any
    mesh tile (all `getRenderTarget()` misses) and created zero terrain
    drawables. Continuous rendering recovered on frame 2, which is why devices
    never showed it; single-frame still renders (every render test, local and
    CI) stayed permanently blank. Fixed by extracting the source binding into
    `RenderTerrain::prepareSource()` and calling it in `Renderer::Impl::render`
    before the pool is built. Diagnosed with temporary counters: `impl:
    drapeTargets=0` vs `update: meshTiles=6 rtMisses=6` in the same frame.
  - **2026-08-02 - the six terrain failures are THREE independent bugs, not one.**
    Established by diffing the local GL runner against the macOS/Metal CI images
    (node-ci run on the 62e1fdc merge) - the earlier single "missing fixtures"
    explanation is wrong as a blanket claim:

    | test | GL (local) | Metal (CI) | cause |
    |---|---|---|---|
    | occlusion-debug | renders correctly | black bands | Metal-only |
    | fill-extrusion | passes | black bands | Metal-only |
    | default | blank | blank | camera inside the terrain - confirmed 2026-09-07, margin -4244 m at the test's camera; see above |
    | skirts-auto / skirts-none | blank | blank | missing ancestor-pyramid fixtures (they now "pass" vacuously against blank baselines - see 2026-09-05 below) |
    | pitched-world | (unclassified) | over-filled | zoom -2.5, see zoom-0 relief item |

    1. **Metal black bands - ROOT CAUSE FOUND AND FIXED (96f0a95).** The black
       was the terrain *skirts*, drawn unoccluded and smearing the drape tiles'
       black border texel (u or v = 0) down every curtain. mtl::Drawable::draw
       sets no depth-stencil state for 3D drawables (the layer group owns it);
       mtl::TileLayerGroup does that job, but the plain mtl::LayerGroup that
       holds RenderTerrain's mesh and depth-pass drawables never did - so on
       Metal the terrain drew with the encoder default (depth test Always,
       write off) and triangle order decided visibility. GL/Vulkan pick
       depthModeFor3D inside the drawable and were unaffected. Established by
       a fragment-probe sequence (flat red -> UV visualisation -> skirt-flag
       blue) after drape dumps proved the drape textures pixel-identical to
       GL. The same fix should restore the Metal terrain depth pass (symbol
       occlusion). The next paragraph's earlier drape-texture theory is
       superseded.
       *(earlier, superseded analysis:)* Metal black bands = drape texture not bound. The Metal terrain fragment
       samples `mapTexture` (mtl/terrain.hpp fragmentMain); an unbound/never-rendered
       drape texture reads black. GL renders the identical scene perfectly, so mesh,
       cover and DEM are all fine - only Metal's per-tile drape texture binding fails
       for a subset of tiles. Same family as the Vulkan `binding = 1` bug fixed in
       62e1fdc, different mechanism. **Metal-specific; do not chase it in shared code.**
    2. **skirts-auto / skirts-none: genuinely missing fixtures, and the tile set
       differs from gl-js.** Their DEM source has **no `maxzoom`**, so
       `computeMeshCover`'s `zoomRange{0, meshMaxZoom(mode, demSource->getMaxZoom())}` (z22 here) lets tileCover
       DFS from z0 and native requests a whole **ancestor pyramid** -
       `terrain/6-11-25`, `7-23-50`, `8-47-100`, `9-94-200/201`, `9-95-200`,
       `10-189-400/403`, `10-190-403`, `10-191-401` - none of which are in
       `cache-style.db` (it holds `terrain/` at 16 entries only). gl-js requests only
       its ideal-zoom set for the same camera, which is why its fixture set has no
       such pyramid. This is the concrete form of the long-suspected
       native-vs-gl-js cover/zoom-level difference: **native over-requests
       ancestors**. Two ways out - make the cover stop over-requesting (the real
       fix, Phase 3 tile-cover convergence), or add the pyramid tiles to the cache.
    3. **terrain/default is NOT a fixture problem.** It reports **zero** cache
       misses and still renders blank. Its distinguishing parameters are
       `exaggeration: 2` + `pitch: 60` + `zoom: 13`; the two tests that DO render
       (occlusion-debug, fill-extrusion) both use `exaggeration: 0.45`. That points
       at camera-inside-terrain (Phase 4) rather than data: at 2x exaggeration the
       Alps terrain rises above the sea-level-anchored camera and the view ends up
       under the surface. Testable locally by lowering the exaggeration.

       **CONFIRMED 2026-08-02, and the root cause is a missing feature, not a
       bug: the camera is never anchored to the terrain.** Everything the
       renderer does is healthy - the diagnostics report `meshTiles=3 created=3
       noRenderTarget=0 demTextures=3 demDim=512`, and all three drape targets
       render real content (`drawCalls=3/6/1`, clear 1,1,1,1). The frame is
       white because the mesh clips away entirely. Editing only the
       exaggeration proves it: at `2` the output PNG is 850 B (blank), at `0.45`
       it is 6.3 kB of rendered terrain - and even then the framing is a
       close-up where gl-js's baseline shows a wide pitched vista, i.e. the
       camera is still too low, just no longer underground.

       `TransformState` has a `centerAltitude`, but grep shows it is only ever
       written from explicit `CameraOptions` / flyTo interpolation
       (`transform.cpp` 130/186/378) - **nothing derives it from the terrain**.
       gl-js runs `transform.updateElevation()` every frame, setting
       `_centerAltitude` from the DEM under the map centre. Without that, the
       ground rises toward a camera that stays at its sea-level altitude:
       Innsbruck's valley floor (~575 m) puts the camera ~260 m too low at
       exaggeration 0.45 (merely too close) and ~1150 m too low at 2, which is
       below the surrounding peaks (~2600 m, doubled) - hence the empty frame.
       This is exactly why every terrain test that passes today uses a small
       exaggeration.

       Fixing it is Phase 4 work, not a patch: the transform would have to learn
       the terrain elevation at the centre each frame (the renderer knows it,
       `TransformState` does not), and that value feeds `cameraToCenterDistance`,
       the projection matrices, free-camera, and the pitch limit that keeps the
       camera above ground. Until then `terrain/default` should stay enabled and
       failing - it is the regression guard for this gap.

  - **DEM encoding hygiene (2026-08-02).** The fixture DB holds **three distinct
    DEM tile families** plus a terrarium one, and every terrain test style omits
    `encoding`, so all of them decode as the `raster-dem` default `mapbox`
    (Terrain-RGB):

    | family | used by |
    |---|---|
    | `terrain-shading/{z}-{x}-{y}.terrain.png` | default, occlusion-debug, fill-extrusion |
    | `terrain/{z}-{x}-{y}.terrain.png` | skirts-auto, skirts-none |
    | `{z}-{x}-{y}.terrain.png` | pitched-world |
    | `{z}-{x}-{y}.terrarium.png` | (present in cache-style.db, unused by these tests) |

    **VERIFIED BY DECODING THE PIXELS (2026-08-02) - `tiles/terrain/` is
    genuinely MIXED.** Every tile was decoded both ways (terrarium
    `(R*256+G+B/256)-32768` vs Terrain-RGB `-10000+(R*65536+G*256+B)*0.1`) and
    classified by which yields a plausible land elevation:

    | family | tiles | encodings | used by |
    |---|---|---|---|
    | `terrain/` | 16 | **11 terrarium + 5 terrain-rgb - MIXED** | skirts-auto, skirts-none |
    | `terrain-shading/` | 40 | all terrain-rgb (uniform) | default, occlusion-debug, fill-extrusion |
    | bare `*.terrain.png` | 11 | all terrain-rgb (uniform) | pitched-world |
    | `*.terrarium.png` | 1 | terrarium | (unused) |

    The mixing is *inside one directory*, under identical `{z}-{x}-{y}.terrain.png`
    naming, so it is invisible from the filename - only the pixel values (or the
    tint: terrarium reads red/yellow, Terrain-RGB blue/green) reveal it. A
    misdecode is not subtle: terrarium tiles read as Terrain-RGB come out at
    ~870,000 m, and Terrain-RGB tiles read as terrarium at ~-32,000 m.

    **Consequence for skirts-auto / skirts-none:** they declare no `encoding` (so
    Terrain-RGB) but 11 of the 16 tiles they can load are terrarium. Any of those
    that loads decodes to ~870 km and throws the mesh far outside the frustum -
    a better explanation for their blank output than the missing ancestor pyramid
    alone. The two causes likely compound: missing ancestors AND garbage
    elevations from the tiles that are present. Fix by splitting the directory by
    encoding (or setting `encoding` per source) *and* supplying the ancestors.

    **Correction:** an earlier note here guessed `pitched-world`'s over-filled
    geometry was a terrarium tile misread as Terrain-RGB. That is disproven - its
    bare `*.terrain.png` family is uniformly Terrain-RGB. Its `zoom: -2.5` camera
    remains the open suspect (see the zoom-0 relief item).

    **Rule to keep:** one `raster-dem` source applies a single unpack vector to
    everything it loads, so a test must only ever see tiles of one encoding.
    Verify with the decode-both-ways check above when adding DEM fixtures; the
    failure mode is silent.

  - **2026-09-05 - `skirts-auto` / `skirts-none` pass, but VACUOUSLY. Do not read them
    as covering the skirt option.** Measured on the local Linux/WSL GL runner (they
    pass there with or without this branch's changes, so the "still fail" line below is
    stale for these two): both tests render **byte-identical** output (same md5), and
    their two `expected.png` are byte-identical to each other as well - the baselines
    were captured while terrain was not rendering at all, so each image is just the
    draped geojson line and polygon on a transparent background, with no terrain
    surface and therefore no skirts to differ over. They would pass whether or not
    `TerrainSkirtLength` works, and they did not detect the option being unimplemented
    for as long as it was. Re-baseline them only once terrain actually renders in the
    still-render path (the fixture problem below); until then the skirt option is
    covered only by on-device eyeballing (`skirts_toggle` in TerrainTestOptions).
  - **2026-09-07 - `terrain/default` IS the camera inside the terrain.** (This corrects the
    2026-09-06 entry that claimed otherwise. That reasoning treated the *white* frame as
    disqualifying, on the grounds that the Phase 4 symptom is a black near field. Wrong:
    the near rays clear to **the background**, whatever colour it is, and this style's
    background is white. Identified from manual testing: from inside terrain you
    see the background plus the skirts, and the skirts are far less prominent here.)

    Measured at the test's own camera (zoom 13, pitch 60, exaggeration 2):

    | | value |
    |---|---|
    | terrain height under the centre | 5487 m (a ~2744 m peak, doubled by `exaggeration: 2`) |
    | camera altitude | 1243 m |
    | margin | **-4244 m** - the camera is over four kilometres inside the mountain |

    The margin goes negative from about zoom 11 (-508 m) and deepens as you zoom, because
    the camera sits a fixed *pixel* distance from the centre while metres-per-pixel shrinks.
    Only by zoom 13 is the whole view inside the surface, which is why the frame is
    uniformly background-white rather than partly terrain.

    **The centre-clamp addresses this, but cannot fix the render test.** The run logs
    `centreAlt=0` on the only frame it draws: `RenderTerrain` reports the height through
    `onTerrainCenterElevationChanged` *after* the frame, so a single-shot still render never
    applies it. The same limitation means an interactive map's first frame after terrain
    loads is uncorrected too - it settles on the next one. To make `terrain/default` pass,
    either the runner has to draw another frame once the camera settles, or the clamp has
    to be applied before the first frame rather than reported after it.

    What was measured, bisecting the camera zoom (the test uses zoom 13):

    | camera zoom | draped raster tiles | result |
    |---|---|---|
    | 12.4 | z11 x1, z12 x1, z13 x5 | renders correctly |
    | 12.6 | z11 x1, z12 x1, z13 x3, z14 x10 | blank |
    | 13 | as above | blank |

    Everything upstream of the drape is identical either side of that cliff: the mesh cover is
    correctly clamped to the DEM's `maxzoom` (`ideal=12, maxZoom=12`, 4 tiles, same tile ids
    at 12.4 and 12.6), the terrain drawables get their render targets (`rtHit` on all of
    them), and the drawable tile ids are clean (`overscaledZ == canonicalZ == 12, wrap 0`).
    The drape targets are not being skipped either - instrumenting the coverage gate in
    `RenderTarget::render` shows them taking the RENDER path, not SKIP-sig/SKIP-same/
    SKIP-worse/DEFER. So the drape has content and is being drawn, and the terrain surface
    still comes out white.

    Ruled out along the way: missing fixtures (`number/{z}.png` is in `cache-style.db` for
    z0-14, and the run reports no cache misses, warnings or errors at all - it fails
    silently); the draped tiles being *deeper* than the target (capping the raster at
    `maxzoom` 13, then 12, so its tiles sit at or above the z12 targets, stays blank); and
    the z14 tiles specifically (blank with only z13 tiles present).

    The drape measurements above still hold, but read them as "what the pipeline looks like
    while the camera is underground" rather than as evidence against the camera: cover,
    drawables, targets and drape renders are all healthy, and the geometry simply is not
    visible from where the camera is. One loose thread remains genuinely odd and is worth
    a look on its own: at zoom 13 only **3** terrain drawables are created where the cover
    holds 4, so one mesh tile drops out between the cover and the drawable loop.

  - **2026-09-07 - option A (settle the still render) was written, measured, and NOT landed:
    it exposes a deeper gap.** In Static mode `Map::Impl::onDidFinishRenderingFrame` delivers
    the still image as soon as the renderer reports Full, ignoring repaint requests, so the
    clamp - reported after the frame - never applies. Holding the image back for a bounded few
    frames while the terrain-clamped centre settles does make it apply, and `terrain/default`
    then renders real terrain instead of white.

    But it does not render *gl-js's* terrain. Native's `expected.png` for this test is
    byte-identical to gl-js's own (`md5 460de260...`), gl-js defaults `centerClampedToGround`
    to true and the render harness does not override it - so that baseline already is a clamped
    render. Ours, clamped, frames the scene quite differently, and turning the clamp on in still
    renders moves all six terrain tests (the three that pass today included).

    The elevation is not the problem: sampling reports 5487 m, and decoding the z12
    `terrain-shading` fixture directly at the test centre gives raw 2743 m, doubled by
    `exaggeration: 2` to 5486 m. So `getElevationForLatLng` is right and gl-js would read the
    same number. What differs is how that height is *applied* - native's `centerAltitude` and
    gl-js's `transform.elevation` do not move the camera to the same place.

    **Followed up the same day: the camera is not the culprit either.** With the settle patch in
    place the clamp converges in one frame and lands exactly where the arithmetic says it
    should - `centreAlt` 5487.5 m, `cameraAlt` 6733.0 m, i.e. the terrain height plus
    `cameraToCenterDistance * cos(60)` = 1245 m - and holds there, with zoom and mesh cover
    unchanged (`ideal=12`). gl-js's model is equivalent: `mercator_transform.ts` translates the
    world by `-elevation` *after* the z-scale by `pixelPerMeter`, leaving the camera
    `cameraToCenterDistance` from the elevated centre, exactly as `updateCameraState` does
    here. Both feed on the same number (gl-js's `getElevation` multiplies by exaggeration too).

    So: the elevation is right, the camera it produces is right, and the white frame is gone -
    both images are 0% white. What remains is that 93% of pixels still differ from the
    reference, and the most visible symptom is inverted LOD: our near field draws *low*-zoom
    number tiles where the reference draws high-zoom ones. That points downstream of the
    camera, at tile selection / drape content for a raised camera, not at the camera model.

    Part B is therefore not "fix the camera semantics" - that reading is now disproven. It is
    the ordering change (apply the clamp before drawing, as gl-js does in `_render`) plus
    whatever is choosing tiles for the raised camera. A still should not land alone: it trades
    a white frame for a differently wrong one and costs three passing tests.
  - **2026-09-05 - `terrain/fill-extrusion`'s baseline was refreshed for the 2px DEM
    border (gl-js #8302).** The wider border changed 45 of 262144 pixels: the buildings
    near a DEM tile seam sit ~1px lower. That is the fix working, not a regression -
    with a 1px border the bilinear `tr`/`br` fetch at the tile's far edge ran off the
    texture and was **clamped** to the single border ring, flattening the elevation
    along every seam; with 2px it reaches a real backfilled neighbour pixel. Proven by
    experiment: collapsing the outer ring onto the inner one (emulating the old clamp)
    makes the old image return exactly. The refreshed `expected.png` differs from the
    device-captured one in those 45 pixels and **nowhere else**, so it carries no
    software-rasterizer drift. `default`, `occlusion-debug` and `pitched-world` fail
    identically with and without this branch's changes.
  - **Current status after the fix (local Windows GL runner):**
    `terrain/fill-extrusion` (new, see below) **passes**; `default`,
    `pitched-world`, `skirts-auto`, `skirts-none`, `occlusion-debug` still fail -
    their baselines were captured on-device, and `default`'s actual is still
    blank even with the fix, so at least one further cause remains (its own
    fixture coverage / style URLs are suspects: `occlusion-debug` centers on the
    cached `terrain-shading` z12 block but its edge tiles are absent, and the
    missing-fixture analysis below still applies to the remaining diffs).
  - The earlier analysis, still relevant for the residual failures: the style
    JSON is byte-identical to the gl-js originals (only `default` differs, in
    whitespace). Native's terrain tile-cover requests tiles the fixture DB does
    not have - the overview pyramid and the near/frontier edges (e.g.
    `terrain-shading/12-2178-1433`, the `terrain/` z6-z9 ancestors) - and those
    exact tiles are absent from gl-js's own fixtures too (for the identical
    camera gl-js requests a *different* tile set). That part is a symptom of the
    Phase 3 tile-cover / Phase 4 terrain-anchored-camera work. Render tests read
    tiles from the SQLite `metrics/cache-style.db` (flat tiles under
    `metrics/integration/tiles/` are loaded into it, manually - there is no
    official populate tool; match the existing `tiles` table row format with
    `insert or replace`).
  - **`terrain/fill-extrusion` (new)**: guards fill-extrusion elevation on
    terrain - buildings must rest on the slope, not at sea level. Inline-GeoJSON
    buildings + the draped numbered raster over the cached Innsbruck
    `terrain-shading` block, camera pitch 45 / zoom 12 / exaggeration 0.45.
    Baseline generated with the local Windows OpenGL runner (`-p
    metrics/linux-opengl.json -u default`), the backend that elevates FE
    correctly today; provisional until Linux CI confirms. This test is the
    regression guard for the FE-elevation gap on the instanced path: it caught
    Vulkan (fixed 62e1fdc) and Metal (fixed 2026-08-02) rendering their
    buildings at sea level, and should FAIL on any backend that stops sampling
    the DEM.
  - The gl-js `terrain/symbol` test is still worth porting now that symbols are
    elevated (needs its DEM fixtures loaded into `metrics/cache-style.db`).
- **Android**: the test app has five "3D Terrain" activities in the Style
  category (`TerrainActivity`, `TerrainVectorMapActivity`,
  `TerrainOsmRasterActivity`, `TerrainDebugTilesActivity`, `TerrainFlightActivity`
  - see "Continuing this work" for what each covers). Developed and tested on the
  `opengl` flavour; the other flavours build but are far less exercised on device.
- **Load-mode benchmark**: `metrics/benchmarks/terrain-load-mode-bench.sh` runs the
  FPV-flight activity once per `TerrainLoadMode` (quality / balanced / performance)
  over the same deterministic baked path with the stats HUD on, capturing a clean
  steady-state window of the `PERF-HUD fps/worstFrameMs/jank/maxEncodeMs` log into a
  per-mode summary (fps mean/p5/min, worstMs median/p95/max, jank-per-second, encode
  p95/max). It is built for **cross-device comparison of the budgets**: run it on a
  high-end and a low-end device at the same commit and diff the summaries. Baseline on
  an Adreno 750 (SM-S948U): Quality is the smoothest (~89 fps, ~10 jank/s) and the
  throttling modes *add* jank (~15 jank/s, worse frame-time spikes) - the budgets are
  meant to help weaker GPUs where the snap-load burst stalls a frame, not fast ones.
  Usage: `metrics/benchmarks/terrain-load-mode-bench.sh <out-dir> [abi] [secs] [build]`.
- Or load any style with a `terrain` root property, e.g. the example above.

## API Usage

### C++ API

```cpp
// Create terrain configuration
auto terrain = std::make_unique<mln::style::Terrain>("demSourceID", 1.5f);

// Apply to style
style->setTerrain(std::move(terrain));

// Query terrain
auto* currentTerrain = style->getTerrain();
if (currentTerrain) {
    float exaggeration = currentTerrain->getExaggeration();
    std::string sourceID = currentTerrain->getSource();
}

// Remove terrain
style->setTerrain(nullptr);
```

### Android API

```kotlin
// Requires a raster-dem source in the style (its TileJSON may carry the encoding)
style.addSource(RasterDemSource("terrain-source", "https://tiles.mapterhorn.com/tilejson.json"))
style.setTerrain(Terrain("terrain-source", exaggeration = 1.0f))

val terrain = style.getTerrain() // null when terrain is not enabled
style.setTerrain(null)           // disable terrain
```

### iOS and macOS API

```swift
// Requires a raster-dem source in the style
style.addSource(MLNRasterDEMSource(identifier: "terrain-dem", tileURLTemplates: urls, options: nil))
style.terrain = MLNTerrain(sourceIdentifier: "terrain-dem", exaggeration: 1.0)

let terrain = style.terrain // nil when terrain is not enabled
style.terrain = nil         // disable terrain

mapView.terrainLoadMode = .balanced    // per-frame loading budget, .quality by default
mapView.terrainSkirtLength = .none     // no skirts, for a transparent background
```

Set it after the style has loaded (`mapView(_:didFinishLoading:)`); loading a style replaces the
terrain. A style whose JSON has a `terrain` object starts with it set.

The map also answers the height of the drawn ground and takes the camera from an eye position, on
Android and iOS:

```kotlin
val height: Double? = map.getTerrainElevation(LatLng(45.9763, 7.6586)) // null until the DEM has loaded
map.setFieldOfView(60.0) // set before the eye position
map.setCameraFromEye(center, centerAltitude, eye, eyeAltitude)
```

```swift
let height = mapView.terrainElevation(at: coordinate)?.doubleValue
mapView.fieldOfView = 60
mapView.setCenter(center, centerAltitude: 2700, fromEyeCoordinate: eye, eyeAltitude: 3100)
```

The mdBook page `docs/mdbook/src/terrain.md` and the Android and iOS example pages describe these for users.

### Saving and restoring the camera

With terrain on, gestures move the camera's centre up onto the terrain under it
(`anchorCenterOnTerrain`), and removing the terrain brings it back to sea level.
The view does not change, but the centre and zoom do: at Mt Buller (1,800 m) the
centre moves ~2 km towards the camera and the zoom rises ~0.5. A saved centre and
zoom put back at another centre altitude are a different camera, lower for a
lower altitude. In core the camera options carry the altitude, so one jump
restores all of it:

```cpp
const auto saved = map.getCameraOptions(); // includes centerAltitude
// ... later
map.jumpTo(saved);
```

The iOS and Android camera types don't carry the altitude, so there it takes two
steps: save `MLNMapView.centerAltitude` (`MapLibreMap.getCenterAltitude()`) with
the camera, and restore it with `-setCenterAltitudeKeepingView:`
(`setCenterAltitudeKeepingView(double)`) before setting the saved centre and
zoom. That call returns false when the zoom limits or bounds, or a near-grazing
pitch, would not let the centre move there; the saved centre and zoom then
describe a different view.

### Style JSON API

```json
{
  "terrain": {
    "source": "terrain-source-id",
    "exaggeration": 2.0
  }
}
```

### Custom layers

Custom layers are not draped: `RenderCustomLayer` creates its layer group with render-to-terrain
off, so the layer draws on screen in the main pass, after the terrain mesh (`TERRAIN_LAYER_INDEX`),
with the mesh's depth in the attached depth buffer. A layer that sets its own depth test is hidden by
the terrain in front of it. Its `projectionMatrix` is GL clip space; off GL the layer applies the
mesh's remap, z' = (z + w) / 2, itself. `CustomLayerRenderParameters` carries the terrain
exaggeration (0 with terrain off), and the packed depth texture `RenderTerrain::renderDepth` draws
before the main pass (null until it has drawn): `terrainDepthTexture` on the Metal parameters, the
texture name on `style::gl::CustomLayerRenderParameters`, and the image view, sampler and layout on the
Vulkan ones. iOS hands them over as `MLNStyleLayerDrawingContext.terrainExaggeration` and
`MLNCustomStyleLayer.terrainDepthTexture`. WebGPU has no custom layers yet, and the default layer manager registers them on OpenGL and Vulkan only.

## References

- [MapLibre GL JS Terrain](https://maplibre.org/maplibre-gl-js/docs/examples/3d-terrain/)
- [Mapbox Terrain RGB Format](https://docs.mapbox.com/data/tilesets/reference/mapbox-terrain-rgb-v1/)
- [Digital Elevation Model](https://en.wikipedia.org/wiki/Digital_elevation_model)

## Credits

Implementation based on maplibre-gl-js terrain rendering architecture.
Generated with assistance from Claude Code.
