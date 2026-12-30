#include <mln/gl/vertex_array.hpp>
#include <mln/gl/index_buffer_resource.hpp>
#include <mln/gl/context.hpp>

namespace mln {
namespace gl {

void VertexArray::bind(Context& context, const gfx::IndexBuffer& indexBuffer, const AttributeBindingArray& bindings) {
    const bool useVao = context.supportsVertexArrays();
    if (useVao) {
        context.bindVertexArray = state->vertexArray;
    }
    state->indexBuffer = indexBuffer.getResource<gl::IndexBufferResource>().buffer;

    state->bindings.reserve(bindings.size());

    // NOLINTNEXTLINE(bugprone-too-small-loop-variable)
    for (AttributeLocation location = 0; location < bindings.size(); ++location) {
        if (state->bindings.size() <= location) {
            AttributeLocation loc = location;
            state->bindings.emplace_back(context, std::move(loc));
        }
        if (!useVao && bindings[location]) {
            state->bindings[location].setDirty();
        }
        state->bindings[location] = bindings[location];
    }

    if (!useVao) {
        // NOLINTNEXTLINE(bugprone-too-small-loop-variable)
        for (AttributeLocation location = static_cast<AttributeLocation>(bindings.size());
             location < state->bindings.size();
             ++location) {
            state->bindings[location] = std::nullopt;
        }
    }
}

} // namespace gl
} // namespace mln
