#include <mln/renderer/render_orchestrator.hpp>

#include <mln/style/layers/raster_layer_impl.hpp>

#include <mln/annotation/annotation_manager.hpp>
#include <mln/layermanager/layer_manager.hpp>
#include <mln/renderer/change_request.hpp>
#include <mln/renderer/renderer_observer.hpp>
#include <mln/renderer/render_source.hpp>
#include <mln/renderer/render_layer.hpp>
#include <mln/renderer/render_static_data.hpp>
#include <mln/renderer/render_target.hpp>
#include <mln/renderer/render_tree.hpp>
#include <mln/renderer/dem_elevation_provider.hpp>
#include <mln/renderer/render_terrain.hpp>
#include <mln/renderer/update_parameters.hpp>
#include <mln/renderer/upload_parameters.hpp>
#include <mln/renderer/pattern_atlas.hpp>
#include <mln/renderer/paint_parameters.hpp>
#include <mln/renderer/transition_parameters.hpp>
#include <mln/renderer/property_evaluation_parameters.hpp>
#include <mln/renderer/tile_parameters.hpp>
#include <mln/renderer/render_tile.hpp>
#include <mln/renderer/style_diff.hpp>
#include <mln/renderer/query.hpp>
#include <mln/renderer/image_manager.hpp>
#include <mln/geometry/line_atlas.hpp>
#include <mln/style/source_impl.hpp>
#include <mln/style/sources/tile_source_impl.hpp>
#include <mln/style/transition_options.hpp>
#include <mln/text/glyph_manager.hpp>
#include <mln/tile/layout_resource_manager.hpp>
#include <mln/tile/tile.hpp>
#include <mln/util/instrumentation.hpp>
#include <mln/util/math.hpp>
#include <mln/util/string.hpp>
#include <mln/util/logging.hpp>

#include <algorithm>
#include <iterator>

namespace mln {

using namespace style;

LayerRenderItem::LayerRenderItem(RenderLayer& layer_, RenderSource* source_, uint32_t index_)
    : layer(layer_),
      source(source_),
      index(index_) {}

bool LayerRenderItem::hasRenderPass(RenderPass pass) const {
    return layer.get().hasRenderPass(pass);
}
void LayerRenderItem::upload(gfx::UploadPass& pass) const {
    layer.get().upload(pass);
}
void LayerRenderItem::render(PaintParameters& parameters) const {
    layer.get().render(parameters);
}
const std::string& LayerRenderItem::getName() const {
    return layer.get().getID();
}

void LayerRenderItem::updateDebugDrawables(DebugLayerGroupMap&, PaintParameters&) const {};

namespace {

RendererObserver& nullObserver() {
    static RendererObserver observer;
    return observer;
}

// The keys whose values differ between two global state snapshots. Values of
// unchanged keys are copied verbatim between snapshots, so exact equality is
// sufficient here.
std::set<std::string> diffGlobalStateKeys(const GlobalStateMap& previous, const GlobalStateMap& current) {
    std::set<std::string> keys;
    for (const auto& entry : current) {
        const auto it = previous.find(entry.first);
        if (it == previous.end() || !(it->second == entry.second)) {
            keys.insert(entry.first);
        }
    }
    for (const auto& entry : previous) {
        if (!current.contains(entry.first)) {
            keys.insert(entry.first);
        }
    }
    return keys;
}

class RenderTreeImpl final : public RenderTree {
public:
    RenderTreeImpl(std::unique_ptr<RenderTreeParameters> parameters_,
                   std::set<LayerRenderItem> layerRenderItems_,
                   std::vector<std::unique_ptr<RenderItem>> sourceRenderItems_,
                   LineAtlas& lineAtlas_,
                   PatternAtlas& patternAtlas_,
                   RenderLayerReferences layersNeedPlacement_,
                   Immutable<Placement> placement_,
                   bool updateSymbolOpacities_,
                   const RenderTerrain* terrain_,
                   double startTime_)
        : RenderTree(std::move(parameters_), startTime_),
          layerRenderItems(std::move(layerRenderItems_)),
          sourceRenderItems(std::move(sourceRenderItems_)),
          lineAtlas(lineAtlas_),
          patternAtlas(patternAtlas_),
          layersNeedPlacement(std::move(layersNeedPlacement_)),
          placement(std::move(placement_)),
          updateSymbolOpacities(updateSymbolOpacities_),
          terrain(terrain_) {}

    void prepare() override {
        MLN_TRACE_FUNC();

        for (auto it = layersNeedPlacement.rbegin(); it != layersNeedPlacement.rend(); ++it) {
            placement->updateLayerBuckets(*it, parameters->transformParams.state, updateSymbolOpacities, terrain);
        }
    }

    const std::set<LayerRenderItem>& getLayerRenderItemMap() const noexcept override { return layerRenderItems; }
    RenderItems getLayerRenderItems() const override { return {layerRenderItems.begin(), layerRenderItems.end()}; }
    RenderItems getSourceRenderItems() const override {
        RenderItems result;
        result.reserve(sourceRenderItems.size());
        for (const auto& item : sourceRenderItems) result.emplace_back(*item);
        return result;
    }
    LineAtlas& getLineAtlas() const override { return lineAtlas; }
    PatternAtlas& getPatternAtlas() const override { return patternAtlas; }

