#include <mln/shaders/vulkan/layer_composite.hpp>
#include <mln/shaders/shader_defines.hpp>

namespace mln {
namespace shaders {

using LayerCompositeShaderSource = ShaderSource<BuiltIn::LayerCompositeShader, gfx::Backend::Type::Vulkan>;

const std::array<AttributeInfo, 1> LayerCompositeShaderSource::attributes = {
    AttributeInfo{0, gfx::AttributeDataType::Short2, idLayerCompositePosVertexAttribute},
};
const std::array<TextureInfo, 1> LayerCompositeShaderSource::textures = {
    TextureInfo{0, idLayerCompositeImageTexture},
};

} // namespace shaders
} // namespace mln
