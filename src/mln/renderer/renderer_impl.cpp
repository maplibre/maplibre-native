#include <mln/renderer/renderer_impl.hpp>

#include <mln/geometry/line_atlas.hpp>
#include <mln/gfx/backend_scope.hpp>
#include <mln/gfx/context.hpp>
#include <mln/gfx/cull_face_mode.hpp>
#include <mln/gfx/render_pass.hpp>
#include <mln/gfx/renderer_backend.hpp>
#include <mln/gfx/renderable.hpp>
#include <mln/gfx/upload_pass.hpp>
#include <mln/gfx/vertex_attribute.hpp>
#include <mln/renderer/paint_parameters.hpp>
#include <mln/renderer/pattern_atlas.hpp>
#include <mln/renderer/renderer_observer.hpp>
#include <mln/renderer/render_static_data.hpp>
#include <mln/renderer/render_tree.hpp>
#include <mln/renderer/render_tile.hpp>
#include <mln/renderer/texture_pool.hpp>
#include <mln/renderer/update_parameters.hpp>
#include <mln/shaders/program_parameters.hpp>
#include <mln/util/convert.hpp>
#include <mln/util/string.hpp>
#include <mln/util/logging.hpp>
#include <mln/util/instrumentation.hpp>

#include <mln/gfx/drawable_tweaker.hpp>
#include <mln/renderer/layer_tweaker.hpp>
#include <mln/renderer/render_target.hpp>
#include <mln/renderer/layer_group.hpp> // drape signature: TileLayerGroup::visitDrawables
#include <mln/renderer/bucket.hpp>      // drape signature: Bucket::getID content revision
#include <mln/util/hash.hpp>            // drape signature: hash_combine
#include <map>
#include <utility>
#include <mln/renderer/render_terrain.hpp>
#include <mln/renderer/dem_elevation_provider.hpp>
#include <mln/renderer/layers/terrain_layer_tweaker.hpp>
#include <mln/util/tile_cover.hpp>

#if MLN_RENDER_BACKEND_METAL
#include <mln/mtl/renderer_backend.hpp>
#include <Metal/MTLCaptureManager.hpp>
#include <Metal/MTLCaptureScope.hpp>
/// Enable programmatic Metal frame captures for specific frame numbers.
/// Requires iOS 13
constexpr auto EnableMetalCapture = 0;
constexpr auto CaptureFrameStart = 0; // frames are 0-based
constexpr auto CaptureFrameCount = 1;
#elif MLN_RENDER_BACKEND_OPENGL
#include <mln/gl/defines.hpp>
#include <mln/gl/drawable_gl.hpp>
#endif // !MLN_RENDER_BACKEND_METAL

