#include <mln/renderer/layers/layer_composite_tweaker.hpp>

#include <mln/gfx/context.hpp>
#include <mln/renderer/layer_group.hpp>
#include <mln/renderer/paint_parameters.hpp>
#include <mln/shaders/layer_composite_ubo.hpp>
#include <mln/shaders/shader_defines.hpp>
#include <mln/util/convert.hpp>
#include <mln/util/mat4.hpp>

namespace mln {

using namespace shaders;

void LayerCompositeTweaker::execute(LayerGroupBase& layerGroup, const PaintParameters& parameters) {
    if (layerGroup.empty()) {
        return;
    }

#ifndef NDEBUG
    const auto label = layerGroup.getName() + "-update-uniforms";
    const auto debugGroup = parameters.encoder->createDebugGroup(label.c_str());
#endif

    mat4 matrix;
    const auto& size = parameters.renderableSize;
    matrix::ortho(matrix, 0, size.width, size.height, 0, -1, 1);

    const LayerCompositePropsUBO propsUBO = {
        .matrix = util::cast<float>(matrix), .opacity = opacity, .pad1 = 0, .pad2 = 0, .pad3 = 0};
    layerGroup.mutableUniformBuffers().createOrUpdate(idLayerCompositePropsUBO, &propsUBO, parameters.context);
}

} // namespace mln
