#include <mln/renderer/layers/plugin_layer_tweaker.hpp>

#include <mln/gfx/context.hpp>
#include <mln/gfx/drawable.hpp>
#include <mln/math/angles.hpp>
#include <mln/plugin/plugin_drawable_data.hpp>
#include <mln/renderer/layer_group.hpp>
#include <mln/renderer/paint_parameters.hpp>
#include <mln/renderer/buckets/fill_extrusion_bucket.hpp>
#include <mln/renderer/buckets/plugin_bucket.hpp>
#include <mln/renderer/render_tile.hpp>
#include <mln/style/layers/plugin_style_layer.hpp>
#include <mln/style/plugin_property.hpp>
#include <mln/style/types.hpp>
#include <mln/util/convert.hpp>
#include <mln/util/geo.hpp>
#include <mln/util/logging.hpp>
#include <mln/util/projection.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <iterator>
#include <limits>

namespace mln {

void PluginLayerTweaker::execute(LayerGroupBase& layerGroup, const PaintParameters& parameters) {
    if (layerGroup.empty()) return;

    const auto& rendering = static_cast<const style::PluginStyleLayerProperties&>(*evaluatedProperties).rendering;
    const auto drawableCount = layerGroup.getDrawableCount();
    if (drawableCount > std::numeric_limits<uint32_t>::max()) return;
    for (auto& [key, uniform] : sharedUniforms) {
        uniform.drawables.clear();
        uniform.failed = false;
    }
    // The values of the frame; each drawable adds its tile's.
    mln_plugin_uniform_context_v1 frameContext{};
    frameContext.struct_size = sizeof(frameContext);
    frameContext.bearing = parameters.state.getBearing();
    frameContext.camera_to_center_distance = parameters.state.getCameraToCenterDistance();
    frameContext.pixel_ratio = parameters.pixelRatio;
    frameContext.zoom = parameters.state.getZoom();
    // About the scale Camera::getWorldToCamera applies to z, which the projection reads as meters. That one is taken
    // at the camera's latitude rather than the center's, so they differ slightly when the camera is pitched.
    const auto metersPerPixel = Projection::getMetersPerPixelAtLatitude(parameters.state.getLatLng().latitude(),
                                                                        parameters.state.getZoom());
    frameContext.pixels_per_meter = metersPerPixel > 0 ? static_cast<float>(1.0 / metersPerPixel) : 0.0f;
    const auto& crossfade = static_cast<const style::PluginStyleLayerProperties&>(*evaluatedProperties).crossfade;
    frameContext.crossfade_from_scale = crossfade.fromScale;
    frameContext.crossfade_to_scale = crossfade.toScale;
    frameContext.crossfade_t = crossfade.t;
    const auto lightColor = FillExtrusionBucket::lightColor(parameters.evaluatedLight);
    std::copy(lightColor.begin(), lightColor.end(), frameContext.light_color);
    frameContext.light_intensity = FillExtrusionBucket::lightIntensity(parameters.evaluatedLight);
    const auto lightDirection = FillExtrusionBucket::lightPosition(parameters.evaluatedLight, parameters.state);
    std::copy(lightDirection.begin(), lightDirection.end(), frameContext.light_direction);
    frameContext.pixels_to_gl_units[0] = parameters.pixelsToGLUnits[0];
    frameContext.pixels_to_gl_units[1] = parameters.pixelsToGLUnits[1];
    const auto viewportSize = parameters.state.getSize();
    frameContext.viewport_width = viewportSize.width;
    frameContext.viewport_height = viewportSize.height;
    frameContext.pixels_to_sphere_radians = globeExtrudeScale(
        UnwrappedTileID(0, 0, 0),
        static_cast<float>(parameters.state.getZoom()),
        parameters.state.getProjection().circleRadiusCorrection(parameters.state));

    uint32_t drawableIndex = 0;
    {
        visitLayerGroupDrawables(layerGroup, [&](gfx::Drawable& drawable) {
            if (!drawable.getData() || !checkTweakDrawable(drawable)) return;
            auto& data = static_cast<plugin::DrawableData&>(*drawable.getData());
            drawable.setEnabled((rendering.enabled_passes & (uint32_t{1} << data.passIndex)) != 0);
            if (!drawable.getEnabled()) return;
            const auto* shader = [&]() -> const plugin::ShaderDefinition* {
                const auto it = std::find_if(registration->shaders.begin(),
                                             registration->shaders.end(),
                                             [&](const auto& candidate) { return candidate.id == data.shaderID; });
                return it == registration->shaders.end() ? nullptr : &*it;
            }();
            if (!shader) return;
            const auto index = drawableIndex++;
            drawable.setUBOIndex(index);

            const bool hasTile = drawable.getTileID().has_value();
            const std::optional<UnwrappedTileID> tileID =
                hasTile ? std::optional<UnwrappedTileID>{drawable.getTileID()->toUnwrapped()} : std::nullopt;
            ProjectionData projection{.mainMatrix = matrix::identity4(),
                                      .projectionTransition = parameters.state.getProjectionTransition(),
                                      .fallbackMatrix = matrix::identity4()};
            if (hasTile) {
                projection = getProjectionData(*tileID,
                                               parameters,
                                               {rendering.translation.x, rendering.translation.y},
                                               rendering.translation_anchor_viewport
                                                   ? style::TranslateAnchorType::Viewport
                                                   : style::TranslateAnchorType::Map,
                                               registration->enableNearClippedMatrix,
                                               false,
                                               drawable,
                                               !registration->enableNearClippedMatrix);
            }
            auto callbackContext = frameContext;
            if (tileID) {
                callbackContext.tile_x = tileID->canonical.x;
                callbackContext.tile_y = tileID->canonical.y;
                callbackContext.tile_z = tileID->canonical.z;
                callbackContext.tile_wrap = tileID->wrap;
            }
            if (const auto& texture = drawable.getTexture(0)) {
                callbackContext.pattern_texture_size[0] = texture->getSize().width;
                callbackContext.pattern_texture_size[1] = texture->getSize().height;
            }
            const auto tileMatrixFloats = util::cast<float>(projection.fallbackMatrix);
            std::copy(tileMatrixFloats.begin(), tileMatrixFloats.end(), callbackContext.tile_matrix);
            callbackContext.projection_transition = static_cast<float>(projection.projectionTransition);
            const auto tileMercatorCoords = util::cast<float>(projection.tileMercatorCoords);
            std::copy(tileMercatorCoords.begin(), tileMercatorCoords.end(), callbackContext.tile_mercator_coords);
            const auto projectionMatrix = util::cast<float>(projection.mainMatrix);
            std::copy(projectionMatrix.begin(), projectionMatrix.end(), callbackContext.projection_matrix);
            const auto clippingPlane = util::cast<float>(projection.clippingPlane);
            std::copy(clippingPlane.begin(), clippingPlane.end(), callbackContext.clipping_plane);
            callbackContext.pixels_to_tile_units = hasTile ? tileID->pixelsToTileUnits(
                                                                 1.0f, static_cast<float>(parameters.state.getZoom()))
                                                           : 0.0f;

            for (const auto& uniform : shader->uniformBlocks) {
                if (!registration->updateUniformBlock) continue;
                const bool layerScope = uniform.scope == MLN_PLUGIN_UNIFORM_LAYER;
                bool arrayScope = false;
#if MLN_RENDER_BACKEND_METAL
                arrayScope = uniform.scope == MLN_PLUGIN_UNIFORM_DRAWABLE_ARRAY;
#endif
                SharedUniform* shared = nullptr;
                plugin::DrawableData::UniformData* individual = nullptr;
                uint8_t* output = nullptr;
                auto context = callbackContext;
                if (layerScope || arrayScope) {
                    shared = &sharedUniforms[{shader->id, uniform.id}];
                    const bool first = shared->drawables.empty();
                    shared->drawables.push_back(&drawable);
                    shared->bindingID = uniform.bindingID;
                    if (layerScope && !first) continue;
                    if (first) {
                        const auto count = arrayScope ? drawableCount : 1;
                        if (count > shared->scratch.max_size() / uniform.byteSize) {
                            shared->failed = true;
                            continue;
                        }
                        shared->scratch.assign(count * uniform.byteSize, 0);
                    }
                    if (shared->failed) continue;
                    output = shared->scratch.data() + (arrayScope ? std::size_t(index) * uniform.byteSize : 0);
                    if (layerScope) {
                        const auto identity = util::cast<float>(matrix::identity4());
                        std::copy(identity.begin(), identity.end(), context.tile_matrix);
                        std::copy(identity.begin(), identity.end(), context.projection_matrix);
                        std::fill(
                            std::begin(context.tile_mercator_coords), std::end(context.tile_mercator_coords), 0.0f);
                        context.pixels_to_tile_units = 0;
                    }
                } else {
                    individual = &data.uniforms[uniform.id];
                    individual->scratch.assign(uniform.byteSize, 0);
                    output = individual->scratch.data();
                }
                const auto status = registration->updateUniformBlock(&context, uniform.id, output, uniform.byteSize);
                if (status != MLN_PLUGIN_STATUS_OK) {
                    Log::Error(Event::General,
                               "Plugin '" + registration->pluginID + "' failed to update uniform " +
                                   std::to_string(uniform.id) + " (status " + std::to_string(static_cast<int>(status)) +
                                   ")");
                    if (shared) shared->failed = true;
                    drawable.setEnabled(false);
                    continue;
                }
                if (const auto* baseBinders = drawable.getBinders()) {
                    const auto* binders = static_cast<const PluginPaintPropertyBinders*>(baseBinders);
                    binders->writeUniforms(
                        static_cast<float>(parameters.state.getZoom()), uniform.id, output, uniform.byteSize);
                }
                // Callbacks still execute on every frame, including stateful
                // callbacks. Only identical GPU uploads can be elided safely.
                if (individual) {
                    auto& buffers = drawable.mutableUniformBuffers();
                    if (!buffers.get(uniform.bindingID) || individual->scratch != individual->uploaded) {
                        buffers.createOrUpdate(uniform.bindingID, output, uniform.byteSize, parameters.context);
                        individual->uploaded = individual->scratch;
                    }
                }
            }
        });
        for (auto& [key, uniform] : sharedUniforms) {
            if (!uniform.drawables.empty() && !uniform.failed) {
                const auto& bytes = uniform.scratch;
                if (!uniform.buffer || uniform.buffer->getSize() != bytes.size()) {
                    uniform.buffer = parameters.context.createUniformBuffer(bytes.data(), bytes.size());
                    uniform.uploaded = bytes;
                } else if (bytes != uniform.uploaded) {
                    uniform.buffer->update(bytes.data(), bytes.size());
                    uniform.uploaded = bytes;
                }
                // Keep shader-local binding slots local to each drawable. The
                // backend deduplicates binding the shared resource, even when
                // different shader variants are interleaved in a layer group.
                for (auto* drawable : uniform.drawables) {
                    auto& buffers = drawable->mutableUniformBuffers();
                    if (buffers.get(uniform.bindingID) != uniform.buffer) {
                        buffers.set(uniform.bindingID, uniform.buffer);
                    }
                }
            } else if (uniform.failed) {
                // Never draw with an incomplete array or an old, smaller one
                // after tile churn. Retry callbacks on the next frame.
                for (auto* drawable : uniform.drawables) drawable->setEnabled(false);
            }
            uniform.drawables.clear();
        }
        propertiesUpdated = false;
        return;
    }
}

} // namespace mln