namespace mln {

using namespace style;

namespace {

RendererObserver& nullObserver() {
    static RendererObserver observer;
    return observer;
}

// Whether the position lies inside the tile.
bool tileHolds(const UnwrappedTileID& tile, const LatLng& position) {
    const auto at = Projection::project(position, tile.canonical.z);
    return UnwrappedTileID(tile.canonical.z,
                           static_cast<int64_t>(std::floor(at.x)),
                           static_cast<int64_t>(std::floor(at.y))) == tile;
}

} // namespace

Renderer::Impl::Impl(gfx::RendererBackend& backend_,
                     float pixelRatio_,
                     const std::optional<std::string>& localFontFamily_)
    : orchestrator(!backend_.contextIsShared(), backend_.getThreadPool(), localFontFamily_),
      backend(backend_),
      observer(&nullObserver()),
      pixelRatio(pixelRatio_) {}

Renderer::Impl::~Impl() {
    assert(gfx::BackendScope::exists());
};

void Renderer::Impl::onPreCompileShader(shaders::BuiltIn shaderID,
                                        gfx::Backend::Type type,
                                        const std::string& additionalDefines) {
    observer->onPreCompileShader(shaderID, type, additionalDefines);
}

void Renderer::Impl::onPostCompileShader(shaders::BuiltIn shaderID,
                                         gfx::Backend::Type type,
                                         const std::string& additionalDefines) {
    observer->onPostCompileShader(shaderID, type, additionalDefines);
}

void Renderer::Impl::onShaderCompileFailed(shaders::BuiltIn shaderID,
                                           gfx::Backend::Type type,
                                           const std::string& additionalDefines) {
    observer->onShaderCompileFailed(shaderID, type, additionalDefines);
}

void Renderer::Impl::onRenderError(std::exception_ptr error) {
    observer->onRenderError(error);
}

void Renderer::Impl::setObserver(RendererObserver* observer_) {
    observer = observer_ ? observer_ : &nullObserver();
}

void Renderer::Impl::render(const RenderTree& renderTree, const std::shared_ptr<UpdateParameters>& updateParameters) {
    MLN_TRACE_FUNC();
    auto& context = backend.getContext();
    context.setObserver(this);

    assert(updateParameters);

#if MLN_RENDER_BACKEND_METAL
#if MLN_CREATE_AUTORELEASEPOOL
    NS::SharedPtr pool = NS::TransferPtr(NS::AutoreleasePool::alloc()->init());
#endif

    if constexpr (EnableMetalCapture) {
        const auto& mtlBackend = static_cast<mtl::RendererBackend&>(backend);

        const auto& mtlDevice = mtlBackend.getDevice();

        if (!commandCaptureScope) {
            if (const auto& cmdQueue = mtlBackend.getCommandQueue()) {
                if (const auto captureManager = NS::RetainPtr(MTL::CaptureManager::sharedCaptureManager())) {
                    // NOLINTNEXTLINE(bugprone-assignment-in-if-condition)
                    if ((commandCaptureScope = NS::TransferPtr(captureManager->newCaptureScope(cmdQueue.get())))) {
                        const auto label = "Renderer::Impl frame=" + util::toString(frameCount);
                        commandCaptureScope->setLabel(NS::String::string(label.c_str(), NS::UTF8StringEncoding));
                        captureManager->setDefaultCaptureScope(commandCaptureScope.get());
                    }
                }
            }
        }

        // "When you capture a frame programmatically, you can capture Metal commands that span multiple
        //  frames by using a custom capture scope. For example, by calling begin() at the start of frame
        //  1 and end() after frame 3, the trace will contain command data from all the buffers that were
        //  committed in the three frames."
        // https://developer.apple.com/documentation/metal/debugging_tools/capturing_gpu_command_data_programmatically
        if constexpr (0 < CaptureFrameStart && 0 < CaptureFrameCount) {
            if (commandCaptureScope) {
                const auto captureManager = NS::RetainPtr(MTL::CaptureManager::sharedCaptureManager());
                if (frameCount == CaptureFrameStart) {
                    constexpr auto captureDest = MTL::CaptureDestination::CaptureDestinationDeveloperTools;
                    if (captureManager && !captureManager->isCapturing() &&
                        captureManager->supportsDestination(captureDest)) {
                        if (auto captureDesc = NS::TransferPtr(MTL::CaptureDescriptor::alloc()->init())) {
                            captureDesc->setCaptureObject(mtlDevice.get());
                            captureDesc->setDestination(captureDest);
                            NS::Error* errorPtr = nullptr;
                            if (captureManager->startCapture(captureDesc.get(), &errorPtr)) {
                                Log::Warning(Event::Render, "Capture Started");
                            } else {
                                std::string errStr = "<none>";
                                if (auto error = NS::TransferPtr(errorPtr)) {
                                    if (auto str = error->localizedDescription()) {
                                        if (auto cstr = str->utf8String()) {
                                            errStr = cstr;
                                        }
                                    }
                                }
                                Log::Warning(Event::Render, "Capture Failed: " + errStr);
                            }
                        }
                    }
                }
            }
        }
        if (commandCaptureScope) {
            commandCaptureScope->beginScope();

            const auto captureManager = NS::RetainPtr(MTL::CaptureManager::sharedCaptureManager());
            if (captureManager->isCapturing()) {
                Log::Info(Event::Render, "Capturing frame " + util::toString(frameCount));
            }
        }
    }
#endif // MLN_RENDER_BACKEND_METAL

    // Blocks execution until the renderable is available.
    backend.getDefaultRenderable().wait();
    context.beginFrame();

    if (!staticData) {
        staticData = std::make_unique<RenderStaticData>(std::make_unique<gfx::ShaderRegistry>());

        // Initialize shaders for drawables
        const auto programParameters = ProgramParameters{pixelRatio, false};
        backend.initShaders(*staticData->shaders, programParameters);

        // Notify post-shader registration
        observer->onRegisterShaders(*staticData->shaders);
    }

    const auto& renderTreeParameters = renderTree.getParameters();
    staticData->has3D = renderTreeParameters.has3D;
    const Size renderableSize = backend.getDefaultRenderable().getSize();

    // Set when the drape render budget defers a target this frame, so a follow-up frame is
    // requested (via needsRepaint) to let the deferred targets catch up progressively.
    bool drapeWorkDeferred = false;

    if (renderState == RenderState::Never) {
        observer->onWillStartRenderingMap();
    }

    observer->onWillStartRenderingFrame();

    const TransformState& state = renderTreeParameters.transformParams.state;
    const EdgeInsets& frustumOffset = state.getFrustumOffset();
    const gfx::ScissorRect scissorRect = {
        .x = static_cast<int32_t>(frustumOffset.left() * pixelRatio),
#if MLN_RENDER_BACKEND_OPENGL
        .y = static_cast<int32_t>(frustumOffset.bottom() * pixelRatio),
#else
        .y = static_cast<int32_t>(frustumOffset.top() * pixelRatio),
#endif
        .width = renderableSize.width -
                 static_cast<uint32_t>((frustumOffset.left() + frustumOffset.right()) * pixelRatio),
        .height = renderableSize.height -
                  static_cast<uint32_t>((frustumOffset.top() + frustumOffset.bottom()) * pixelRatio),
    };

    PaintParameters parameters{
        context,
        pixelRatio,
        backend,
        renderTreeParameters.light,
        renderTreeParameters.mapMode,
        renderTreeParameters.debugOptions,
        renderTreeParameters.timePoint,
        renderTreeParameters.transformParams,
        *staticData,
        renderTree.getLineAtlas(),
        renderTree.getPatternAtlas(),
        texturePool,
        frameCount,
        updateParameters->tileLodMinRadius,
        updateParameters->tileLodScale,
        updateParameters->tileLodPitchThreshold,
        updateParameters->tileLodMode,
        renderableSize,
        scissorRect,
        updateParameters->captureRenderedFeatures,
    };

    parameters.symbolFadeChange = renderTreeParameters.symbolFadeChange;
    parameters.opaquePassCutoff = renderTreeParameters.opaquePassCutOff;
    parameters.terrain = orchestrator.getRenderTerrain();
    const auto& sourceRenderItems = renderTree.getSourceRenderItems();

    const auto& layerRenderItems = renderTree.getLayerRenderItemMap();

    // Per-frame cap on drape targets that bake over a texture they already have, from the map's
    // TerrainLoadMode (<= 0, Quality's, is unlimited). The pool's size changes and the drape pass
    // share it.
    const int drapeCap = terrainLoadBudget(updateParameters->terrainLoadMode).drapeRerendersPerFrame;
    // The tiles whose drape target the pool replaced this frame (it changed size): they bake at
    // once on their new texture, and are paid for out of the cap before the drape pass. Not kept
    // for a still, which has no frames after this one: its drape pass is as it always was.
    std::set<UnwrappedTileID> replacedDrapeTiles;

    // Number of terrain drape targets in this frame's cover; drives the re-enable follow-up
    // frame and the drape re-bake trigger below (0 while terrain is off or its cover is empty).
    std::size_t frameDrapeTargetCount = 0;
    if (auto* terrain = orchestrator.getRenderTerrain()) {
        // Drape targets must exist before RenderTerrain::update drapes into them,
        // so build the same mesh cover it will use - the elevation-aware LOD ideal
        // cover taken from the view (not the DEM's loaded tiles) - and allocate one
        // drape target per tile. Same `state`/`updateParameters` as the update call,
        // so the two sets match; stale targets (tiles that left the cover) are
        // released so the pool tracks the view instead of growing unbounded.
        // Bind the DEM source before computing the cover: it is otherwise first
        // bound inside RenderTerrain::update (which runs after this pool is
        // built), leaving the first frame with an empty cover and no terrain -
        // permanent blankness in single-frame still renders (the render tests).
        terrain->prepareSource(orchestrator);
        const std::set<UnwrappedTileID> demTileIDs = terrain->computeMeshCover(state, updateParameters);
        // Full-size drape textures only for the nearest of the finest tiles of the cover - the ones
        // under the camera, where the ground is magnified most; every other tile gets a quarter of the
        // memory. At 1024 px each target costs ~9 MB with its stencil, and a pitched cover over relief
        // runs to dozens of them: all full size, an older phone ran out of GPU memory. A still is
        // decided from scratch, whatever this renderer drew before (RenderTerrain::drapeSizesFor).
        const auto sizes = RenderTerrain::drapeSizesFor(renderTreeParameters.mapMode,
                                                        drapeCap,
                                                        demTileIDs,
                                                        RenderTerrain::meshTileCapOrigin(state),
                                                        texturePool.tilesAtFullSize());
        // A tile that changes size gets a new target, which bakes at once whatever the drape budget
        // below says, so the cap limits how many change in a frame and the drape pass has the rest.
        auto resizes = texturePool.createRenderTargets(
            context, demTileIDs, sizes.fullSizeTiles, renderTreeParameters.backgroundColor, sizes.maxResizes);
        if (renderTreeParameters.mapMode == MapMode::Continuous) {
            replacedDrapeTiles = std::move(resizes.replaced);
        }
        if (resizes.deferred) {
            drapeWorkDeferred = true;
        }
        texturePool.removeStaleRenderTargets(demTileIDs);
        frameDrapeTargetCount = demTileIDs.size();
        // Hand the exact cover to RenderTerrain so its mesh matches this pool
        terrain->setFrameMeshCover(demTileIDs);
        // CPU-positioned layers need the ground from this frame, including in single-frame stills.
        terrain->updateElevationIndex(demTileIDs);
    } else {
        // The pool persists across frames, so release the drape targets when
        // terrain is disabled instead of holding their textures indefinitely
        texturePool.removeStaleRenderTargets({});
    }

    // - UPLOAD PASS -------------------------------------------------------------------------------
    // Uploads all required buffers and images before we do any actual rendering.
    {
        const auto uploadPass = parameters.encoder->createUploadPass("upload",
                                                                     parameters.backend.getDefaultRenderable());
#if !defined(NDEBUG)
        const auto debugGroup = uploadPass->createDebugGroup("upload");
#endif

        // Update all clipping IDs + upload buckets.
        for (const RenderItem& item : sourceRenderItems) {
            item.upload(*uploadPass);
        }
        for (const RenderItem& item : layerRenderItems) {
            item.upload(*uploadPass);
        }
        staticData->upload(*uploadPass);
        renderTree.getLineAtlas().upload(*uploadPass);
        renderTree.getPatternAtlas().upload(*uploadPass);
    }

    // - LAYER GROUP UPDATE ------------------------------------------------------------------------
    // Updates all layer groups and process changes
    if (staticData && staticData->shaders) {
        orchestrator.updateLayers(*staticData->shaders,
                                  context,
                                  renderTreeParameters.transformParams.state,
                                  updateParameters,
                                  parameters,
                                  renderTree,
                                  texturePool);
    }

    orchestrator.processChanges();
    orchestrator.addRenderTargets(texturePool);

    // Create the terrain occlusion depth target before the upload phase, so the
    // symbol tweaker binds the real depth texture for THIS frame instead of the
    // far-plane placeholder (in single-frame renders like the render tests the
    // placeholder would otherwise never be replaced and occlusion never engage).
    if (auto* terrain = orchestrator.getRenderTerrain()) {
        terrain->prepareDepthTarget(parameters);
    }

    // Draped layer groups are not routed into individual render targets here;
    // each drape RenderTarget renders every overlapping draped drawable itself
    // (RenderTarget::renderDrapedLayerGroups), so a tile at a different zoom than
    // the terrain cover is drawn into every target it covers, like gl-js.

    // Per-drape-target content signatures live in the member perTargetDrapeSignature, cached
    // across frames and rebuilt only when the drape content changes (below). parameters
    // points into it for the drape targets pass.

    // Upload layer groups
    {
        const auto uploadPass = parameters.encoder->createUploadPass("layerGroup-upload",
                                                                     parameters.backend.getDefaultRenderable());
#if !defined(NDEBUG)
        const auto debugGroup = uploadPass->createDebugGroup("layerGroup-upload");
#endif

        // Update the debug layer groups
        orchestrator.updateDebugLayerGroups(renderTree, parameters);

        // Compute the frame-global draped-content signature once (see
        // PaintParameters::drapedContentSignature) and each drape target's own signature
        // (perTargetDrapeSignature), so RenderTarget::render can skip re-rendering - and
        // re-scanning - a target whose content is unchanged. Both fold the covering-tile
        // ids of all draped drawables, the draped group count, and the INTEGER tile-zoom
        // (not the continuous zoom), so pan / pitch / in-level pinch reuse the baked drape
        // textures and drapes re-render only when the covering tiles or integer zoom change
        // (matches maplibre-gl-js). The paint-property epoch is deliberately not folded in:
        // a paint change that alters draped geometry rebuilds its drawables (new covering
        // set, captured below), whereas folding the global epoch would re-render every drape
        // on any transition (e.g. a single label fading in).
        const bool terrainActive = orchestrator.getRenderTerrain() != nullptr;
        bool drapedContentChanged = true;
        if (terrainActive) {
            const int32_t zoomLevel = static_cast<int32_t>(parameters.state.getZoom());
            // Single pass over all draped drawables: fold each covering-tile hash into the
            // global signature and record (tile, hash) in a flat vector. A target's own
            // signature is then an order-independent sum of the hashes whose tile overlaps
            // it. Key on the COVERING TILE id, not the drawable-instance id, which churns on
            // every bucket rebuild/fade (consistent with RenderTarget::computeDrapeCoverage).
            std::size_t signature = 0;
            std::size_t drapedGroupCount = 0;
            std::vector<std::pair<UnwrappedTileID, std::size_t>> drapedTiles;
            drapedTiles.reserve(1024);
            // Layer id -> revision of its style (RenderLayer::styleRevision), from this frame's tree.
            layerIdentities.clear();
            for (const auto& item : renderTree.getLayerRenderItemMap()) {
                const RenderLayer& layer = item.layer.get();
                layerIdentities.emplace(layer.getID(), layer.drapeStamp());
            }
            orchestrator.visitLayerGroups([&](LayerGroupBase& layerGroup) {
                if (layerGroup.getType() != LayerGroupBase::Type::TileLayerGroup ||
                    !layerGroup.shouldRenderToTerrain()) {
                    return;
                }
                drapedGroupCount++;
                // The layer's style object is replaced when the app changes its paint or layout
                // (setPaintProperty and the like) - not on zoom, fades or transitions. Folding it
                // in re-bakes, only under that layer's tiles, a drape the app is animating (a
                // replay revealing a route by its line-gradient), which otherwise showed a stale
                // bake until something else invalidated it.
                const auto found = layerIdentities.find(layerGroup.getName());
                const std::uintptr_t layerIdentity = found != layerIdentities.end() ? found->second : 0;
                static_cast<TileLayerGroup&>(layerGroup).visitDrawables([&](const gfx::Drawable& drawable) {
                    if (!drawable.getEnabled() || !drawable.getTileID()) {
                        return;
                    }
                    const UnwrappedTileID tile = drawable.getTileID()->toUnwrapped();
                    std::size_t h = 0;
                    util::hash_combine(h, tile.wrap);
                    util::hash_combine(h, tile.canonical.z);
                    util::hash_combine(h, tile.canonical.x);
                    util::hash_combine(h, tile.canonical.y);
                    util::hash_combine(h, layerIdentity);
                    // Fold the identity of the drawn data so new data under the same covering-tile
                    // id re-renders the drape instead of serving the stale bake until the next zoom.
                    util::hash_combine(h, RenderTarget::drapedDataID(drawable));
                    util::hash_combine(signature, h);
                    // A drawable that spans several tiles (an image) counts under each of them
                    if (const auto& data = drawable.getData(); data && !data->drapeCover().empty()) {
                        for (const auto& coverTile : data->drapeCover()) {
                            drapedTiles.emplace_back(coverTile, h);
                        }
                        return;
                    }
                    drapedTiles.emplace_back(tile, h);
                });
            });
            util::hash_combine(signature, drapedGroupCount);
            util::hash_combine(signature, zoomLevel);
            // A background that is a solid color is the clear color of every drape target, not a
            // layer in a group, so its paint is part of what each target bakes.
            std::size_t backgroundHash = 0;
            const Color& background = renderTreeParameters.backgroundColor;
            for (const float channel : {background.r, background.g, background.b, background.a}) {
                util::hash_combine(backgroundHash, channel);
            }
            util::hash_combine(signature, backgroundHash);
            parameters.drapeBackgroundHash = backgroundHash;
            parameters.drapedContentSignature = signature;
            // Also treat the content as changed on the frame the drape cover reappears (fresh
            // targets after terrain was off / had an empty cover): the draped drawables still
            // hold screen-space UBOs from rendering to screen, so the tweakers must run to
            // re-establish tile-local drape UBOs before the targets are baked, or the map is
            // blank until the view moves.
            const bool coverJustReappeared = frameDrapeTargetCount > 0 && !terrainHadCoverLastFrame;
            drapedContentChanged = (lastDrapedContentSignature != signature) || coverJustReappeared;
            lastDrapedContentSignature = signature;

            // Rebuild the per-target signature map only when the drape content actually
            // changed. When it did not (steady panning, idle, in-level pinch) the map is
            // identical to last frame's, so reusing the cached member skips this
            // O(targets x draped-tiles) pass - pure per-frame overhead otherwise, and the
            // dominant per-frame cost on CPU-encode-bound low-end GPUs. Because the global
            // signature folds the covering-tile set, group count and integer zoom, an
            // unchanged signature guarantees the same targets with the same per-target sums.
            if (drapedContentChanged) {
                perTargetDrapeSignature.clear();
                orchestrator.visitRenderTargets([&](RenderTarget& renderTarget) {
                    const auto& tid = renderTarget.getDrapeTileID();
                    if (!tid) {
                        return;
                    }
                    std::size_t sig = 0;
                    for (const auto& [tile, h] : drapedTiles) {
                        if (tile == *tid || tile.isChildOf(*tid) || tid->isChildOf(tile)) {
                            sig += h;
                        }
                    }
                    util::hash_combine(sig, drapedGroupCount);
                    util::hash_combine(sig, zoomLevel);
                    util::hash_combine(sig, backgroundHash);
                    perTargetDrapeSignature[*tid] = sig;
                });
            }
            parameters.perTargetDrapeSignature = &perTargetDrapeSignature;
            parameters.drapeLayerRevisions = &layerIdentities;
        }
        // Latch whether the drape cover had targets this frame, for the re-bake trigger above.
        terrainHadCoverLastFrame = frameDrapeTargetCount > 0;

        // Tweakers are run in the upload pass so they can set up uniforms.
        parameters.currentLayer = 0;
        orchestrator.visitLayerGroups([&](LayerGroupBase& layerGroup) {
            // Skip a draped layer group's tweaker when the drape content is unchanged: its
            // cached drape texture is not re-rendered this frame, and drapes are
            // camera-independent (tile-local matrix), so the recomputed per-drawable camera
            // UBOs would go unused. A real change moves the signature and re-runs the tweaker
            // the same frame the drape re-renders, keeping the two consistent.
            const bool skipDrapedTweaker = terrainActive && !drapedContentChanged && layerGroup.shouldRenderToTerrain();
            if (!skipDrapedTweaker) {
                layerGroup.runTweakers(renderTree, parameters);
            }
            parameters.currentLayer++;
        });

        // Run terrain tweaker if terrain is enabled
        if (auto* terrain = orchestrator.getRenderTerrain()) {
            if (auto* terrainTweaker = terrain->getTweaker()) {
                if (const auto& layerGroup = terrain->getLayerGroup()) {
                    terrainTweaker->execute(*layerGroup, parameters);
                }
                if (const auto& depthLayerGroup = terrain->getDepthLayerGroup()) {
                    terrainTweaker->execute(*depthLayerGroup, parameters);
                }
            }
        }

        parameters.currentLayer = 0;
        orchestrator.visitDebugLayerGroups([&](LayerGroupBase& layerGroup) {
            layerGroup.runTweakers(renderTree, parameters);
            parameters.currentLayer++;
        });

        // Give the layers a chance to upload
        orchestrator.visitLayerGroups([&](LayerGroupBase& layerGroup) { layerGroup.upload(*uploadPass); });

        // The terrain depth layer group is deliberately not registered with the
        // orchestrator (it renders only in RenderTerrain::renderDepth), so the
        // visitLayerGroups upload above does not cover it. Upload it explicitly:
        // without this its drawables never get vertex buffers, the Vulkan binds
        // fail silently and the depth pass records nothing, so the occlusion
        // depth texture stays at the far plane and symbols are never hidden
        // behind terrain (GL builds attribute state at draw time and got away
        // with it).
        if (auto* terrain = orchestrator.getRenderTerrain()) {
            if (const auto& depthLayerGroup = terrain->getDepthLayerGroup()) {
                depthLayerGroup->upload(*uploadPass);
            }
        }

        // Give the render targets a chance to upload
        orchestrator.visitRenderTargets([&](RenderTarget& renderTarget) { renderTarget.upload(*uploadPass); });

        // Upload the Debug layer group
        orchestrator.visitDebugLayerGroups([&](LayerGroupBase& layerGroup) { layerGroup.upload(*uploadPass); });
    }

    // Each surface drawable represents one terrain tile; depth drawables live in a separate group.
    context.renderingStats().numTerrainTiles = 0;
    context.renderingStats().numTerrainDepthTiles = 0;
    if (const auto* terrain = orchestrator.getRenderTerrain()) {
        if (const auto& group = terrain->getLayerGroup()) {
            context.renderingStats().numTerrainTiles = static_cast<int>(group->getDrawableCount());
        }
        if (const auto& group = terrain->getDepthLayerGroup()) {
            static_cast<LayerGroup&>(*group).visitDrawables([&](const gfx::Drawable& drawable) {
                // An instanced drawable draws one tile per instance, any other draws one tile
                const auto& instances = drawable.getInstanceAttributes();
                context.renderingStats().numTerrainDepthTiles += instances ? static_cast<int>(instances->getMinCount())
                                                                           : 1;
            });
        }
    }

    const Size atlasSize = parameters.patternAtlas.getPixelSize();
    const auto& worldSize = parameters.renderableSize;
    const shaders::GlobalPaintParamsUBO globalPaintParamsUBO = {
        .pattern_atlas_texsize = {static_cast<float>(atlasSize.width), static_cast<float>(atlasSize.height)},
        .units_to_pixels = {1.0f / parameters.pixelsToGLUnits[0], 1.0f / parameters.pixelsToGLUnits[1]},
        .world_size = {static_cast<float>(worldSize.width), static_cast<float>(worldSize.height)},
        .camera_to_center_distance = parameters.state.getCameraToCenterDistance(),
        .symbol_fade_change = parameters.symbolFadeChange,
        .aspect_ratio = parameters.state.getSize().aspectRatio(),
        .pixel_ratio = parameters.pixelRatio,
        .map_zoom = static_cast<float>(parameters.state.getZoom()),
        .pad1 = 0,
        // Target tile while drawing into a terrain drape target (w != 0);
        // the per-target buffers set it in RenderTarget::updateDrapeGlobalUBO
        .drape_tile = {0.0f, 0.0f, 0.0f, 0.0f},
    };
    auto& globalUniforms = context.mutableGlobalUniformBuffers();
    globalUniforms.createOrUpdate(shaders::idGlobalPaintParamsUBO, &globalPaintParamsUBO, context);

    // Refresh each terrain drape target's copy of the global paint params
    // (same values plus the target tile in drape_tile)
    if (orchestrator.getRenderTerrain()) {
        texturePool.visitRenderTargets([&](std::shared_ptr<RenderTarget>& renderTarget) {
            renderTarget->updateDrapeGlobalUBO(globalPaintParamsUBO, context);
        });
    }

    // - 3D PASS
    // -------------------------------------------------------------------------------------
    // Renders any 3D layers bottom-to-top to unique FBOs with texture
    // attachments, but share the same depth rbo between them.
    const auto common3DPass = [&] {
        if (parameters.staticData.has3D) {
            const auto debugGroup(parameters.encoder->createDebugGroup("common-3d"));
            parameters.pass = RenderPass::Pass3D;
#if MLN_RENDER_BACKEND_OPENGL
            parameters.updateStencilBufferAvailability();
#endif

            // TODO is this needed?
            // if (!parameters.staticData.depthRenderbuffer ||
            //    parameters.staticData.depthRenderbuffer->getSize() != parameters.renderableSize) {
            //    parameters.staticData.depthRenderbuffer =
            //        parameters.context.createRenderbuffer<gfx::RenderbufferPixelType::Depth>(
            //            parameters.renderableSize);
            //}
            // parameters.staticData.depthRenderbuffer->setShouldClear(true);
        }
    };

    const auto drawable3DPass = [&] {
        const auto debugGroup(parameters.encoder->createDebugGroup("drawables-3d"));
        assert(parameters.pass == RenderPass::Pass3D);
        // `depthModeFor3D` uses this, and the 3D pass runs before the opaque pass sets it
        parameters.depthRangeSize = 1 - (orchestrator.numLayerGroups() + 2) * PaintParameters::numSublayers *
                                            PaintParameters::depthEpsilon;

        // draw layer groups, 3D pass
        parameters.currentLayer = static_cast<uint32_t>(orchestrator.numLayerGroups()) - 1;
        orchestrator.visitLayerGroups([&](LayerGroupBase& layerGroup) {
            layerGroup.render(orchestrator, parameters);
            if (parameters.currentLayer > 0) {
                parameters.currentLayer--;
            }
        });
    };

    const auto drawableTargetsPass = [&] {
        // Render targets are held in insertion order, but the terrain drape targets
        // consume the others: draping the hillshade layer samples the texture its
        // prepare pass renders. A drape target added in an earlier frame therefore
        // sits ahead of a prepare target added later and would sample it before it
        // was drawn this frame - reading black, which the hillshade decodes as the
        // maximum slope (the prepare pass encodes flat as 0.5, not 0), shading the
        // whole tile solid. Draw the producers first, then the drapes that sample
        // them.
        orchestrator.visitRenderTargets([&](RenderTarget& renderTarget) {
            if (!renderTarget.getDrapeTileID()) {
                renderTarget.render(orchestrator, renderTree, parameters);
            }
        });
        // Drape render budget: cap how many drape targets actually re-render per frame. A
        // burst of dirty targets (tilt/pan changing coverage) otherwise stalls one frame for
        // tens of ms each; instead render up to the budget and defer the rest (they keep their
        // stale texture), requesting a follow-up frame so they catch up progressively.
        // Never-rendered targets always render (avoid blank tiles). The cap comes from the
        // map's TerrainLoadMode; Quality (default) is unlimited. The targets the pool replaced
        // this frame bake over it too, and are already taken off it here.
        int drapeBudget = terrain::drapeRerenderBudget(drapeCap, replacedDrapeTiles.size());
        orchestrator.visitRenderTargets([&](RenderTarget& renderTarget) {
            if (renderTarget.getDrapeTileID()) {
                // Out of GPU memory for a drape texture (Metal returns no texture and the backend
                // throws bad_alloc): go on without it, rather than abort the app. The target has no
                // bake to keep - its texture never existed, or a replaced target's old one is gone -
                // and it already recorded having baked, so the pool drops it and the next frame
                // builds another, at half size if memory is short (by then the cover may be smaller).
                // A replaced target's tile has already been rebuilt on the texture that failed, so
                // it draws nothing for the frame (the terrain update runs before this pass).
                RenderTarget::RenderResult res;
                try {
                    res = renderTarget.render(orchestrator, renderTree, parameters, /*canRerender=*/drapeBudget > 0);
                } catch (const std::bad_alloc&) {
                    // A tile that goes on failing, even at half size, is rebuilt and fails again each
                    // frame it is drawn in: only the first failure of a run of them is logged, or asks
                    // for another frame. The others do not, so their retry waits for the next repaint.
                    if (texturePool.renderTargetFailed(*renderTarget.getDrapeTileID())) {
                        Log::Warning(Event::Render,
                                     "Terrain: out of memory for a drape target; rebuilding it next frame");
                        drapeWorkDeferred = true;
                    }
                    return;
                }
                if (res == RenderTarget::RenderResult::Rendered) {
                    // A replaced target was paid for before this pass
                    if (!replacedDrapeTiles.contains(*renderTarget.getDrapeTileID())) {
                        --drapeBudget;
                    }
                } else if (res == RenderTarget::RenderResult::Deferred) {
                    drapeWorkDeferred = true;
                    ++context.renderingStats().numDrapeTargetsDeferred;
                }
            }
        });
    };

    const auto commonClearPass = [&] {
        // - CLEAR
        // -------------------------------------------------------------------------------------
        // Renders the backdrop of the OpenGL view. This also paints in areas where
        // we don't have any tiles whatsoever.
        {
            std::optional<Color> color;
            if (parameters.debugOptions & MapDebugOptions::Overdraw) {
                color = Color::black();
            } else if (!backend.contextIsShared()) {
                // Over terrain the background colors the ground, not the sky: it is the clear color of
                // every drape target, so ground whose tiles have not come shows it, and where what is
                // behind the view shows, the view is clear above the horizon and wherever no terrain is
                // drawn. As in GL JS, which draws the background into the terrain's textures only.
                const bool terrain = orchestrator.getRenderTerrain() != nullptr;
                color = terrain && backend.showsThroughClear() ? Color() : renderTreeParameters.backgroundColor;
            }
            parameters.renderPass = parameters.encoder->createRenderPass(
                "main buffer",
                {.renderable = parameters.backend.getDefaultRenderable(),
                 .clearColor = color,
                 .clearDepth = 1.0f,
                 .clearStencil = 0});
#if MLN_RENDER_BACKEND_OPENGL
            parameters.updateStencilBufferAvailability();
#endif
        }
    };

    // Actually render the layers
    // Drawables
    const auto drawableOpaquePass = [&] {
        const auto debugGroup(parameters.renderPass->createDebugGroup("drawables-opaque"));
        parameters.pass = RenderPass::Opaque;
        parameters.depthRangeSize = 1 - (orchestrator.numLayerGroups() + 2) * PaintParameters::numSublayers *
                                            PaintParameters::depthEpsilon;

        // draw layer groups, opaque pass
        parameters.currentLayer = 0;
        orchestrator.visitLayerGroupsReversed([&](LayerGroupBase& layerGroup) {
            if (!parameters.terrain || layerGroup.getType() != LayerGroupBase::Type::TileLayerGroup ||
                !layerGroup.shouldRenderToTerrain()) {
                layerGroup.render(orchestrator, parameters);
            }
            parameters.currentLayer++;
        });
    };

    const auto drawableTranslucentPass = [&] {
        const auto debugGroup(parameters.renderPass->createDebugGroup("drawables-translucent"));
        parameters.pass = RenderPass::Translucent;
        parameters.depthRangeSize = 1 - (orchestrator.numLayerGroups() + 2) * PaintParameters::numSublayers *
                                            PaintParameters::depthEpsilon;

        // draw layer groups, translucent pass; draped groups render only into the
        // terrain render targets (RenderTarget::renderDrapedLayerGroups)
#if MLN_RENDER_BACKEND_OPENGL
        // The OpenGL location indicator still renders through a legacy item.
        auto legacy = layerRenderItems.begin();
        auto remaining = static_cast<uint32_t>(layerRenderItems.size());
        const auto renderLegacyItem = [&] {
            const RenderItem& item = *legacy++;
            --remaining;
            if (item.hasRenderPass(parameters.pass)) {
                item.render(parameters);
            }
        };
#endif
        parameters.currentLayer = static_cast<uint32_t>(orchestrator.numLayerGroups()) - 1;
        orchestrator.visitLayerGroups([&](LayerGroupBase& layerGroup) {
#if MLN_RENDER_BACKEND_OPENGL
            // On terrain the location indicator cannot use the constant
            // sublayer depth: the ground itself already occupies the depth buffer.
            // Composite it at its style index so subsequent layers (including
            // translucent extrusions) cover only the pixels they actually draw.
            if (parameters.terrain) {
                while (legacy != layerRenderItems.end() && std::cmp_less(legacy->index, layerGroup.getLayerIndex())) {
                    renderLegacyItem();
                }
            }
#endif
            if (!parameters.terrain || layerGroup.getType() != LayerGroupBase::Type::TileLayerGroup ||
                !layerGroup.shouldRenderToTerrain()) {
                layerGroup.render(orchestrator, parameters);
            }
            if (parameters.currentLayer > 0) {
                parameters.currentLayer--;
            }
        });

#if MLN_RENDER_BACKEND_OPENGL
        // Finish the layers above the last group. Flat maps still use the
        // original sublayer depth range for their legacy items.
        parameters.depthRangeSize = 1 - (layerRenderItems.size() + 2) * PaintParameters::numSublayers *
                                            PaintParameters::depthEpsilon;
        while (legacy != layerRenderItems.end()) {
            parameters.currentLayer = remaining - 1;
            renderLegacyItem();
        }
#endif
    };

    const auto drawableDebugOverlays = [&] {
        // Renders debug overlays.
        {
            const auto debugGroup(parameters.renderPass->createDebugGroup("debug"));
            parameters.currentLayer = 0;
            orchestrator.visitDebugLayerGroups([&](LayerGroupBase& layerGroup) {
                layerGroup.render(orchestrator, parameters);
                parameters.currentLayer++;
            });
        }
    };

    if (parameters.staticData.has3D) {
        common3DPass();
        drawable3DPass();
    }
    // Terrain depth pass for occlusion (sampled by calculate_visibility). It comes before the render
    // targets because a heatmap kernel is drawn into one of them and hides itself behind terrain.
    if (auto* terrain = orchestrator.getRenderTerrain()) {
        terrain->renderDepth(orchestrator, renderTree, parameters);
    }
    drawableTargetsPass();
    commonClearPass();
    context.bindGlobalUniformBuffers(*parameters.renderPass);
    drawableOpaquePass();
    drawableTranslucentPass();
    drawableDebugOverlays();

    // Give the layers a chance to do cleanup
    orchestrator.visitLayerGroups([&](LayerGroupBase& layerGroup) { layerGroup.postRender(orchestrator, parameters); });
    context.unbindGlobalUniformBuffers(*parameters.renderPass);

    // Ends the RenderPass
    parameters.renderPass.reset();

    const auto startRendering = util::MonotonicTimer::now().count();
    // present submits render commands
    parameters.encoder->present(parameters.backend.getDefaultRenderable());
    context.renderingStats().renderingTime = util::MonotonicTimer::now().count() - startRendering;

    parameters.encoder.reset();
    context.endFrame();

#if MLN_RENDER_BACKEND_METAL
    if constexpr (EnableMetalCapture) {
        if (commandCaptureScope) {
            commandCaptureScope->endScope();

            const auto captureManager = NS::RetainPtr(MTL::CaptureManager::sharedCaptureManager());
            if (frameCount == CaptureFrameStart + CaptureFrameCount - 1 && captureManager->isCapturing()) {
                captureManager->stopCapture();
            }
        }
    }
#endif // MLN_RENDER_BACKEND_METAL

    context.renderingStats().encodingTime = renderTree.getElapsedTime() - context.renderingStats().renderingTime;

    // A terrain that is enabled but produced an empty drape cover this frame (its DEM source
    // is not resolved until RenderTerrain::update, which runs after computeMeshCover) needs a
    // follow-up frame or it would idle blank until the view is panned - most visible when
    // terrain is toggled back on over an otherwise static map. Bounded so it cannot spin.
    bool terrainCoverPending = false;
    if (orchestrator.getRenderTerrain() && frameDrapeTargetCount == 0) {
        if (terrainCoverRetryFrames > 0) {
            --terrainCoverRetryFrames;
            terrainCoverPending = true;
            ++context.renderingStats().numTerrainCoverPendingFrames;
        }
    } else {
        terrainCoverRetryFrames = 4;
    }

    // Report the rendered terrain height under the map centre. Only the render side has the
    // DEM, so this is the channel; whether the camera acts on it is the map's call
    // (Map::setCenterClampedToGround). Gated so a still map does not post a message a frame.
    // Only once a DEM tile covers the spot: ground not loaded yet is not sea level.
    //
    // The map brings its center back to sea level when the terrain is removed, and waits to be
    // told the ground again when one is set. A style swap removes the terrain and the app sets it
    // back from the load callback, before a frame is drawn without it: the same heights over the
    // same center, which were held back as already reported, so the center stayed at sea level and
    // the camera inside the ground until the view moved. Heights are news to a terrain set again.
    if (reportedTerrain != updateParameters->terrain) {
        reportedTerrain = updateParameters->terrain;
        lastReportedCenterElevation = std::numeric_limits<double>::quiet_NaN();
        lastReportedEyeElevation = std::numeric_limits<double>::quiet_NaN();
        eyeElevationTile.reset();
    }
    if (auto* terrain = orchestrator.getRenderTerrain()) {
        const auto center = updateParameters->transformState.getLatLng();
        UnwrappedTileID centerReadFrom(0, 0, 0);
        if (const auto centerElevation = terrain->getElevationForLatLng(center, &centerReadFrom)) {
            centerElevationTile = centerReadFrom;
            if (std::isnan(lastReportedCenterElevation) ||
                std::abs(*centerElevation - lastReportedCenterElevation) > 0.25) {
                lastReportedCenterElevation = *centerElevation;
                observer->onTerrainCenterElevationChanged(*centerElevation);
            }
        } else if (centerElevationTile && !tileHolds(*centerElevationTile, center)) {
            // The center left the tile its height came from and no loaded tile is under it yet (or
            // ever): the old height is another place's, so the map is told it does not know.
            centerElevationTile.reset();
            if (!std::isnan(lastReportedCenterElevation)) {
                lastReportedCenterElevation = std::numeric_limits<double>::quiet_NaN();
                observer->onTerrainCenterElevationChanged(lastReportedCenterElevation);
            }
        }
        // And under the eye: a camera dragged towards a slope rising in front of it ends up under
        // the ground (the steeper the pitch, the less it sits above the center), and the map
        // lifts it out when it knows the height there.
        if (const auto eye = updateParameters->transformState.getFreeCameraOptions().getLocation()) {
            UnwrappedTileID readFrom(0, 0, 0);
            if (const auto eyeElevation = terrain->getElevationForLatLng(eye->location, &readFrom)) {
                eyeElevationTile = readFrom;
                if (std::isnan(lastReportedEyeElevation) || std::abs(*eyeElevation - lastReportedEyeElevation) > 0.25) {
                    lastReportedEyeElevation = *eyeElevation;
                    observer->onTerrainEyeElevationChanged(*eyeElevation);
                }
            } else if (eyeElevationTile && !tileHolds(*eyeElevationTile, eye->location)) {
                // The eye left the tile its height came from and no loaded tile is under it yet (or
                // ever): the old height is another place's, so the map is told it does not know.
                eyeElevationTile.reset();
                if (!std::isnan(lastReportedEyeElevation)) {
                    lastReportedEyeElevation = std::numeric_limits<double>::quiet_NaN();
                    observer->onTerrainEyeElevationChanged(lastReportedEyeElevation);
                }
            }
        }
        // And where a camera animation is headed, while it runs: the map eases the center's height
        // to the ground there, as gl-js does, instead of arriving at the height it left. Only once a
        // DEM tile covers the spot: ground not loaded yet is not sea level.
        if (const auto& target = updateParameters->transitionTargetCenter) {
            if (const auto targetElevation = terrain->getElevationForLatLng(*target)) {
                if (std::isnan(lastReportedTargetElevation) ||
                    std::abs(*targetElevation - lastReportedTargetElevation) > 0.25) {
                    lastReportedTargetElevation = *targetElevation;
                    observer->onTerrainTransitionTargetElevationChanged(*targetElevation);
                }
            }
        } else {
            lastReportedTargetElevation = std::numeric_limits<double>::quiet_NaN();
        }
    }

    // Hand the map side a fresh copy of the terrain heights whenever the loaded DEM tiles or the mesh
    // tiles drawn change (RenderTerrain::updateElevationIndex), and null when terrain goes away.
    {
        std::shared_ptr<const TerrainElevationIndex> elevationIndex;
        if (auto* terrain = orchestrator.getRenderTerrain()) {
            elevationIndex = terrain->getElevationIndex();
        }
        if (elevationIndex != reportedElevationIndex) {
            reportedElevationIndex = elevationIndex;
            observer->onTerrainElevationIndexChanged(std::move(elevationIndex));
        }
    }

    auto stats = std::make_shared<gfx::RenderingStats>(context.threadSafeCopyRenderingStats());

    // Add the feature info from the render orchestrator
    stats->frameRenderedFeatures = std::move(orchestrator.moveFrameRenderedFeatures());

    observer->onDidFinishRenderingFrame(
        renderTreeParameters.loaded ? RendererObserver::RenderMode::Full : RendererObserver::RenderMode::Partial,
        // Request a follow-up frame if the drape budget deferred any target or the tile-build
        // budget deferred any new tile, so deferred drapes/tiles catch up progressively even
        // after the interaction stops.
        renderTreeParameters.needsRepaint || drapeWorkDeferred || context.newTileBuildWasDeferred() ||
            terrainCoverPending,
        renderTreeParameters.placementChanged,
        std::move(stats));

    if (!renderTreeParameters.loaded) {
        renderState = RenderState::Partial;
    } else if (renderState != RenderState::Fully) {
        renderState = RenderState::Fully;
        observer->onDidFinishRenderingMap();
    }

    frameCount += 1;
    MLN_END_FRAME();
}

void Renderer::Impl::reduceMemoryUse() {
    assert(gfx::BackendScope::exists());
    // The drape targets are the largest reclaimable GPU allocation (one
    // tile-sized texture per terrain tile); they are rebuilt on the next frame
    texturePool.removeStaleRenderTargets({});
    backend.getContext().reduceMemoryUsage();
}

} // namespace mln