    std::set<LayerRenderItem> layerRenderItems;
    std::vector<std::unique_ptr<RenderItem>> sourceRenderItems;
    std::reference_wrapper<LineAtlas> lineAtlas;
    std::reference_wrapper<PatternAtlas> patternAtlas;
    RenderLayerReferences layersNeedPlacement;
    Immutable<Placement> placement;
    bool updateSymbolOpacities;
    const RenderTerrain* terrain;
};

} // namespace

RenderOrchestrator::RenderOrchestrator(bool backgroundLayerAsColor_,
                                       TaggedScheduler& threadPool_,
                                       const std::optional<std::string>& localFontFamily_)
    : observer(&nullObserver()),
      glyphManager(std::make_unique<GlyphManager>(std::make_unique<LocalGlyphRasterizer>(localFontFamily_))),
      imageManager(ImageManager::create()),
      layoutResourceManager(std::make_shared<LayoutResourceManager>()),
      lineAtlas(std::make_unique<LineAtlas>()),
      patternAtlas(std::make_unique<PatternAtlas>()),
      imageImpls(makeMutable<std::vector<Immutable<style::Image::Impl>>>()),
      sourceImpls(makeMutable<std::vector<Immutable<style::Source::Impl>>>()),
      layerImpls(makeMutable<std::vector<Immutable<style::Layer::Impl>>>()),
      renderLight(makeMutable<Light::Impl>()),
      backgroundLayerAsColor(backgroundLayerAsColor_),
      threadPool(threadPool_) {
    glyphManager->setObserver(this);
    imageManager->setObserver(this);
}

RenderOrchestrator::~RenderOrchestrator() {
    MLN_TRACE_FUNC();

    if (contextLost) {
        // Signal all RenderLayers that the context was lost
        // before cleaning up. At the moment, only CustomLayer is
        // interested whether rendering context is lost. However, it would be
        // beneficial for dynamically loaded or other custom built-in plugins.
        for (const auto& entry : renderLayers) {
            RenderLayer& layer = *entry.second;
            layer.markContextDestroyed();
        }
    }

    // Wait for any deferred cleanup tasks to complete before releasing and potentially
    // destroying the scheduler.  Those cleanup tasks must not hold the final reference
    // to the scheduler because it cannot be destroyed from one of its own pool threads.
    threadPool.waitForEmpty();
}

void RenderOrchestrator::setObserver(RendererObserver* observer_) {
    observer = observer_ ? observer_ : &nullObserver();
}

std::unique_ptr<RenderTree> RenderOrchestrator::createRenderTree(
    const std::shared_ptr<UpdateParameters>& updateParameters, gfx::DynamicTextureAtlasPtr dynamicTextureAtlas) {
    MLN_TRACE_FUNC();

    const auto startTime = util::MonotonicTimer::now().count();

    const bool isMapModeContinuous = updateParameters->mode == MapMode::Continuous;
    if (!isMapModeContinuous) {
        // Reset zoom history state.
        zoomHistory.first = true;
    }

    if (LayerManager::annotationsEnabled) {
        if (auto guard = updateParameters->annotationManager.lock(); updateParameters->annotationManager) {
            updateParameters->annotationManager->updateData();
        }
    }

    const bool zoomChanged = zoomHistory.update(static_cast<float>(updateParameters->transformState.getZoom()),
                                                updateParameters->timePoint);

    const TransitionOptions transitionOptions = isMapModeContinuous ? updateParameters->transitionOptions
                                                                    : TransitionOptions();

    const TransitionParameters transitionParameters{.now = updateParameters->timePoint,
                                                    .transition = transitionOptions};
    const auto transitionDuration = transitionOptions.duration.value_or(
        isMapModeContinuous ? util::DEFAULT_TRANSITION_DURATION : Duration::zero());

    const bool globalStateChanged = globalState != updateParameters->globalState;
    std::shared_ptr<const std::set<std::string>> changedGlobalStateKeys;
    if (globalStateChanged && globalState && updateParameters->globalState) {
        changedGlobalStateKeys = std::make_shared<const std::set<std::string>>(
            diffGlobalStateKeys(*globalState, *updateParameters->globalState));
    }
    globalState = updateParameters->globalState;

    PropertyEvaluationParameters evaluationParameters{zoomHistory, updateParameters->timePoint, transitionDuration};
    evaluationParameters.zoomChanged = zoomChanged;
    evaluationParameters.globalState = globalState;
    evaluationParameters.globalStateChanged = globalStateChanged;
    evaluationParameters.changedGlobalStateKeys = changedGlobalStateKeys;

    TileParameters tileParameters{.pixelRatio = updateParameters->pixelRatio,
                                  .debugOptions = updateParameters->debugOptions,
                                  .transformState = updateParameters->transformState,
                                  .fileSource = updateParameters->fileSource,
                                  .mode = updateParameters->mode,
                                  .annotationManager = updateParameters->annotationManager,
                                  .imageManager = imageManager,
                                  .glyphManager = glyphManager,
                                  .prefetchZoomDelta = updateParameters->prefetchZoomDelta,
                                  .threadPool = threadPool,
                                  .tileLodMinRadius = updateParameters->tileLodMinRadius,
                                  .tileLodScale = updateParameters->tileLodScale,
                                  .tileLodPitchThreshold = updateParameters->tileLodPitchThreshold,
                                  .tileLodZoomShift = updateParameters->tileLodZoomShift,
                                  .tileLodMode = updateParameters->tileLodMode,
                                  .dynamicTextureAtlas = dynamicTextureAtlas,
                                  .globalState = globalState,
                                  .captureRenderedFeatures = updateParameters->captureRenderedFeatures,
                                  .renderedFeatureProperties = updateParameters->renderedFeatureProperties,
                                  .layoutResourceManager = layoutResourceManager};

    glyphManager->setURL(updateParameters->glyphURL);
    glyphManager->setFontFaces(updateParameters->fontFaces);

    // Update light.
    const bool lightChanged = renderLight.impl != updateParameters->light;

    if (lightChanged) {
        renderLight.impl = updateParameters->light;
        renderLight.transition(transitionParameters);
    }

    if (lightChanged || zoomChanged || globalStateChanged || renderLight.hasTransition()) {
        renderLight.evaluate(evaluationParameters);
    }

    // Update terrain. The per-frame drawable/DEM update happens later in
    // updateRenderTree once the render sources have been updated; here we only
    // (re)create or drop the RenderTerrain to match the style.
    //
    // Unregister the mesh layer group before dropping a RenderTerrain, on replacement as
    // well as on removal: the orchestrator holds its own reference and keeps drawing an
    // orphaned mesh otherwise, and the layer index is a multimap key, so a replacement
    // stacks up beside the old one rather than evicting it.
    const auto dropRenderTerrain = [&] {
        UniqueChangeRequestVec terrainChanges;
        renderTerrain->deactivate(terrainChanges);
        addChanges(terrainChanges);
        renderTerrain.reset();
    };

    // A terrain whose source is missing or is not a raster-dem has no elevation to build from: as in
    // gl-js, warn and draw the map flat, as if the style had no terrain. It takes effect once the
    // source is there, which is how an app that sets the terrain before it adds the source ends up.
    const auto terrainSourceImpl = [&](const auto& sources) -> const style::Source::Impl* {
        const auto& id = (*updateParameters->terrain)->sourceID;
        const auto it = std::ranges::find_if(*sources, [&](const auto& source) { return source->id == id; });
        return it != sources->end() ? it->get() : nullptr;
    };
    bool terrainUsable = false;
    if (updateParameters->terrain) {
        const auto* demImpl = terrainSourceImpl(updateParameters->sources);
        terrainUsable = demImpl && demImpl->type == style::SourceType::RasterDEM;
        const auto& id = (*updateParameters->terrain)->sourceID;
        if (terrainUsable) {
            unusableTerrainSource.clear();
        } else if (unusableTerrainSource != id) {
            unusableTerrainSource = id;
            Log::Warning(Event::Render,
                         demImpl ? "Terrain source \"" + id + "\" is not a raster-dem source, rendering without terrain"
                                 : "Terrain source \"" + id + "\" not found, rendering without terrain");
        }
    } else {
        unusableTerrainSource.clear();
    }

    if (terrainUsable) {
        const auto& terrainImpl = *updateParameters->terrain;
        const auto sourceImpl = terrainSourceImpl;
        // Whether the DEM is no longer the one the terrain was built from. What the terrain holds comes
        // from the source's tiles, which depend on its tileset (tile URLs, encoding, zoom range, ...)
        // and on nothing else: a setter such as setVolatile makes a new impl with the same tileset,
        // and the source keeps its tiles. A tileset that arrives where there was none changes nothing
        // unless the terrain already holds tiles, which happens when a source takes the place of
        // another and its TileJSON is yet to load.
        const auto demChanged = [&] {
            const auto* before = sourceImpl(sourceImpls);
            const auto* after = sourceImpl(updateParameters->sources);
            if (before == after) {
                return false;
            }
            const auto tilesetOf = [](const style::Source::Impl* impl) -> const std::optional<Tileset>* {
                return impl && impl->type == style::SourceType::RasterDEM
                           ? &static_cast<const style::TileSource::Impl*>(impl)->tileset
                           : nullptr;
            };
            const auto* was = tilesetOf(before);
            const auto* now = tilesetOf(after);
            if (!was || !now) {
                return true; // added, removed or put in under another type
            }
            return *now && *now != *was && (*was || renderTerrain->holdsDEMData());
        };
        if (renderTerrain) {
            if (renderTerrain->getSourceID() != terrainImpl->sourceID || demChanged()) {
                dropRenderTerrain();
            } else if (renderTerrain->getImpl() != terrainImpl) {
                // Only the exaggeration differs, and nothing built from the DEM depends on it.
                renderTerrain->setImpl(terrainImpl);
            }
        }
        if (!renderTerrain) {
            renderTerrain = std::make_unique<RenderTerrain>(*updateParameters->terrain);
        }
    } else if (renderTerrain) {
        dropRenderTerrain();
    }

    // Let every source's tile cover account for the height of the terrain, so that the
    // sources are asked for the tiles the terrain mesh will need. Without this the cover
    // is computed against the flat ground plane and relief leaning towards the camera -
    // the near edge of the view, at high zoom - is judged off-screen, leaving the mesh
    // there with an empty drape. Outlives the source update loop below.
    //
    // The elevation comes from every DEM tile the source has loaded, not from the ones it
    // drew last frame: those depend on the cover, so the cover would feed back into itself
    // and, with a still camera, alternate between two tile sets for good. This way it
    // changes only when DEM data arrives, and the cover settles.
    const bool terrainEnabled = renderTerrain && renderTerrain->isEnabled();
    const DEMElevationProvider elevationProvider{
        terrainEnabled ? getRenderSource(renderTerrain->getSourceID()) : nullptr,
        terrainEnabled ? renderTerrain->getExaggeration() : 1.0};
    tileParameters.elevationProvider = terrainEnabled ? &elevationProvider : nullptr;
    // With the view pitched the finest tiles belong under the camera, where the screen is densest,
    // not at the map centre far ahead of it: the point the mesh-tile cap measures from. Every
    // source takes it, so they ask for what the mesh covers.
    if (terrainEnabled) {
        tileParameters.tileLodOrigin = RenderTerrain::meshTileCapOrigin(updateParameters->transformState);
    }

    // A source whose minzoom is deeper than the far field's zoom is covered at that minzoom out
    // to the horizon: thousands of tiles at a steep pitch, each kept with its geometry for as
    // long as the view holds. The terrain mesh is capped to the tiles nearest the camera
    // (RenderTerrain::computeMeshCover), so keep the nearest few per mesh tile, measured from
    // the same point. The DEM source keeps its own cover.
    const size_t coverTileLimit = terrainEnabled ? terrainLoadBudget(updateParameters->terrainLoadMode).maxMeshTiles *
                                                       RenderTerrain::sourceTilesPerMeshTile
                                                 : 0;
    tileParameters.coverTileLimitOrigin = RenderTerrain::meshTileCapOrigin(updateParameters->transformState);

    // The ground under the camera's eye has to be known to keep the eye above it
    // (Renderer::Impl::render), and its DEM tile lies outside the view's cover as often as not.
    // So does the ground under the center, for the center clamp: with the center at sea level
    // over high ground the eye sits just above the slope, the elevated cover keeps little more
    // than the eye's tile, and the clamp never learned the height that would lift the camera.
    std::vector<LatLng> terrainGroundToKnow;
    if (terrainEnabled) {
        if (const auto eye = updateParameters->transformState.getFreeCameraOptions().getLocation()) {
            terrainGroundToKnow.push_back(eye->location);
        }
        terrainGroundToKnow.push_back(updateParameters->transformState.getLatLng());
    }

    const ImageDifference imageDiff = diffImages(imageImpls, updateParameters->images);
    imageImpls = updateParameters->images;

    // Only trigger tile reparse for changed images. Changed images only need a
    // relayout when they have a different size.
    bool hasImageDiff = !imageDiff.removed.empty();

    // Remove removed images from sprite atlas.
    for (const auto& entry : imageDiff.removed) {
        imageManager->removeImage(entry.first);
        patternAtlas->removePattern(entry.first);
    }

    // Add added images to sprite atlas.
    for (const auto& entry : imageDiff.added) {
        imageManager->addImage(entry.second);
    }

    // Update changed images.
    for (const auto& entry : imageDiff.changed) {
        if (imageManager->updateImage(entry.second.after)) {
            patternAtlas->removePattern(entry.first);
            hasImageDiff = true;
        }
    }

    imageManager->notifyIfMissingImageAdded();
    imageManager->setLoaded(updateParameters->spriteLoaded);

    const LayerDifference layerDiff = diffLayers(layerImpls, updateParameters->layers);
    layerImpls = updateParameters->layers;
    const bool layersAddedOrRemoved = !layerDiff.added.empty() || !layerDiff.removed.empty();

    std::vector<std::unique_ptr<ChangeRequest>> changes;

    // Remove render layers for removed layers.
    for (const auto& entry : layerDiff.removed) {
        MLN_TRACE_ZONE(remove layer);
        const auto hit = renderLayers.find(entry.first);
        if (hit != renderLayers.end()) {
            hit->second->layerRemoved(changes);
            renderLayers.erase(hit);
        }
    }

    // Create render layers for newly added layers.
    for (const auto& entry : layerDiff.added) {
        MLN_TRACE_ZONE(add layer);
        auto renderLayer = LayerManager::get()->createRenderLayer(entry.second);
        renderLayer->transition(transitionParameters);
        renderLayers.emplace(entry.first, std::move(renderLayer));
    }

    // Update render layers for changed layers.
    for (const auto& entry : layerDiff.changed) {
        MLN_TRACE_ZONE(change layer);
        if (const auto& renderLayer = renderLayers.at(entry.first)) {
            const auto& newLayer = entry.second.after;

            renderLayer->layerChanged(transitionParameters, newLayer, changes);
            renderLayer->transition(transitionParameters, newLayer);
        }
    }

    if (layersAddedOrRemoved) {
        orderedLayers.clear();
        orderedLayers.reserve(layerImpls->size());
        [[maybe_unused]] int32_t layerIndex = 0;
        for (const auto& layerImpl : *layerImpls) {
            RenderLayer* layer = renderLayers.at(layerImpl->id).get();
            assert(layer);
            orderedLayers.emplace_back(*layer);

            // We're mutating the list of ordered layers and must notify them of their new assigned indices
            layer->layerIndexChanged(layerIndex++, changes);
        }
    }
    assert(orderedLayers.size() == renderLayers.size());

    if (layersAddedOrRemoved || !layerDiff.changed.empty()) {
        glyphManager->evict(fontStacks(*layerImpls));
    }

    // A drape bakes a zoom-dependent layer once the camera stops, not on every frame of a gesture:
    // as in maplibre-gl-js (RenderToTexture.prepareForRender), a zoom-only change waits while the
    // zoom changes or the map is moving - a gesture held still or an animation - and bakes after.
    const bool cameraMoving = zoomChanged || updateParameters->transformState.isChanging();
    const bool drapeZoomSettled = terrainEnabled && drapeZoomPending && !cameraMoving;
    drapeZoomPending = terrainEnabled && (zoomChanged || (drapeZoomPending && cameraMoving));

    // Update layers for class and zoom changes.
    std::unordered_set<std::string> constantsMaskChanged;
    for (RenderLayer& layer : orderedLayers) {
        MLN_TRACE_ZONE(update layer);
        const std::string& id = layer.getID();
        const bool layerAddedOrChanged = layerDiff.added.contains(id) || layerDiff.changed.contains(id);
        evaluationParameters.layerChanged = layerAddedOrChanged;
        evaluationParameters.hasCrossfade = layer.hasCrossfade();
        // A layer drawn into a terrain drape keeps what it was drawn with until its tiles change, so a
        // drape target drawn while a pattern cross-fades after a zoom level change would keep the
        // half-faded pattern for good, finer than its neighbors'. Skip the fade there. Unlike
        // hasCrossfade, which says a fade is still running, this ends it.
        evaluationParameters.crossfadeSettled = layer.settlesCrossfade(terrainEnabled);

        // Only re-evaluate on change of zoom if the style has some reference to it
        using expression::Dependency;
        const bool zoomChangedAndMatters = zoomChanged && !layerAddedOrChanged &&
                                           (layer.getStyleDependencies() & Dependency::Zoom);

        // Similarly, only re-evaluate on a global state change if the layer
        // references the global state.
        const bool globalStateChangedAndMatters = globalStateChanged && !layerAddedOrChanged &&
                                                  (layer.getStyleDependencies() & Dependency::GlobalState);

        if (drapeZoomSettled && (layer.getStyleDependencies() & Dependency::Zoom)) {
            ++layer.paintRevision;
        }

        if (layerAddedOrChanged || zoomChangedAndMatters || globalStateChangedAndMatters ||
            evaluationParameters.hasCrossfade || layer.hasTransition()) {
            const auto previousMask = layer.evaluatedProperties->constantsMask();
            const bool wasInTransition = layer.hasTransition();
            layer.evaluate(evaluationParameters);
            // A drape over terrain bakes a layer again when its drapeStamp changes. A raster
            // layer's transition ends on a new style revision, as well as on the paint revision
            // below.
            if (wasInTransition && !layer.hasTransition() &&
                layer.baseImpl->getTypeInfo() == style::RasterLayer::Impl::staticTypeInfo()) {
                ++layer.styleRevision;
            }
            // The evaluated paint moves on each frame of a transition, and ends on its final value.
            if (wasInTransition) {
                ++layer.paintRevision;
            }
            if (previousMask != layer.evaluatedProperties->constantsMask()) {
                constantsMaskChanged.insert(id);
            }
        }
    }

    const SourceDifference sourceDiff = diffSources(sourceImpls, updateParameters->sources);
    sourceImpls = updateParameters->sources;

    // Remove render layers for removed sources.
    for (const auto& entry : sourceDiff.removed) {
        renderSources.erase(entry.first);
    }

    // Create render sources for newly added sources.
    for (const auto& entry : sourceDiff.added) {
        MLN_TRACE_ZONE(create source);
        std::unique_ptr<RenderSource> renderSource = RenderSource::create(entry.second, threadPool);
        renderSource->setObserver(this);
        renderSource->setCacheEnabled(tileCacheEnabled);
        renderSource->setFastPFOREnabled(updateParameters->fastPFOREnabled);
        renderSources.emplace(entry.first, std::move(renderSource));
    }
    transformState = updateParameters->transformState;
    const bool tiltedView = transformState.getPitch() != 0.0f;

    // Create parameters for the render tree.
    auto renderTreeParameters = std::make_unique<RenderTreeParameters>(updateParameters->transformState,
                                                                       updateParameters->mode,
                                                                       updateParameters->debugOptions,
                                                                       updateParameters->timePoint,
                                                                       renderLight.getEvaluated());

    std::set<LayerRenderItem> layerRenderItems;
    layersNeedPlacement.clear();
    auto renderItemsEmplaceHint = layerRenderItems.begin();

    // Reserve size for filteredLayersForSource if there are sources.
    if (!sourceImpls->empty()) {
        filteredLayersForSource.reserve(layerImpls->size());
    }

    // Track which layers are flagged for rendering
    std::vector<bool> updateList(orderedLayers.size());

    // Update all sources and initialize renderItems.
    for (const auto& sourceImpl : *sourceImpls) {
        MLN_TRACE_ZONE(update source);
        MLN_ZONE_STR(sourceImpl->id);

        RenderSource* source = renderSources.at(sourceImpl->id).get();
        bool sourceNeedsRendering = false;
        bool sourceNeedsRelayout = false;

        for (std::size_t index = 0; index < orderedLayers.size(); ++index) {
            RenderLayer& layer = orderedLayers[index];
            const auto* layerInfo = layer.baseImpl->getTypeInfo();
            const bool layerIsVisible = layer.baseImpl->visibility != style::VisibilityType::None;
            const bool zoomFitsLayer = layer.supportsZoom(zoomHistory.lastZoom);
            renderTreeParameters->has3D |= (layerInfo->pass3d == LayerTypeInfo::Pass3D::Required);

            if (layerInfo->source != LayerTypeInfo::Source::NotRequired) {
                if (layer.baseImpl->source == sourceImpl->id) {
                    const std::string& layerId = layer.getID();
                    // A global state change requires a relayout of this
                    // layer's source if one of the changed state properties
                    // is referenced by anything that is baked into the tile's
                    // buckets: the filter, layout properties, or data-driven
                    // paint properties (i.e. expressions retained in the
                    // evaluated properties).
                    const bool globalStateRequiresRelayout = [&] {
                        if (!globalStateChanged || !((layer.baseImpl->getLayoutDependencies() |
                                                      layer.evaluatedProperties->getEvaluatedDependencies()) &
                                                     expression::Dependency::GlobalState)) {
                            return false;
                        }
                        if (!changedGlobalStateKeys) {
                            return true;
                        }
                        std::set<std::string> refs;
                        layer.baseImpl->collectLayoutGlobalStateRefs(refs);
                        layer.evaluatedProperties->collectEvaluatedGlobalStateRefs(refs);
                        return expression::globalStateRefsIntersect(&refs, changedGlobalStateKeys.get());
                    }();
                    sourceNeedsRelayout = (sourceNeedsRelayout || hasImageDiff ||
                                           constantsMaskChanged.contains(layerId) ||
                                           hasLayoutDifference(layerDiff, layerId) || globalStateRequiresRelayout);
                    if (layerIsVisible) {
                        filteredLayersForSource.push_back(layer.evaluatedProperties);
                        if (zoomFitsLayer) {
                            sourceNeedsRendering = true;
                            renderItemsEmplaceHint = layerRenderItems.emplace_hint(
                                renderItemsEmplaceHint, layer, source, static_cast<uint32_t>(index));
                            updateList[index] = true;
                        }
                    }
                }
                continue;
            }

            // Handle layers without source.
            if (layerIsVisible && zoomFitsLayer && sourceImpl.get() == sourceImpls->at(0).get()) {
                if (backgroundLayerAsColor && layer.baseImpl == layerImpls->front()) {
                    const auto& solidBackground = layer.getSolidBackground();
                    if (solidBackground) {
                        renderTreeParameters->backgroundColor = *solidBackground;
                        continue; // This layer is shown with background color,
                                  // and it shall not be added to render items.
                    }
                }
                renderItemsEmplaceHint = layerRenderItems.emplace_hint(
                    renderItemsEmplaceHint, layer, nullptr, static_cast<uint32_t>(index));
                updateList[index] = true;
            }
        }
        // Mark DEM source as needed for terrain rendering
        const bool isDemSource = renderTerrain && renderTerrain->isEnabled() &&
                                 sourceImpl->id == renderTerrain->getSourceID();
        if (isDemSource) {
            sourceNeedsRendering = true;
        }
        tileParameters.coverTileLimit = isDemSource ? 0 : coverTileLimit;
        tileParameters.coverMinZoomReach = terrainEnabled && !isDemSource ? RenderTerrain::sourceMinZoomReach()
                                                                          : std::nullopt;
        tileParameters.alsoCover = isDemSource ? terrainGroundToKnow : std::vector<LatLng>{};
        // The tiles the terrain mesh is drawn for: the DEM source covers those and no others
        // (TileParameters::meshTiles). The source is bound first, as its own cover is the first
        // that needs the mesh.
        tileParameters.meshTiles = nullptr;
        if (isDemSource) {
            renderTerrain->prepareSource(*this);
            const auto meshCover = renderTerrain->computeMeshCover(updateParameters->transformState, updateParameters);
            tileParameters.meshTiles = std::make_shared<const std::vector<UnwrappedTileID>>(meshCover.begin(),
                                                                                            meshCover.end());
        }
        tileParameters.leaveOutEmptyTiles = terrainEnabled && !isDemSource && RenderTerrain::leavesOutEmptyTiles();

        tileParameters.isUpdateSynchronous = sourceImpl->isUpdateSynchronous();
        // The DEM source additionally keeps the coarser ancestors of its cover that are already
        // loaded, so that a tile another layer draws from - shallower far-field LOD tiles,
        // overzoomed sources with a low maxzoom - can bind a DEM ancestor for elevation (see
        // TileParameters).
        tileParameters.retainAncestorLevels = isDemSource ? RenderTerrain::demAncestorLevels : 0;
        source->update(sourceImpl, filteredLayersForSource, sourceNeedsRendering, sourceNeedsRelayout, tileParameters);
        filteredLayersForSource.clear();

        // Update all layers with their new renderability status, if it changed.
        for (size_t i = 0; i < updateList.size(); i++) {
            if (orderedLayers[i].get().isLayerRenderable() != updateList[i]) {
                orderedLayers[i].get().markLayerRenderable(updateList[i], changes);
            }
        }
        addChanges(changes);
    }

    // Enable 3D mode if terrain is present
    if (renderTerrain && renderTerrain->isEnabled()) {
        renderTreeParameters->has3D = true;
    }

    renderTreeParameters->loaded = updateParameters->styleLoaded && isLoaded();
    if (!isMapModeContinuous && !renderTreeParameters->loaded) {
        return nullptr;
    }

    // Prepare. Update all matrices and generate data that we should upload to the GPU.
    for (const auto& [name, renderSource] : renderSources) {
        MLN_TRACE_ZONE(prepare source);
        if (renderSource->isEnabled()) {
            renderSource->prepare({.transform = renderTreeParameters->transformParams,
                                   .debugOptions = updateParameters->debugOptions,
                                   .imageManager = *imageManager,
                                   .sourceName = name});
        }
    }

    auto opaquePassCutOffEstimation = layerRenderItems.size();
    for (auto& renderItem : layerRenderItems) {
        RenderLayer& renderLayer = renderItem.layer;
        MLN_TRACE_ZONE(prepare layer);
        MLN_ZONE_STR(renderLayer.getID());

        renderLayer.prepare({.source = renderItem.source,
                             .imageManager = *imageManager,
                             .patternAtlas = *patternAtlas,
                             .lineAtlas = *lineAtlas,
                             .state = updateParameters->transformState,
                             .terrain = terrainEnabled});
        if (renderLayer.needsPlacement()) {
            layersNeedPlacement.emplace_back(renderLayer);
        }
        if (renderTreeParameters->opaquePassCutOff == 0) {
            --opaquePassCutOffEstimation;
            if (renderLayer.is3D()) {
                renderTreeParameters->opaquePassCutOff = uint32_t(opaquePassCutOffEstimation);
            }
        }
    }

    // Symbol placement.
    assert((updateParameters->mode == MapMode::Tile) || !placedSymbolDataCollected);
    bool symbolBucketsChanged = false;
    bool symbolBucketsAdded = false;
    std::set<std::string> usedSymbolLayers;
    const auto longitude = static_cast<float>(updateParameters->transformState.getLatLng().longitude());
    for (auto it = layersNeedPlacement.crbegin(); it != layersNeedPlacement.crend(); ++it) {
        MLN_TRACE_ZONE(placement layer);
        RenderLayer& layer = *it;
        auto result = crossTileSymbolIndex.addLayer(layer, longitude, terrainEnabled ? renderTerrain.get() : nullptr);
        if (isMapModeContinuous) {
            usedSymbolLayers.insert(layer.getID());
            symbolBucketsAdded = symbolBucketsAdded || (result & CrossTileSymbolIndex::AddLayerResult::BucketsAdded);
            symbolBucketsChanged = symbolBucketsChanged || (result != CrossTileSymbolIndex::AddLayerResult::NoChanges);
        }
    }

    if (isMapModeContinuous) {
        MLN_TRACE_ZONE(placement);

        std::optional<Duration> placementUpdatePeriodOverride;
        if (symbolBucketsAdded && !tiltedView) {
            // If the view is not tilted, we want *the new* symbols to show up
            // faster, however simple setting `placementChanged` to `true` would
            // initiate placement too often as new buckets usually come from
            // several rendered tiles in a row within a short period of time.
            // Instead, we squeeze placement update period to coalesce buckets
            // updates from several tiles. On contrary, with the tilted view
            // it's more important to make placement rarely for performance
            // reasons and as the new symbols are normally "far away" and the
            // user is not that interested to see them ASAP.
            placementUpdatePeriodOverride = std::optional<Duration>(Milliseconds(30));
        }

        renderTreeParameters->placementChanged = !placementController.placementIsRecent(
            updateParameters->timePoint,
            static_cast<float>(updateParameters->transformState.getZoom()),
            placementUpdatePeriodOverride);
        symbolBucketsChanged |= renderTreeParameters->placementChanged;
        if (renderTreeParameters->placementChanged) {
            Mutable<Placement> placement = Placement::create(updateParameters, placementController.getPlacement());
            placement->setTerrain(terrainEnabled ? renderTerrain.get() : nullptr);
            placement->placeLayers(layersNeedPlacement);
            placement->setTerrain(nullptr); // so the kept Placement holds no pointer to it
            placementController.setPlacement(std::move(placement));
            crossTileSymbolIndex.pruneUnusedLayers(usedSymbolLayers);
            for (const auto& entry : renderSources) {
                entry.second->updateFadingTiles();
            }
        } else {
            placementController.setPlacementStale();
        }
        renderTreeParameters->symbolFadeChange = placementController.getPlacement()->symbolFadeChange(
            updateParameters->timePoint);
        // A gesture's end and an animation's frames bring the frame that bakes; only a stop needs one.
        renderTreeParameters->needsRepaint = hasTransitions(updateParameters->timePoint) ||
                                             (drapeZoomPending && !updateParameters->transformState.isChanging());
    } else {
        MLN_TRACE_ZONE(placement);

        renderTreeParameters->placementChanged = symbolBucketsChanged = !layersNeedPlacement.empty();
        if (renderTreeParameters->placementChanged) {
            Mutable<Placement> placement = Placement::create(updateParameters);
            placement->collectPlacedSymbolData(placedSymbolDataCollected);
            placement->setTerrain(terrainEnabled ? renderTerrain.get() : nullptr);
            placement->placeLayers(layersNeedPlacement);
            placement->setTerrain(nullptr); // so the kept Placement holds no pointer to it
            placementController.setPlacement(std::move(placement));
        }
        crossTileSymbolIndex.reset();
        renderTreeParameters->symbolFadeChange = 1.0f;
        renderTreeParameters->needsRepaint = false;
    }

    if (!renderTreeParameters->needsRepaint && renderTreeParameters->loaded) {
        MLN_TRACE_ZONE(reduce);
        // Notify observer about unused images when map is fully loaded
        // and there are no ongoing transitions.
        imageManager->reduceMemoryUseIfCacheSizeExceedsLimit();
    }

    std::vector<std::unique_ptr<RenderItem>> sourceRenderItems;
    for (const auto& entry : renderSources) {
        if (entry.second->isEnabled()) {
            sourceRenderItems.emplace_back(entry.second->createRenderItem());
        }
    }

    return std::make_unique<RenderTreeImpl>(std::move(renderTreeParameters),
                                            std::move(layerRenderItems),
                                            std::move(sourceRenderItems),
                                            *lineAtlas,
                                            *patternAtlas,
                                            std::move(layersNeedPlacement),
                                            placementController.getPlacement(),
                                            symbolBucketsChanged,
                                            terrainEnabled ? renderTerrain.get() : nullptr,
                                            startTime);
}

std::vector<Feature> RenderOrchestrator::queryRenderedFeatures(const ScreenLineString& geometry,
                                                               const RenderedQueryOptions& options) const {
    MLN_TRACE_FUNC();

    std::unordered_map<std::string, const RenderLayer*> layers;
    if (options.layerIDs) {
        for (const auto& layerID : *options.layerIDs) {
            if (const RenderLayer* layer = getRenderLayer(layerID)) {
                layers.emplace(layer->getID(), layer);
            }
        }
    } else {
        for (const auto& entry : renderLayers) {
            layers.emplace(entry.second->getID(), entry.second.get());
        }
    }

    return queryRenderedFeatures(geometry, options, layers);
}

void RenderOrchestrator::queryRenderedSymbols(std::unordered_map<std::string, std::vector<Feature>>& resultsByLayer,
                                              const ScreenLineString& geometry,
                                              const std::unordered_map<std::string, const RenderLayer*>& layers,
                                              const RenderedQueryOptions& options) const {
    MLN_TRACE_FUNC();

    const auto hasCrossTileIndex = [](const auto& pair) {
        return pair.second->baseImpl->getTypeInfo()->crossTileIndex == style::LayerTypeInfo::CrossTileIndex::Required;
    };

    std::unordered_map<std::string, const RenderLayer*> crossTileSymbolIndexLayers;
    std::ranges::copy_if(
        layers, std::inserter(crossTileSymbolIndexLayers, crossTileSymbolIndexLayers.begin()), hasCrossTileIndex);

    if (crossTileSymbolIndexLayers.empty()) {
        return;
    }
    const Placement& placement = *placementController.getPlacement();
    auto renderedSymbols = placement.getCollisionIndex().queryRenderedSymbols(geometry);
    std::vector<std::reference_wrapper<const RetainedQueryData>> bucketQueryData;
    bucketQueryData.reserve(renderedSymbols.size());
    for (const auto& entry : renderedSymbols) {
        bucketQueryData.emplace_back(placement.getQueryData(entry.first));
    }
    // Although symbol query is global, symbol results are only sortable within
    // a bucket For a predictable global sort renderItems, we sort the buckets
    // based on their corresponding tile position
    std::ranges::sort(bucketQueryData, [](const RetainedQueryData& a, const RetainedQueryData& b) {
        return std::tie(a.tileID.canonical.z, a.tileID.canonical.y, a.tileID.wrap, a.tileID.canonical.x) <
               std::tie(b.tileID.canonical.z, b.tileID.canonical.y, b.tileID.wrap, b.tileID.canonical.x);
    });

    for (auto wrappedQueryData : bucketQueryData) {
        auto& queryData = wrappedQueryData.get();
        auto bucketSymbols = queryData.featureIndex->lookupSymbolFeatures(renderedSymbols[queryData.bucketInstanceId],
                                                                          options,
                                                                          globalState.get(),
                                                                          crossTileSymbolIndexLayers,
                                                                          queryData.tileID,
                                                                          queryData.featureSortOrder);

        for (auto layer : bucketSymbols) {
            auto& resultFeatures = resultsByLayer[layer.first];
            std::ranges::move(layer.second, std::inserter(resultFeatures, resultFeatures.end()));
        }
    }
}

std::vector<Feature> RenderOrchestrator::queryRenderedFeatures(
    const ScreenLineString& geometry,
    const RenderedQueryOptions& options,
    const std::unordered_map<std::string, const RenderLayer*>& layers) const {
    MLN_TRACE_FUNC();

    std::unordered_set<std::string> sourceIDs;
    std::unordered_map<std::string, const RenderLayer*> filteredLayers;
    for (const auto& pair : layers) {
        if (!pair.second->needsRendering() || !pair.second->supportsZoom(zoomHistory.lastZoom)) {
            continue;
        }
        filteredLayers.emplace(pair);
        sourceIDs.emplace(pair.second->baseImpl->source);
    }

    mat4 projMatrix;
    transformState.getProjMatrix(projMatrix);

    // Tile-source and shape-annotation queries unproject the screen geometry at sea level. On
    // 3D terrain a tapped pixel's ray meets the draped surface first, so substitute, for each
    // point, the sea-level projection of the surface coordinate under it: the sea-level
    // unprojection downstream then yields that surface coordinate. Symbols keep the original
    // screen geometry - their collision boxes already sit at the terrain elevation - so a
    // symbol-only query (queryPointAnnotations, which iOS runs every frame with annotation views)
    // skips the picks.
    const bool queriesBesidesSymbols = std::ranges::any_of(filteredLayers, [](const auto& pair) {
        return pair.second->baseImpl->getTypeInfo()->crossTileIndex != style::LayerTypeInfo::CrossTileIndex::Required;
    });
    ScreenLineString surfaceGeometry = geometry;
    if (renderTerrain && renderTerrain->isEnabled() && queriesBesidesSymbols) {
        for (auto& point : surfaceGeometry) {
            if (const auto surface = renderTerrain->pickLatLng(transformState, point)) {
                ScreenCoordinate projected = transformState.latLngToScreenCoordinate(*surface);
                projected.y = transformState.getSize().height - projected.y; // back to y-down
                point = projected;
            }
        }
    }

    std::unordered_map<std::string, std::vector<Feature>> resultsByLayer;
    for (const auto& sourceID : sourceIDs) {
        if (RenderSource* renderSource = getRenderSource(sourceID)) {
            auto sourceResults = renderSource->queryRenderedFeatures(
                surfaceGeometry, transformState, filteredLayers, options, globalState.get(), projMatrix);
            std::ranges::move(sourceResults, std::inserter(resultsByLayer, resultsByLayer.begin()));
        }
    }

    queryRenderedSymbols(resultsByLayer, geometry, filteredLayers, options);

    mln::DynamicFeatureIndex dynamicIndex;
    for (const auto& pair : filteredLayers) {
        const RenderLayer* layer = pair.second;
        layer->populateDynamicRenderFeatureIndex(dynamicIndex);
    }
    dynamicIndex.query(resultsByLayer, surfaceGeometry, transformState);
    std::vector<Feature> result;

    if (resultsByLayer.empty()) {
        return result;
    }

    // Combine all results based on the style layer renderItems.
    for (const auto& pair : filteredLayers) {
        auto it = resultsByLayer.find(pair.second->baseImpl->id);
        if (it != resultsByLayer.end()) {
            std::move(it->second.begin(), it->second.end(), std::back_inserter(result));
        }
    }

    return result;
}

std::vector<Feature> RenderOrchestrator::queryShapeAnnotations(const ScreenLineString& geometry) const {
    MLN_TRACE_FUNC();

    assert(LayerManager::annotationsEnabled);
    std::unordered_map<std::string, const RenderLayer*> shapeAnnotationLayers;
    RenderedQueryOptions options;
    for (const auto& layerImpl : *layerImpls) {
        if (std::mismatch(layerImpl->id.begin(),
                          layerImpl->id.end(),
                          AnnotationManager::ShapeLayerID.begin(),
                          AnnotationManager::ShapeLayerID.end())
                .second == AnnotationManager::ShapeLayerID.end()) {
            if (const RenderLayer* layer = getRenderLayer(layerImpl->id)) {
                shapeAnnotationLayers.emplace(layer->getID(), layer);
            }
        }
    }

    return queryRenderedFeatures(geometry, options, shapeAnnotationLayers);
}

std::vector<Feature> RenderOrchestrator::querySourceFeatures(const std::string& sourceID,
                                                             const SourceQueryOptions& options) const {
    MLN_TRACE_FUNC();

    const RenderSource* source = getRenderSource(sourceID);
    if (!source) return {};

    return source->querySourceFeatures(options, globalState.get());
}

FeatureExtensionValue RenderOrchestrator::queryFeatureExtensions(
    const std::string& sourceID,
    const Feature& feature,
    const std::string& extension,
    const std::string& extensionField,
    const std::optional<std::map<std::string, Value>>& args) const {
    MLN_TRACE_FUNC();

    if (RenderSource* renderSource = getRenderSource(sourceID)) {
        return renderSource->queryFeatureExtensions(feature, extension, extensionField, args);
    }
    return {};
}

// NOLINTNEXTLINE(readability-make-member-function-const): it changes the render source it points to
void RenderOrchestrator::setFeatureState(const std::string& sourceID,
                                         const std::optional<std::string>& sourceLayerID,
                                         const std::string& featureID,
                                         const FeatureState& state) {
    MLN_TRACE_FUNC();

    if (RenderSource* renderSource = getRenderSource(sourceID)) {
        renderSource->setFeatureState(sourceLayerID, featureID, state);
    }
}

void RenderOrchestrator::getFeatureState(FeatureState& state,
                                         const std::string& sourceID,
                                         const std::optional<std::string>& sourceLayerID,
                                         const std::string& featureID) const {
    MLN_TRACE_FUNC();

    if (RenderSource* renderSource = getRenderSource(sourceID)) {
        renderSource->getFeatureState(state, sourceLayerID, featureID);
    }
}

// NOLINTNEXTLINE(readability-make-member-function-const): it changes the render source it points to
void RenderOrchestrator::removeFeatureState(const std::string& sourceID,
                                            const std::optional<std::string>& sourceLayerID,
                                            const std::optional<std::string>& featureID,
                                            const std::optional<std::string>& stateKey) {
    MLN_TRACE_FUNC();

    if (RenderSource* renderSource = getRenderSource(sourceID)) {
        renderSource->removeFeatureState(sourceLayerID, featureID, stateKey);
    }
}

void RenderOrchestrator::setTileCacheEnabled(bool enable) {
    tileCacheEnabled = enable;

    for (const auto& entry : renderSources) {
        entry.second->setCacheEnabled(enable);
    }
}

bool RenderOrchestrator::getTileCacheEnabled() const {
    return tileCacheEnabled;
}

void RenderOrchestrator::reduceMemoryUse() {
    MLN_TRACE_FUNC();

    filteredLayersForSource.shrink_to_fit();
    for (const auto& entry : renderSources) {
        entry.second->reduceMemoryUse();
    }
    imageManager->reduceMemoryUse();
    observer->onInvalidate();
}

void RenderOrchestrator::dumpDebugLogs() {
    MLN_TRACE_FUNC();

    for (const auto& entry : renderSources) {
        entry.second->dumpDebugLogs();
    }

    imageManager->dumpDebugLogs();
}

void RenderOrchestrator::collectPlacedSymbolData(bool enable) {
    placedSymbolDataCollected = enable;
}

const std::vector<PlacedSymbolData>& RenderOrchestrator::getPlacedSymbolsData() const {
    return placementController.getPlacement()->getPlacedSymbolsData();
}

RenderLayer* RenderOrchestrator::getRenderLayer(const std::string& id) {
    auto it = renderLayers.find(id);
    return it != renderLayers.end() ? it->second.get() : nullptr;
}

const RenderLayer* RenderOrchestrator::getRenderLayer(const std::string& id) const {
    auto it = renderLayers.find(id);
    return it != renderLayers.end() ? it->second.get() : nullptr;
}

RenderSource* RenderOrchestrator::getRenderSource(const std::string& id) const {
    auto it = renderSources.find(id);
    return it != renderSources.end() ? it->second.get() : nullptr;
}

bool RenderOrchestrator::hasTransitions(TimePoint timePoint) const {
    if (renderLight.hasTransition()) {
        return true;
    }

    for (const auto& entry : renderLayers) {
        if (entry.second->hasTransition()) {
            return true;
        }
    }

    if (placementController.hasTransitions(timePoint)) {
        return true;
    }

    for (const auto& entry : renderSources) {
        if (entry.second->hasFadingTiles()) {
            return true;
        }
    }

    return false;
}

bool RenderOrchestrator::isLoaded() const {
    MLN_TRACE_FUNC();

    // do the simple boolean check before iterating over all the tiles in all the sources
    if (!imageManager->isLoaded()) {
        return false;
    }

    for (const auto& entry : renderSources) {
        if (!entry.second->isLoaded()) {
            return false;
        }
    }

    return true;
}

void RenderOrchestrator::clearData() {
    MLN_TRACE_FUNC();

    if (!sourceImpls->empty()) sourceImpls = makeMutable<std::vector<Immutable<style::Source::Impl>>>();
    if (!layerImpls->empty()) layerImpls = makeMutable<std::vector<Immutable<style::Layer::Impl>>>();
    if (!imageImpls->empty()) imageImpls = makeMutable<std::vector<Immutable<style::Image::Impl>>>();

    UniqueChangeRequestVec changes;
    for (const auto& entry : renderLayers) {
        entry.second->layerRemoved(changes);
    }
    addChanges(changes);

    debugLayerGroups.clear();

    renderSources.clear();
    renderLayers.clear();

    crossTileSymbolIndex.reset();

    if (!lineAtlas->isEmpty()) lineAtlas = std::make_unique<LineAtlas>();
    if (!patternAtlas->isEmpty()) patternAtlas = std::make_unique<PatternAtlas>();

    imageManager->clear();
    glyphManager->evict(fontStacks(*layerImpls));
}

void RenderOrchestrator::addChanges(UniqueChangeRequestVec& changes) {
    pendingChanges.insert(
        pendingChanges.end(), std::make_move_iterator(changes.begin()), std::make_move_iterator(changes.end()));
    changes.clear();
}

void RenderOrchestrator::updateLayerIndex(LayerGroupBasePtr layerGroup, const int32_t newIndex) {
    MLN_TRACE_FUNC();

    if (!layerGroup || layerGroup->getLayerIndex() == newIndex) {
        return;
    }
    const auto range = layerGroupsByLayerIndex.equal_range(layerGroup->getLayerIndex());
    for (auto it = range.first; it != range.second; ++it) {
        if (it->second == layerGroup) {
            layerGroupsByLayerIndex.erase(it);
            layerGroup->updateLayerIndex(newIndex);
            layerGroupsByLayerIndex.insert(std::make_pair(newIndex, std::move(layerGroup)));
            return;
        }
    }
    // We're not tracking the layer, indicating that it's currently disabled, so update it directly.
    layerGroup->updateLayerIndex(newIndex);
}

bool RenderOrchestrator::addLayerGroup(LayerGroupBasePtr layerGroup) {
    MLN_TRACE_FUNC();

    const auto index = layerGroup->getLayerIndex();
    const auto range = layerGroupsByLayerIndex.equal_range(index);
    bool found = false;
    for (auto it = range.first; it != range.second; ++it) {
        if (it->second == layerGroup) {
            assert(layerGroup->getLayerIndex() == it->first);
            found = true;
            // not added
            break;
        }
    }
    if (found) {
        return false; // not added
    } else {
        layerGroupsByLayerIndex.insert(std::make_pair(index, std::move(layerGroup)));
        return true; // added
    }
}

bool RenderOrchestrator::removeLayerGroup(const LayerGroupBasePtr& layerGroup) {
    MLN_TRACE_FUNC();

    if (!layerGroup) {
        return false;
    }
    const auto range = layerGroupsByLayerIndex.equal_range(layerGroup->getLayerIndex());
    for (auto it = range.first; it != range.second; ++it) {
        if (it->second == layerGroup) {
            layerGroupsByLayerIndex.erase(it);
            return true;
        }
    }
    return false;
}

size_t RenderOrchestrator::numLayerGroups() const noexcept {
    return layerGroupsByLayerIndex.size();
}

void RenderOrchestrator::updateLayers(gfx::ShaderRegistry& shaders,
                                      gfx::Context& context,
                                      const TransformState& state,
                                      const std::shared_ptr<UpdateParameters>& updateParameters,
                                      const PaintParameters& paintParameters,
                                      const RenderTree& renderTree,
                                      const TexturePool& texturePool) {
    MLN_TRACE_FUNC();

    const bool isMapModeContinuous = updateParameters->mode == MapMode::Continuous;
    const auto transitionOptions = isMapModeContinuous ? updateParameters->transitionOptions
                                                       : style::TransitionOptions();
    const auto defDuration = isMapModeContinuous ? util::DEFAULT_TRANSITION_DURATION : Duration::zero();
    const PropertyEvaluationParameters evalParameters{
        getZoomHistory(),
        updateParameters->timePoint,
        transitionOptions.duration.value_or(defDuration),
    };

    const auto& items = renderTree.getLayerRenderItemMap();

    std::vector<std::unique_ptr<ChangeRequest>> changes;
    changes.reserve(items.size() * 3);

    // Progressive tile build: cap how many new tiles construct their drawables this frame so
    // a burst of newly revealed tiles (tilt/pan/zoom-in) is spread over frames instead of
    // stalling one. Layers consume from this budget before building a new tile (fill/line).
    // The cap comes from the map's TerrainLoadMode; Quality (default) is unlimited.
    const int tileBuildBudget = terrainLoadBudget(updateParameters->terrainLoadMode).newTileBuildsPerFrame;
    context.resetNewTileBuildBudget(tileBuildBudget > 0 ? tileBuildBudget : (1 << 30));

    gfx::RenderingStats::FrameRenderedFeaturesMap allFeatures;
    allFeatures.reserve(items.size());

    for (const auto& item : items) {
        auto& renderLayer = item.layer.get();
        const auto& layerId = renderLayer.getId();
#if MLN_RENDER_BACKEND_OPENGL
        // Android Emulator: Goldfish is *very* broken. This will prevent a crash
        // inside the GL translation layer at the cost of emulator performance.
        if (androidGoldfishMitigationEnabled) {
            renderLayer.removeAllDrawables();
        }
#endif
        try {
            renderLayer.update(shaders, context, state, updateParameters, paintParameters, renderTree, changes);
        } catch (...) {
            observer->onRenderError(std::current_exception());
        }

        // Accumulate rendered features from each render layer, leaving each one empty.
        if (!renderLayer.stats.renderedFeatures.empty()) {
            const auto& sourceId = item.source ? item.source->getId() : std::string{};

            // don't use insert to eliminate the double-lookup because it doesn't
            // guarantee that the source isn't moved when the item is not inserted.
            if (const auto hit = allFeatures.find({.sourceID = sourceId, .layerID = layerId});
                hit != allFeatures.end()) {
                RenderLayer::Stats::merge(hit->second, renderLayer.stats.renderedFeatures);
            } else {
                allFeatures.insert(
                    {{.sourceID = sourceId, .layerID = layerId}, std::move(renderLayer.stats.renderedFeatures)});
            }
            renderLayer.stats.renderedFeatures.clear();
        }
    }

    // Update terrain if enabled
    if (renderTerrain && renderTerrain->isEnabled()) {
        renderTerrain->update(*this, shaders, context, texturePool, state, updateParameters, renderTree, changes);
    }

    addChanges(changes);

    std::swap(frameRenderedFeatures, allFeatures);
}

void RenderOrchestrator::processChanges() {
    auto localChanges = std::move(pendingChanges);
    for (auto& change : localChanges) {
        change->execute(*this);
    }
}

bool RenderOrchestrator::addRenderTarget(RenderTargetPtr renderTarget) {
    auto it = std::ranges::find(renderTargets, renderTarget);
    if (it == renderTargets.end()) {
        renderTargets.emplace_back(renderTarget);
        return true;
    } else {
        return false;
    }
}

bool RenderOrchestrator::removeRenderTarget(const RenderTargetPtr& renderTarget) {
    auto it = std::ranges::find(renderTargets, renderTarget);
    if (it != renderTargets.end()) {
        renderTargets.erase(it);
        return true;
    } else {
        return false;
    }
}

void RenderOrchestrator::addRenderTargets(const TexturePool& texturePool) {
    // The pool owns the terrain drape targets and drops them when their tile leaves
    // the cover, so rebuild our drape entries from it each frame. Merely adding
    // would keep every drape target ever created alive here, rendering forever.
    //
    // Non-drape targets (the hillshade prepare targets, added by change request) are
    // owned by their tile's bucket. When only this list still references one, the
    // bucket has been evicted, so drop it here too; otherwise its offscreen (prepare)
    // and DEM input textures leak as hillshade tiles cycle in and out of the cover.
    renderTargets.erase(std::remove_if(renderTargets.begin(),
                                       renderTargets.end(),
                                       [](const RenderTargetPtr& renderTarget) {
                                           if (!renderTarget) return true;
                                           if (renderTarget->getDrapeTileID().has_value()) return true;
                                           return renderTarget.use_count() == 1;
                                       }),
                        renderTargets.end());
    texturePool.visitRenderTargets(
        [&](const RenderTargetPtr& renderTarget) { renderTargets.emplace_back(renderTarget); });
}

void RenderOrchestrator::updateDebugLayerGroups(const RenderTree& renderTree, PaintParameters& parameters) {
    for (const RenderItem& item : renderTree.getSourceRenderItems()) {
        item.updateDebugDrawables(debugLayerGroups, parameters);
    }
}

void RenderOrchestrator::onGlyphsLoaded(const FontStack& fontStack, const GlyphRange& range) {
    observer->onGlyphsLoaded(fontStack, range);
}

void RenderOrchestrator::onGlyphsError(const FontStack& fontStack,
                                       const GlyphRange& glyphRange,
                                       std::exception_ptr error) {
    MLN_TRACE_FUNC();

    std::stringstream ss;
    ss << "Failed to load glyph range ";
    if (glyphRange.type == FontPBF) {
        ss << glyphRange.first << "-" << glyphRange.second;
    } else {
        ss << (int)glyphRange.type << "(font file)";
    }
    ss << " for font stack " << fontStackToString(fontStack) << ":( " << util::toString(error) << ")";
    auto errorDetail = ss.str();
    Log::Error(Event::Style, errorDetail);
    observer->onResourceError(error);
}

void RenderOrchestrator::onGlyphsRequested(const FontStack& fontStack, const GlyphRange& range) {
    observer->onGlyphsRequested(fontStack, range);
}

void RenderOrchestrator::onTileError(RenderSource& source, const OverscaledTileID& tileID, std::exception_ptr error) {
    MLN_TRACE_FUNC();

    Log::Error(Event::Style,
               "Failed to load tile " + util::toString(tileID) + " for source " + source.baseImpl->id + ": " +
                   util::toString(error));
    observer->onResourceError(error);
}

void RenderOrchestrator::onTileChanged(RenderSource&, const OverscaledTileID&) {
    MLN_TRACE_FUNC();

    observer->onInvalidate();
}

void RenderOrchestrator::onTileAction(RenderSource&,
                                      TileOperation op,
                                      const OverscaledTileID& id,
                                      const std::string& sourceID) {
    observer->onTileAction(op, id, sourceID);
}

void RenderOrchestrator::onSymbolError(RenderSource&, const std::string& message) {
    observer->onSymbolError(message);
}

void RenderOrchestrator::onStyleImageMissing(const std::string& id, const std::function<void()>& done) {
    MLN_TRACE_FUNC();

    observer->onStyleImageMissing(id, done);
}

void RenderOrchestrator::onRemoveUnusedStyleImages(const std::vector<std::string>& unusedImageIDs) {
    MLN_TRACE_FUNC();

    observer->onRemoveUnusedStyleImages(unusedImageIDs);
}

} // namespace mln
