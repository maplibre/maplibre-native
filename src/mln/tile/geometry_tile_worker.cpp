#include <mln/layermanager/layer_manager.hpp>
#include <mln/layout/layout.hpp>
#include <mln/layout/pattern_layout.hpp>
#include <mln/layout/symbol_layout.hpp>
#include <mln/renderer/bucket_parameters.hpp>
#include <mln/renderer/buckets/symbol_bucket.hpp>
#include <mln/renderer/group_by_layout.hpp>
#include <mln/renderer/layers/render_fill_extrusion_layer.hpp>
#include <mln/renderer/layers/render_fill_layer.hpp>
#include <mln/renderer/layers/render_line_layer.hpp>
#include <mln/renderer/layers/render_symbol_layer.hpp>
#include <mln/style/filter.hpp>
#include <mln/style/layers/symbol_layer_impl.hpp>
#include <mln/tile/geometry_tile_data.hpp>
#include <mln/tile/geometry_tile_worker.hpp>
#include <mln/tile/geometry_tile.hpp>
#include <mln/util/constants.hpp>
#include <mln/util/error_sink.hpp>
#include <mln/util/exception.hpp>
#include <mln/util/instrumentation.hpp>
#include <mln/util/logging.hpp>
#include <mln/util/stopwatch.hpp>
#include <mln/util/string.hpp>
#include <mln/util/thread_pool.hpp>

#include <optional>
#include <utility>

namespace mln {

using namespace style;

GeometryTileWorker::GeometryTileWorker(OptionalActorRef<GeometryTileWorker> self_,
                                       OptionalActorRef<GeometryTile> parent_,
                                       const TaggedScheduler& scheduler_,
                                       OverscaledTileID id_,
                                       std::string sourceID_,
                                       const std::atomic<bool>& obsolete_,
                                       const MapMode mode_,
                                       const float pixelRatio_,
                                       const bool showCollisionBoxes_,
                                       gfx::DynamicTextureAtlasPtr dynamicTextureAtlas_,
                                       std::shared_ptr<FontFaces> fontFaces_,
                                       bool captureRenderedFeatures_,
                                       RenderedFeatureProperties renderedFeatureProperties_,
                                       TileObserver* observer_)
    : self(std::move(self_)),
      parent(std::move(parent_)),
      scheduler(scheduler_),
      id(id_),
      sourceID(std::move(sourceID_)),
      obsolete(obsolete_),
      mode(mode_),
      pixelRatio(pixelRatio_),
      captureRenderedFeatures(captureRenderedFeatures_),
      renderedFeatureProperties(std::move(renderedFeatureProperties_)),
      showCollisionBoxes(showCollisionBoxes_),
      dynamicTextureAtlas(dynamicTextureAtlas_),
      fontFaces(fontFaces_),
      observer(observer_) {}

GeometryTileWorker::~GeometryTileWorker() {
    MLN_TRACE_FUNC();

    scheduler.runOnRenderThread([renderData_{std::move(renderData)}] {});
}

/*
   GeometryTileWorker is a state machine. This is its transition diagram.
   States are indicated by [state], lines are transitions triggered by
   messages, (parentheses) are actions taken on transition.

                         [Idle] <-------------------------.
                            |                             |
        set{Data,Layers}, symbolDependenciesChanged,      |
                    setShowCollisionBoxes                 |
                            |                             |
   (do parse and/or symbol layout; self-send "coalesced") |
                            v                             |
                      [Coalescing] --- coalesced ---------.
                         |   |
             .-----------.   .---------------------.
             |                                     |
   .--- set{Data,Layers}                setShowCollisionBoxes,
   |         |                         symbolDependenciesChanged --.
   |         |                                     |               |
   |         v                                     v               |
   .-- [NeedsParse] <-- set{Data,Layers} -- [NeedsSymbolLayout] ---.
             |                                     |
         coalesced                             coalesced
             |                                     |
             v                                     v
   (do parse or symbol layout; self-send "coalesced"; goto [coalescing])

   The idea is that in the [idle] state, parsing happens immediately in response
   to a "set" message, and symbol layout happens once all symbol dependencies
   are met. During this processing, multiple "set" messages might get queued in
   the mailbox. At the end of processing, we self-send "coalesced", read all the
   queued messages until we get to "coalesced", and then re-parse if there were
   one or more "set"s or return to the [idle] state if not.

   One important goal of the design is to prevent starvation. Under heavy load
   new requests for tiles should not prevent in progress request from
   completing. It is nevertheless possible to restart an in-progress request:

    - [Idle] setData -> parse()
        sends getGlyphs, hasPendingDependencies() is true
        enters [Coalescing], sends coalesced
    - [Coalescing] coalesced -> [Idle]
    - [Idle] setData -> new parse(), interrupts old parse()
        sends getGlyphs, hasPendingDependencies() is true
        enters [Coalescing], sends coalesced
    - [Coalescing] onGlyphsAvailable -> [NeedsSymbolLayout]
           hasPendingDependencies() may or may not be true
    - [NeedsSymbolLayout] coalesced -> finalizeLayout()
           Generates result depending on whether dependencies are met
           -> [Idle]

   In this situation, we are counting on the idea that even with rapid changes
   to the tile's data, the set of glyphs/images it requires will not keep
   growing without limit.

   Although parsing (which populates all non-symbol buckets and requests
   dependencies for symbol buckets) is internally separate from symbol layout,
   we only return results to the foreground when we have completed both steps.
   Because we _move_ the result buckets to the foreground, it is necessary to
   re-generate all buckets from scratch for `setShowCollisionBoxes`, even though
   it only affects symbol layers.

   The GL JS equivalent (in worker_tile.js and vector_tile_worker_source.js)
   is somewhat simpler because it relies on getGlyphs/getImages calls that
   transfer an entire set of glyphs/images on every tile load, while the native
   logic maintains a local state that can be incrementally updated. Because each
   tile load call becomes self-contained, the equivalent of the coalescing logic
   is handled by 'reloadTile' queueing a single extra 'reloadTile' callback to
   run after the next completed parse.
*/

void GeometryTileWorker::setData(std::unique_ptr<const GeometryTileData> data_,
                                 Immutable<std::set<std::string>> availableImages_,
                                 uint64_t correlationID_) {
    MLN_TRACE_FUNC();

    try {
        data = std::move(data_);
        correlationID = correlationID_;
        availableImages = std::move(availableImages_);

        switch (state) {
            case Idle:
                parse();
                coalesce();
                break;

            case Coalescing:
            case NeedsParse:
            case NeedsSymbolLayout:
                state = NeedsParse;
                break;
        }
    } catch (...) {
        parent.invoke(&GeometryTile::onError, std::current_exception(), correlationID);
    }
}

void GeometryTileWorker::setLayers(std::vector<Immutable<LayerProperties>> layers_,
                                   std::shared_ptr<const GlobalStateMap> globalState_,
                                   Immutable<std::set<std::string>> availableImages_,
                                   uint64_t correlationID_) {
    MLN_TRACE_FUNC();

    try {
        layers = std::move(layers_);
        globalState = std::move(globalState_);
        correlationID = correlationID_;
        availableImages = std::move(availableImages_);

        switch (state) {
            case Idle:
                parse();
                coalesce();
                break;

            case Coalescing:
            case NeedsSymbolLayout:
                state = NeedsParse;
                break;

            case NeedsParse:
                break;
        }
    } catch (...) {
        parent.invoke(&GeometryTile::onError, std::current_exception(), correlationID);
    }
}

void GeometryTileWorker::reset(uint64_t correlationID_) {
    layers = std::nullopt;
    data = std::nullopt;
    correlationID = correlationID_;

    switch (state) {
        case Idle:
        case NeedsParse:
            break;
        case Coalescing:
        case NeedsSymbolLayout:
            state = NeedsParse;
            break;
    }
}

void GeometryTileWorker::setShowCollisionBoxes(bool showCollisionBoxes_, uint64_t correlationID_) {
    MLN_TRACE_FUNC();

    try {
        showCollisionBoxes = showCollisionBoxes_;
        correlationID = correlationID_;

        switch (state) {
            case Idle:
                if (!hasPendingParseResult()) {
                    // Trigger parse if nothing is in flight, otherwise symbol
                    // layout will automatically pick up the change
                    parse();
                    coalesce();
                }
                break;

            case Coalescing:
                state = NeedsSymbolLayout;
                break;

            case NeedsSymbolLayout:
            case NeedsParse:
                break;
        }
    } catch (...) {
        parent.invoke(&GeometryTile::onError, std::current_exception(), correlationID);
    }
}

void GeometryTileWorker::symbolDependenciesChanged() {
    MLN_TRACE_FUNC();

    // `parse` finalizes once it has requested every dependency.
    if (parsing) {
        return;
    }

    try {
        switch (state) {
            case Idle:
                if (!layouts.empty()) {
                    // Layouts are created only by parsing and the parse result can only be
                    // cleared by performLayout, which also clears the layouts.
                    assert(hasPendingParseResult());
                    finalizeLayout();
                    coalesce();
                }
                break;

            case Coalescing:
                if (!layouts.empty()) {
                    state = NeedsSymbolLayout;
                }
                break;

            case NeedsSymbolLayout:
            case NeedsParse:
                break;
        }
    } catch (...) {
        parent.invoke(&GeometryTile::onError, std::current_exception(), correlationID);
    }
}

void GeometryTileWorker::coalesced() {
    MLN_TRACE_FUNC();

    try {
        switch (state) {
            case Idle:
                assert(false);
                break;

            case Coalescing:
                state = Idle;
                break;

            case NeedsParse:
                parse();
                coalesce();
                break;

            case NeedsSymbolLayout:
                // We may have entered NeedsSymbolLayout while coalescing
                // after a performLayout. In that case, we need to
                // start over with parsing in order to do another layout.
                hasPendingParseResult() ? finalizeLayout() : parse();
                coalesce();
                break;
        }
    } catch (...) {
        parent.invoke(&GeometryTile::onError, std::current_exception(), correlationID);
    }
}

void GeometryTileWorker::coalesce() {
    MLN_TRACE_FUNC();

    state = Coalescing;
    self.invoke(&GeometryTileWorker::coalesced);
}

void GeometryTileWorker::onGlyphsAvailable(GlyphMap newGlyphMap, HBShapeResults results) {
    MLN_TRACE_FUNC();

    for (auto& newFontGlyphs : newGlyphMap) {
        FontStackHash fontStack = newFontGlyphs.first;
        Glyphs& newGlyphs = newFontGlyphs.second;

        Glyphs& glyphs = glyphMap[fontStack];
        for (auto& pendingGlyphDependency : pendingGlyphDependencies.glyphs) {
            // Linear lookup here to handle reverse of FontStackHash -> FontStack,
            // since dependencies need the full font stack name to make a request
            // There should not be many fontstacks to look through
            if (FontStackHasher()(pendingGlyphDependency.first) == fontStack) {
                GlyphIDs& pendingGlyphIDs = pendingGlyphDependency.second;
                for (auto& newGlyph : newGlyphs) {
                    const GlyphID& glyphID = newGlyph.first;
                    std::optional<Immutable<Glyph>>& glyph = newGlyph.second;

                    if (pendingGlyphIDs.erase(glyphID)) {
                        if (glyphID.complex.code != 0 || glyphID.complex.type == GlyphIDType::FontPBF) {
                            glyphs.emplace(glyphID, std::move(glyph));
                        }
                    }
                }
            }
        }
    }

    if (!results.empty()) {
        pendingGlyphDependencies.shapes.clear();

        for (auto& newFontGlyphs : newGlyphMap) {
            FontStackHash fontStack = newFontGlyphs.first;
            Glyphs& newGlyphs = newFontGlyphs.second;

            Glyphs& glyphs = glyphMap[fontStack];
            for (auto& newGlyph : newGlyphs) {
                const GlyphID& glyphID = newGlyph.first;
                std::optional<Immutable<Glyph>>& glyph = newGlyph.second;

                if (glyphID.complex.code != 0 || glyphID.complex.type == GlyphIDType::FontPBF)
                    glyphs.emplace(glyphID, std::move(glyph));
            }
        }

        for (auto& layout : layouts) {
            if (layout && layout->needFinalizeSymbols()) {
                layout->finalizeSymbols(results);
            }
        }
    }

    symbolDependenciesChanged();
}

void GeometryTileWorker::onImagesAvailable(ImageMap newIconMap,
                                           ImageMap newPatternMap,
                                           ImageVersionMap newVersionMap,
                                           uint64_t imageCorrelationID_) {
    MLN_TRACE_FUNC();

    if (imageCorrelationID != imageCorrelationID_) {
        return; // Ignore outdated image request replies.
    }
    iconMap = std::move(newIconMap);
    patternMap = std::move(newPatternMap);
    versionMap = std::move(newVersionMap);
    pendingImageDependencies.clear();
    symbolDependenciesChanged();
}

// A glyph range that failed to load when this tile was laid out has loaded since.
void GeometryTileWorker::onLateGlyphsAvailable(uint64_t correlationID_) {
    MLN_TRACE_FUNC();

    try {
        // The glyphs the tile was answered without are forgotten, so that the parse asks for them again.
        for (auto& fontGlyphs : glyphMap) {
            std::erase_if(fontGlyphs.second, [](const auto& glyph) { return !glyph.second; });
        }
        correlationID = correlationID_;

        switch (state) {
            case Idle:
                parse();
                coalesce();
                break;

            case Coalescing:
            case NeedsSymbolLayout:
                state = NeedsParse;
                break;

            case NeedsParse:
                break;
        }
    } catch (...) {
        parent.invoke(&GeometryTile::onError, std::current_exception(), correlationID);
    }
}

void GeometryTileWorker::onLayoutResourcesAvailable(LayoutResourceMap resources) {
    MLN_TRACE_FUNC();

    for (auto& [url, resource] : resources) {
        // A reply for a URL that the current layouts no longer need is dropped.
        if (pendingResourceDependencies.erase(url) != 0) resourceMap.insert_or_assign(url, std::move(resource));
    }
    symbolDependenciesChanged();
}

void GeometryTileWorker::requestNewGlyphs(const GlyphDependencies& glyphDependencies) {
    MLN_TRACE_FUNC();

    for (auto& fontDependencies : glyphDependencies.glyphs) {
        auto fontGlyphs = glyphMap.find(FontStackHasher()(fontDependencies.first));
        for (auto glyphID : fontDependencies.second) {
            if (fontGlyphs == glyphMap.end() || !fontGlyphs->second.contains(glyphID)) {
                pendingGlyphDependencies.glyphs[fontDependencies.first].insert(glyphID);
            }
        }
    }
    for (auto& fontDependencies : glyphDependencies.shapes) {
        auto& fontStack = fontDependencies.first;
        for (const auto& typeDependencies : fontDependencies.second) {
            auto& type = typeDependencies.first;
            auto& strs = typeDependencies.second;
            for (auto& str : strs) {
                pendingGlyphDependencies.shapes[fontStack][type].insert(str);
            }
        }
    }
    if (!pendingGlyphDependencies.glyphs.empty()) {
        parent.invoke(&GeometryTile::getGlyphs, pendingGlyphDependencies);
    }
}

void GeometryTileWorker::requestNewImages(const ImageDependencies& imageDependencies) {
    MLN_TRACE_FUNC();

    pendingImageDependencies = imageDependencies;

    if (!pendingImageDependencies.empty()) {
        parent.invoke(&GeometryTile::getImages, std::make_pair(pendingImageDependencies, ++imageCorrelationID));
    }
}

void GeometryTileWorker::requestNewResources(const LayoutResourceDependencies& resourceDependencies) {
    MLN_TRACE_FUNC();

    // Keep only what the current layouts use, so that a resource no tile needs any more can be released. A failed load
    // is dropped too, so that it is asked for again below.
    std::erase_if(resourceMap, [&](const auto& entry) {
        return !resourceDependencies.contains(entry.first) || isMissingLayoutResource(entry.second);
    });
    std::erase_if(pendingResourceDependencies, [&](const auto& url) { return !resourceDependencies.contains(url); });

    LayoutResourceDependencies missing;
    for (const auto& url : resourceDependencies) {
        if (!resourceMap.contains(url) && pendingResourceDependencies.insert(url).second) missing.insert(url);
    }
    if (!missing.empty()) {
        parent.invoke(&GeometryTile::getLayoutResources, std::move(missing));
    }
}

void GeometryTileWorker::setObserver(TileObserver* observer_) {
    observer = observer_;
}

void GeometryTileWorker::parse() {
    MLN_TRACE_FUNC();

    if (!data || !layers) {
        return;
    }

    // The layouts created below check the symbols they build; report through the tile's observer,
    // called on this worker thread.
    const ErrorScope errorScope{observer};

    MBGL_TIMING_START(watch)

    std::unordered_map<std::string, std::unique_ptr<SymbolLayout>> symbolLayoutMap;

    renderData.clear();
    layouts.clear();

    featureIndex = std::make_unique<FeatureIndex>(*data ? (*data)->clone() : nullptr);

    // Avoid small reallocations for populated cells.
    // If we had a total feature count, this could be based on that and the cell count.
    constexpr auto estimatedElementsPerCell = 8;
    featureIndex->reserve(estimatedElementsPerCell);

    GlyphDependencies glyphDependencies;
    ImageDependencies imageDependencies;
    LayoutResourceDependencies resourceDependencies;

    // Create render layers and group by layout
    GroupMap groupMap = groupLayers(*layers);

    for (auto& pair : groupMap) {
        const auto& group = pair.second;
        if (obsolete) {
            return;
        }

        if (!*data) {
            continue; // Tile has no data.
        }

        const style::Layer::Impl& leaderImpl = *group.at(0)->baseImpl;
        BucketParameters parameters{.tileID = id,
                                    .mode = mode,
                                    .pixelRatio = pixelRatio,
                                    .layerType = leaderImpl.getTypeInfo(),
                                    .globalState = globalState,
                                    .retainFeaturesById = captureRenderedFeatures,
                                    .renderedFeatureProperties = renderedFeatureProperties};

        auto geometryLayer = (*data)->getLayer(leaderImpl.sourceLayer);
        if (!geometryLayer) {
            continue;
        }

        std::vector<std::string> layerIDs;
        layerIDs.reserve(group.size());
        for (const auto& layer : group) {
            layerIDs.push_back(layer->baseImpl->id);
        }

        featureIndex->setBucketLayerIDs(leaderImpl.id, layerIDs);

        // Symbol layers and layers that support pattern properties have an
        // extra step at layout time to figure out what images/glyphs are needed
        // to render the layer. They use the intermediate Layout data structure
        // to accomplish this, and either immediately create a bucket if no
        // images/glyphs are used, or the Layout is stored until the
        // images/glyphs are available to add the features to the buckets.
        if (leaderImpl.getTypeInfo()->layout == LayerTypeInfo::Layout::Required) {
            std::unique_ptr<Layout> layout = LayerManager::get()->createLayout(
                {.bucketParameters = parameters,
                 .fontFaces = fontFaces,
                 .glyphDependencies = glyphDependencies,
                 .imageDependencies = imageDependencies,
                 .availableImages = *availableImages,
                 .resourceDependencies = resourceDependencies},
                std::move(geometryLayer),
                group);
            if (layout->hasDependencies()) {
                layouts.push_back(std::move(layout));
            } else {
                layout->createBucket({}, featureIndex, renderData, firstLoad, showCollisionBoxes, id.canonical);
            }
        } else {
            const Filter& filter = leaderImpl.filter;
            const std::string& sourceLayerID = leaderImpl.sourceLayer;
            std::shared_ptr<Bucket> bucket = LayerManager::get()->createBucket(parameters, group);

            bucket->setRetainFeaturesById(captureRenderedFeatures);
            bucket->setRenderedFeatureProperties(renderedFeatureProperties);
            bucket->reserveFeatures(geometryLayer->featureCount());

            for (std::size_t i = 0; !obsolete && i < geometryLayer->featureCount(); i++) {
                auto feature = geometryLayer->getFeature(i);

                const auto effectiveZ = static_cast<float>(id.overscaledZ);
                if (!filter(expression::EvaluationContext(effectiveZ, feature.get())
                                .withCanonicalTileID(&id.canonical)
                                .withGlobalState(globalState.get()))) {
                    continue;
                }

                const GeometryCollection& geometries = feature->getGeometries();
                bucket->addFeature(*feature, geometries, {}, PatternLayerMap(), i, id.canonical);
                featureIndex->insert(geometries, i, sourceLayerID, leaderImpl.id);
            }

            if (!bucket->hasData()) {
                continue;
            }

            for (const auto& layer : group) {
                renderData.emplace(layer->baseImpl->id, LayerRenderData{.bucket = bucket, .layerProperties = layer});
            }
        }
    }

    parsing = true;
    requestNewGlyphs(glyphDependencies);
    requestNewImages(imageDependencies);
    requestNewResources(resourceDependencies);
    parsing = false;

    MBGL_TIMING_FINISH(watch,
                       " Action: " << "Parsing,"
                                   << " SourceID: " << sourceID.c_str()
                                   << " Canonical: " << static_cast<int>(id.canonical.z) << "/" << id.canonical.x << "/"
                                   << id.canonical.y << " Time");
    finalizeLayout();
}

bool GeometryTileWorker::hasPendingDependencies() const {
    for (auto& glyphDependency : pendingGlyphDependencies.glyphs) {
        if (!glyphDependency.second.empty()) {
            return true;
        }
    }
    if (!pendingResourceDependencies.empty()) {
        return true;
    }
    return !pendingImageDependencies.empty();
}

bool GeometryTileWorker::hasPendingParseResult() const {
    return bool(featureIndex);
}

void GeometryTileWorker::finalizeLayout() {
    MLN_TRACE_FUNC();

    if (!data || !layers || !hasPendingParseResult() || hasPendingDependencies()) {
        return;
    }

    // The layouts check the symbols they build below; report through the tile's observer,
    // called on this worker thread.
    const ErrorScope errorScope{observer};

    MBGL_TIMING_START(watch);
    gfx::ImageAtlas imageAtlas;
    gfx::GlyphAtlas glyphAtlas;
    if (dynamicTextureAtlas) {
        imageAtlas = dynamicTextureAtlas->uploadIconsAndPatterns(iconMap, patternMap, versionMap);
    }
    if (!layouts.empty()) {
        if (dynamicTextureAtlas) {
            glyphAtlas = dynamicTextureAtlas->uploadGlyphs(glyphMap);
        }

        for (auto& layout : layouts) {
            if (obsolete) {
                dynamicTextureAtlas->removeTextures(glyphAtlas.textureHandles, glyphAtlas.dynamicTexture);
                dynamicTextureAtlas->removeTextures(imageAtlas.textureHandles, imageAtlas.dynamicTexture);
                return;
            }

            layout->prepareSymbols(glyphMap, glyphAtlas.glyphPositions, iconMap, imageAtlas.iconPositions);
            layout->prepareResources(resourceMap);

            if (!layout->hasSymbolInstances()) {
                continue;
            }

            // layout adds the bucket to buckets
            layout->createBucket(
                imageAtlas.patternPositions, featureIndex, renderData, firstLoad, showCollisionBoxes, id.canonical);
        }
    }

    layouts.clear();

    firstLoad = false;

    MBGL_TIMING_FINISH(watch,
                       " Action: " << "SymbolLayout,"
                                   << " SourceID: " << sourceID.c_str()
                                   << " Canonical: " << static_cast<int>(id.canonical.z) << "/" << id.canonical.x << "/"
                                   << id.canonical.y << " Time");

    auto layoutResult = std::make_shared<GeometryTile::LayoutResult>(std::move(renderData),
                                                                     std::move(featureIndex),
                                                                     std::move(glyphAtlas),
                                                                     std::move(imageAtlas),
                                                                     dynamicTextureAtlas);
    parent.invoke(&GeometryTile::onLayout, std::move(layoutResult), correlationID);
}

} // namespace mln
