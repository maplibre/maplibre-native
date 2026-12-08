#include "gltf_layer.hpp"

#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Weverything"
#endif
#include <tinygltf/tiny_gltf_v3.h>
#if defined(__clang__)
#pragma clang diagnostic pop
#endif

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <limits>
#include <memory>
#include <new>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "gltf_shader_metal.hpp"

#ifndef MLN_GLTF_PLUGIN_VERSION
#define MLN_GLTF_PLUGIN_VERSION "0.1.0-local"
#endif

namespace {

constexpr uint32_t vertexStream = 0;
constexpr uint64_t modelDrawable = 1;
// Bounds the recursion of an absurdly deep node graph in an untrusted asset.
constexpr int maxNodeDepth = 64;
// What one parsed model may hold. A mesh is copied once for every node that names it, so without a bound a few
// hundred bytes of JSON could name one mesh from enough nodes to exhaust memory.
constexpr size_t maxModelVertices = size_t{1} << 18;
constexpr size_t maxModelIndices = size_t{1} << 21;
// What one tile may hold. The mesh is copied for every point, so a large model on many points stops at this bound:
// the points past it are not drawn.
constexpr size_t maxTileVertices = size_t{1} << 20;
constexpr size_t maxTileIndices = size_t{1} << 22;

constexpr mln_plugin_string str(const char* value, size_t size) {
    return {value, size};
}

template <size_t N>
constexpr mln_plugin_string str(const char (&value)[N]) {
    return str(value, N - 1);
}

struct Matrix {
    double value[16]{};
};
struct ModelVertex {
    float position[3];
    float normal[3];
    float color[4];
    // The color in the model's first KHR_materials_variants variant, which `model-variant` blends towards.
    float variantColor[4];
    // How far `model-tint` recolors the vertex and how far towards white that tint is lightened, from its
    // material's `extras.tint` and `extras.tintLighten`.
    float tint[2];
};
struct Model {
    std::vector<ModelVertex> vertices;
    std::vector<uint32_t> indices;
};

// `position` is only the anchor in tile units. The model-space `model` offset is combined with it in the
// vertex shader, so heading, size and opacity are evaluated every frame instead of when the tile is laid
// out.
struct Vertex {
    int16_t position[2];
    float model[3];
    float normal[3];
    float color[4];
    float variantColor[4];
    float tint[2];
};
static_assert(offsetof(Vertex, model) == 4 && offsetof(Vertex, normal) == 16 && offsetof(Vertex, color) == 28 &&
              offsetof(Vertex, variantColor) == 44 && offsetof(Vertex, tint) == 60);
static_assert(sizeof(Vertex) == 68);

struct Layout {
    uint32_t extent = 8192;
    std::vector<Vertex> vertices;
    std::vector<uint16_t> indices;
    std::vector<mln_plugin_segment_v1> segments;
    std::vector<mln_plugin_feature_vertex_range_v1> featureRanges;
    std::array<mln_plugin_vertex_stream_v1, 1> streams{};
    std::array<mln_plugin_attribute_binding_v1, 6> attributes{};
    std::array<mln_plugin_drawable_descriptor_v1, 1> drawables{};
};

Matrix identity() {
    Matrix result{};
    result.value[0] = result.value[5] = result.value[10] = result.value[15] = 1.0;
    return result;
}

Matrix multiply(const Matrix& a, const Matrix& b) {
    Matrix result{};
    for (int column = 0; column < 4; ++column) {
        for (int row = 0; row < 4; ++row) {
            for (int k = 0; k < 4; ++k) {
                result.value[column * 4 + row] += a.value[k * 4 + row] * b.value[column * 4 + k];
            }
        }
    }
    return result;
}

Matrix nodeMatrix(const tg3_node& node) {
    if (node.has_matrix) {
        Matrix result{};
        std::copy(std::begin(node.matrix), std::end(node.matrix), result.value);
        return result;
    }
    // The parser fills in the identity for whatever the node leaves out.
    Matrix translation = identity();
    translation.value[12] = node.translation[0];
    translation.value[13] = node.translation[1];
    translation.value[14] = node.translation[2];
    Matrix rotation = identity();
    {
        const double x = node.rotation[0], y = node.rotation[1], z = node.rotation[2], w = node.rotation[3];
        rotation.value[0] = 1.0 - 2.0 * (y * y + z * z);
        rotation.value[1] = 2.0 * (x * y + z * w);
        rotation.value[2] = 2.0 * (x * z - y * w);
        rotation.value[4] = 2.0 * (x * y - z * w);
        rotation.value[5] = 1.0 - 2.0 * (x * x + z * z);
        rotation.value[6] = 2.0 * (y * z + x * w);
        rotation.value[8] = 2.0 * (x * z + y * w);
        rotation.value[9] = 2.0 * (y * z - x * w);
        rotation.value[10] = 1.0 - 2.0 * (x * x + y * y);
    }
    Matrix scale = identity();
    scale.value[0] = node.scale[0];
    scale.value[5] = node.scale[1];
    scale.value[10] = node.scale[2];
    return multiply(translation, multiply(rotation, scale));
}

double component(const tg3_model& model, const tg3_accessor& accessor, size_t element, size_t componentIndex) {
    if (accessor.buffer_view < 0 || static_cast<uint32_t>(accessor.buffer_view) >= model.buffer_views_count) return 0.0;
    const auto& view = model.buffer_views[accessor.buffer_view];
    if (view.buffer < 0 || static_cast<uint32_t>(view.buffer) >= model.buffers_count) return 0.0;
    const auto& buffer = model.buffers[view.buffer];
    const int32_t componentBytes = tg3_component_size(accessor.component_type);
    const int32_t byteStride = tg3_accessor_byte_stride(&accessor, &view);
    if (componentBytes <= 0 || byteStride <= 0) return 0.0;
    const auto componentSize = static_cast<size_t>(componentBytes);
    const size_t offset = view.byte_offset + accessor.byte_offset + element * static_cast<size_t>(byteStride) +
                          componentIndex * componentSize;
    if (offset + componentSize > buffer.data.count) return 0.0;
    const uint8_t* data = buffer.data.data + offset;
    switch (accessor.component_type) {
        case TG3_COMPONENT_TYPE_FLOAT: {
            float value;
            std::memcpy(&value, data, sizeof(value));
            return value;
        }
        case TG3_COMPONENT_TYPE_DOUBLE: {
            double value;
            std::memcpy(&value, data, sizeof(value));
            return value;
        }
        case TG3_COMPONENT_TYPE_UNSIGNED_BYTE:
            return *data;
        case TG3_COMPONENT_TYPE_BYTE:
            return *reinterpret_cast<const int8_t*>(data);
        case TG3_COMPONENT_TYPE_UNSIGNED_SHORT: {
            uint16_t value;
            std::memcpy(&value, data, sizeof(value));
            return value;
        }
        case TG3_COMPONENT_TYPE_SHORT: {
            int16_t value;
            std::memcpy(&value, data, sizeof(value));
            return value;
        }
        case TG3_COMPONENT_TYPE_UNSIGNED_INT: {
            uint32_t value;
            std::memcpy(&value, data, sizeof(value));
            return value;
        }
        default:
            return 0.0;
    }
}

// A vertex attribute component. A normalized integer maps onto [0, 1], or [-1, 1] when signed, as the glTF spec
// defines; KHR_mesh_quantization stores positions and normals that way. Indices are never normalized, so they
// read through `component`.
double attributeComponent(const tg3_model& model, const tg3_accessor& accessor, size_t element, size_t componentIndex) {
    const double value = component(model, accessor, element, componentIndex);
    if (!accessor.normalized) return value;
    switch (accessor.component_type) {
        case TG3_COMPONENT_TYPE_BYTE:
            return std::max(value / 127.0, -1.0);
        case TG3_COMPONENT_TYPE_UNSIGNED_BYTE:
            return value / 255.0;
        case TG3_COMPONENT_TYPE_SHORT:
            return std::max(value / 32767.0, -1.0);
        case TG3_COMPONENT_TYPE_UNSIGNED_SHORT:
            return value / 65535.0;
        default:
            return value;
    }
}

void transformPoint(const Matrix& matrix, const double input[3], float output[3]) {
    for (int row = 0; row < 3; ++row) {
        output[row] = static_cast<float>(matrix.value[row] * input[0] + matrix.value[4 + row] * input[1] +
                                         matrix.value[8 + row] * input[2] + matrix.value[12 + row]);
    }
}

// The matrix normals transform by: the inverse transpose of the upper 3x3 of `matrix`, up to a positive factor,
// which transformNormal normalizes away. That is the cofactor matrix, negated when the determinant is negative, so
// a non-uniform scale keeps the normals perpendicular to their surface.
Matrix normalMatrix(const Matrix& matrix) {
    const auto at = [&](int row, int column) {
        return matrix.value[column * 4 + row];
    };
    Matrix result{};
    for (int row = 0; row < 3; ++row) {
        for (int column = 0; column < 3; ++column) {
            const int r1 = (row + 1) % 3, r2 = (row + 2) % 3, c1 = (column + 1) % 3, c2 = (column + 2) % 3;
            result.value[column * 4 + row] = at(r1, c1) * at(r2, c2) - at(r1, c2) * at(r2, c1);
        }
    }
    const double determinant = at(0, 0) * result.value[0] + at(0, 1) * result.value[4] + at(0, 2) * result.value[8];
    if (determinant < 0) {
        for (double& value : result.value) value = -value;
    }
    return result;
}

void transformNormal(const Matrix& matrix, const double input[3], float output[3]) {
    double length = 0.0;
    for (int row = 0; row < 3; ++row) {
        const double value = matrix.value[row] * input[0] + matrix.value[4 + row] * input[1] +
                             matrix.value[8 + row] * input[2];
        output[row] = static_cast<float>(value);
        length += value * value;
    }
    length = std::sqrt(length);
    if (length > std::numeric_limits<double>::epsilon()) {
        for (size_t i = 0; i < 3; ++i) output[i] = static_cast<float>(output[i] / length);
    }
}

// The accessor index of the named attribute, or -1 when the primitive has none or it is out of range.
int attributeAccessor(const tg3_model& source, const tg3_primitive& primitive, const char* name) {
    for (uint32_t i = 0; i < primitive.attributes_count; ++i) {
        const auto& attribute = primitive.attributes[i];
        if (!tg3_str_equals_cstr(attribute.key, name)) continue;
        return attribute.value >= 0 && static_cast<uint32_t>(attribute.value) < source.accessors_count ? attribute.value
                                                                                                       : -1;
    }
    return -1;
}

// Whether all `count` elements of `accessor`, of `type`, are in the data the file holds. tinygltf checks a buffer
// view against the byteLength the JSON declares rather than the data, and never checks an accessor's count, so
// without this a few hundred bytes could declare billions of vertices. An accessor without a buffer view, which glTF
// fills with zeros, and a sparse one are not implemented, so they are refused rather than read as zeros.
bool readable(const tg3_model& model, const tg3_accessor& accessor, int32_t type) {
    if (accessor.type != type || accessor.sparse.is_sparse || accessor.count == 0 || accessor.buffer_view < 0 ||
        static_cast<uint32_t>(accessor.buffer_view) >= model.buffer_views_count) {
        return false;
    }
    const auto& view = model.buffer_views[accessor.buffer_view];
    if (view.buffer < 0 || static_cast<uint32_t>(view.buffer) >= model.buffers_count) return false;
    const uint64_t dataSize = model.buffers[view.buffer].data.count;
    const int32_t componentBytes = tg3_component_size(accessor.component_type);
    const int32_t components = tg3_num_components(type);
    const int32_t byteStride = tg3_accessor_byte_stride(&accessor, &view);
    if (componentBytes <= 0 || components <= 0 || byteStride < componentBytes * components) return false;
    const auto stride = static_cast<uint64_t>(byteStride);
    const auto elementBytes = static_cast<uint64_t>(componentBytes) * static_cast<uint64_t>(components);
    if (accessor.count - 1 > (std::numeric_limits<uint64_t>::max() - elementBytes) / stride) return false;
    const uint64_t span = (accessor.count - 1) * stride + elementBytes;
    return view.byte_offset <= dataSize && view.byte_length <= dataSize - view.byte_offset &&
           accessor.byte_offset <= view.byte_length && span <= view.byte_length - accessor.byte_offset;
}

// The material `primitive` is drawn with in the model's first KHR_materials_variants variant, or -1 when the
// primitive maps none to it and keeps its own material there.
int firstVariantMaterial(const tg3_model& source, const tg3_primitive& primitive) {
    for (uint32_t i = 0; i < primitive.ext.extensions_count; ++i) {
        const auto& extension = primitive.ext.extensions[i];
        if (!tg3_str_equals_cstr(extension.name, "KHR_materials_variants") ||
            extension.value.type != TG3_VALUE_OBJECT) {
            continue;
        }
        for (uint32_t member = 0; member < extension.value.object_count; ++member) {
            const auto& mappings = extension.value.object_data[member];
            if (!tg3_str_equals_cstr(mappings.key, "mappings") || mappings.value.type != TG3_VALUE_ARRAY) continue;
            for (uint32_t m = 0; m < mappings.value.array_count; ++m) {
                const auto& mapping = mappings.value.array_data[m];
                if (mapping.type != TG3_VALUE_OBJECT) continue;
                int64_t material = -1;
                bool namesFirstVariant = false;
                for (uint32_t field = 0; field < mapping.object_count; ++field) {
                    const auto& pair = mapping.object_data[field];
                    if (tg3_str_equals_cstr(pair.key, "material") && pair.value.type == TG3_VALUE_INT) {
                        material = pair.value.int_val;
                    } else if (tg3_str_equals_cstr(pair.key, "variants") && pair.value.type == TG3_VALUE_ARRAY) {
                        for (uint32_t v = 0; v < pair.value.array_count; ++v) {
                            const auto& variant = pair.value.array_data[v];
                            namesFirstVariant |= variant.type == TG3_VALUE_INT && variant.int_val == 0;
                        }
                    }
                }
                if (namesFirstVariant && material >= 0 && static_cast<uint64_t>(material) < source.materials_count) {
                    return static_cast<int>(material);
                }
            }
        }
    }
    return -1;
}

// A number from 0 to 1 in `material`'s extras under `key`, a boolean counting as 0 or 1. Anything else is 0.
float materialExtra(const tg3_model& source, int32_t material, const char* key) {
    if (material < 0 || static_cast<uint32_t>(material) >= source.materials_count) return 0;
    const tg3_value* extras = source.materials[material].ext.extras;
    if (!extras || extras->type != TG3_VALUE_OBJECT) return 0;
    for (uint32_t i = 0; i < extras->object_count; ++i) {
        const auto& pair = extras->object_data[i];
        if (!tg3_str_equals_cstr(pair.key, key)) continue;
        switch (pair.value.type) {
            case TG3_VALUE_BOOL:
                return pair.value.bool_val ? 1.0f : 0.0f;
            case TG3_VALUE_INT:
                return std::clamp(static_cast<float>(pair.value.int_val), 0.0f, 1.0f);
            case TG3_VALUE_REAL:
                return std::isfinite(pair.value.real_val)
                           ? std::clamp(static_cast<float>(pair.value.real_val), 0.0f, 1.0f)
                           : 0.0f;
            default:
                return 0;
        }
    }
    return 0;
}

struct Parser {
    const tg3_model& source;
    Model& output;
    // The nodes drawn so far, each at most once.
    std::vector<bool> visited;
    std::string error;
};

// Appends a triangle primitive to the model. A primitive the plugin cannot draw is skipped; false rejects the whole
// model, with `parser.error` saying why.
bool appendPrimitive(Parser& parser,
                     const tg3_primitive& primitive,
                     const Matrix& transform,
                     const Matrix& normalTransform) {
    const auto& source = parser.source;
    auto& output = parser.output;
    // A mode of -1 is the default, which is triangles.
    if (primitive.mode != TG3_MODE_TRIANGLES && primitive.mode != -1) return true;
    const int positionIndex = attributeAccessor(source, primitive, "POSITION");
    if (positionIndex < 0 || !readable(source, source.accessors[positionIndex], TG3_TYPE_VEC3)) return true;
    const auto& positions = source.accessors[positionIndex];
    const int normalIndex = attributeAccessor(source, primitive, "NORMAL");
    const tg3_accessor* normals = normalIndex >= 0 && readable(source, source.accessors[normalIndex], TG3_TYPE_VEC3) &&
                                          source.accessors[normalIndex].count >= positions.count
                                      ? &source.accessors[normalIndex]
                                      : nullptr;
    // Without indices the vertices are the triangles, in order. Indices are unsigned integers; any other component
    // type, such as a float, is not a valid index.
    const tg3_accessor* indices = nullptr;
    if (primitive.indices >= 0) {
        if (static_cast<uint32_t>(primitive.indices) >= source.accessors_count) return true;
        indices = &source.accessors[primitive.indices];
        if (!readable(source, *indices, TG3_TYPE_SCALAR) ||
            (indices->component_type != TG3_COMPONENT_TYPE_UNSIGNED_BYTE &&
             indices->component_type != TG3_COMPONENT_TYPE_UNSIGNED_SHORT &&
             indices->component_type != TG3_COMPONENT_TYPE_UNSIGNED_INT)) {
            return true;
        }
    }
    const uint64_t indexCount = indices ? indices->count - indices->count % 3 : positions.count - positions.count % 3;
    if (positions.count > maxModelVertices - output.vertices.size()) {
        parser.error = "GLB has more than " + std::to_string(maxModelVertices) + " vertices";
        return false;
    }
    if (indexCount > maxModelIndices - output.indices.size()) {
        parser.error = "GLB has more than " + std::to_string(maxModelIndices) + " indices";
        return false;
    }
    // Textures are not part of the plugin ABI, so only the material's base color factor is honored.
    double color[4]{0.72, 0.64, 0.48, 1.0};
    if (primitive.material >= 0 && static_cast<uint32_t>(primitive.material) < source.materials_count) {
        const auto& factor = source.materials[primitive.material].pbr_metallic_roughness.base_color_factor;
        std::copy(std::begin(factor), std::end(factor), color);
    }
    double variantColor[4];
    std::copy(std::begin(color), std::end(color), variantColor);
    if (const int variantMaterial = firstVariantMaterial(source, primitive); variantMaterial >= 0) {
        const auto& factor = source.materials[variantMaterial].pbr_metallic_roughness.base_color_factor;
        std::copy(std::begin(factor), std::end(factor), variantColor);
    }
    // `extras.tint` is how far `model-tint` recolors the material, so a material without it keeps its own color.
    // `extras.tintLighten` mixes the tint towards white first, so a lighter part of the model, such as a highlight,
    // stays lighter than the rest when it is recolored.
    const float tint[2]{materialExtra(source, primitive.material, "tint"),
                        materialExtra(source, primitive.material, "tintLighten")};
    const auto vertexOffset = static_cast<uint32_t>(output.vertices.size());
    for (size_t i = 0; i < positions.count; ++i) {
        const double position[3]{attributeComponent(source, positions, i, 0),
                                 attributeComponent(source, positions, i, 1),
                                 attributeComponent(source, positions, i, 2)};
        const double normal[3]{normals ? attributeComponent(source, *normals, i, 0) : 0.0,
                               normals ? attributeComponent(source, *normals, i, 1) : 1.0,
                               normals ? attributeComponent(source, *normals, i, 2) : 0.0};
        ModelVertex vertex{};
        transformPoint(transform, position, vertex.position);
        transformNormal(normalTransform, normal, vertex.normal);
        for (size_t c = 0; c < 4; ++c) {
            vertex.color[c] = static_cast<float>(color[c]);
            vertex.variantColor[c] = static_cast<float>(variantColor[c]);
        }
        std::copy_n(tint, 2, vertex.tint);
        output.vertices.push_back(vertex);
    }
    for (size_t triangle = 0; triangle < indexCount; triangle += 3) {
        uint64_t corners[3];
        for (size_t corner = 0; corner < 3; ++corner) {
            corners[corner] = indices ? static_cast<uint64_t>(component(source, *indices, triangle + corner, 0))
                                      : triangle + corner;
        }
        // An index past the vertices drops its own triangle only, so the triangles after it keep their corners.
        if (corners[0] >= positions.count || corners[1] >= positions.count || corners[2] >= positions.count) continue;
        for (const uint64_t corner : corners) output.indices.push_back(vertexOffset + static_cast<uint32_t>(corner));
    }
    return true;
}

bool appendNode(Parser& parser, int nodeIndex, const Matrix& parent, int depth) {
    const auto& source = parser.source;
    if (depth > maxNodeDepth || nodeIndex < 0 || static_cast<uint32_t>(nodeIndex) >= source.nodes_count) return true;
    // glTF gives a node one parent at most, which tinygltf does not check. A node reached again, through a cycle or a
    // second parent, is skipped, so every node is drawn once and a small file cannot double the work at every level.
    if (parser.visited[nodeIndex]) return true;
    parser.visited[nodeIndex] = true;
    const auto& node = source.nodes[nodeIndex];
    const auto transform = multiply(parent, nodeMatrix(node));
    if (node.mesh >= 0 && static_cast<uint32_t>(node.mesh) < source.meshes_count) {
        const auto normalTransform = normalMatrix(transform);
        const auto& mesh = source.meshes[node.mesh];
        for (uint32_t i = 0; i < mesh.primitives_count; ++i) {
            if (!appendPrimitive(parser, mesh.primitives[i], transform, normalTransform)) return false;
        }
    }
    for (uint32_t i = 0; i < node.children_count; ++i) {
        if (!appendNode(parser, node.children[i], transform, depth + 1)) return false;
    }
    return true;
}

std::unique_ptr<Model> parseGLB(const uint8_t* bytes, size_t size, std::string& error) {
    tg3_parse_options options;
    tg3_parse_options_init(&options);
    // Images are never read, so skip decoding them.
    options.images_as_is = 1;
    tinygltf3::Model source;
    tinygltf3::ErrorStack errors;
    if (tg3_parse_glb(source.get(), errors.get(), bytes, size, "", 0, &options) != TG3_OK || errors.has_error()) {
        const tg3_error_entry* first = errors.count() ? errors.entry(0) : nullptr;
        error = first && first->message ? first->message : "TinyGLTF could not parse the GLB";
        return {};
    }
    // A required extension changes what the data means: Draco and Meshopt, for example, leave the accessors
    // without the vertices they compress. A model that needs one the plugin does not implement would be drawn
    // wrong, so it is rejected instead.
    for (uint32_t i = 0; i < source->extensions_required_count; ++i) {
        const auto& name = source->extensions_required[i];
        if (!tg3_str_equals_cstr(name, "KHR_mesh_quantization")) {
            error = "GLB requires the unsupported extension " + std::string(name.data, name.len);
            return {};
        }
    }
    auto result = std::make_unique<Model>();
    Parser parser{*source.get(), *result, std::vector<bool>(source->nodes_count), {}};
    std::vector<int> roots;
    const int32_t defaultScene = source->default_scene;
    const int sceneIndex = defaultScene >= 0 ? defaultScene : (source->scenes_count == 0 ? -1 : 0);
    if (sceneIndex >= 0 && static_cast<uint32_t>(sceneIndex) < source->scenes_count) {
        const auto& scene = source->scenes[sceneIndex];
        roots.assign(scene.nodes, scene.nodes + scene.nodes_count);
    } else {
        // Without a scene, every node that is no other node's child: a child is drawn through its parent.
        std::vector<bool> child(source->nodes_count);
        for (uint32_t node = 0; node < source->nodes_count; ++node) {
            for (uint32_t i = 0; i < source->nodes[node].children_count; ++i) {
                const int index = source->nodes[node].children[i];
                if (index >= 0 && static_cast<uint32_t>(index) < source->nodes_count) child[index] = true;
            }
        }
        for (uint32_t node = 0; node < source->nodes_count; ++node) {
            if (!child[node]) roots.push_back(static_cast<int>(node));
        }
    }
    for (const int root : roots) {
        if (!appendNode(parser, root, identity(), 0)) {
            error = parser.error;
            return {};
        }
    }
    if (result->vertices.empty() || result->indices.empty()) {
        error = "GLB contains no triangle meshes";
        return {};
    }
    return result;
}

void startSegment(Layout& layout) {
    mln_plugin_segment_v1 segment{};
    segment.struct_size = sizeof(segment);
    segment.vertex_offset = static_cast<uint32_t>(layout.vertices.size());
    segment.index_offset = static_cast<uint32_t>(layout.indices.size());
    layout.segments.push_back(segment);
}

// The model a feature is drawn as: the one at its `model-url`, which the host has loaded and create_resource
// has parsed. Null when the URL is empty or the model could not be loaded, in
// which case the feature is skipped rather than failing every other feature in the tile. The model is chosen
// at layout time, which is why it can differ per feature but not per frame.
const Model* modelForFeature(const mln_plugin_feature_v1& feature) {
    for (size_t i = 0; i < feature.layout_property_count; ++i) {
        const auto& property = feature.layout_properties[i];
        if (std::string_view(property.name.data, property.name.size) != "model-url") continue;
        if (property.value.type != MLN_PLUGIN_VALUE_RESOURCE) return nullptr;
        return static_cast<const Model*>(property.value.data.resource_value.handle);
    }
    return nullptr;
}

// Parses a model once, when the host has loaded it; the handle is the parsed Model. A model that cannot be
// parsed leaves the handle null, so the features naming it are not drawn.
mln_plugin_status createResource(mln_plugin_string, const uint8_t* data, size_t size, void** handle) try {
    if (!handle) return MLN_PLUGIN_STATUS_INVALID_ARGUMENT;
    *handle = nullptr;
    std::string error;
    auto model = data && size ? parseGLB(data, size, error) : nullptr;
    if (!model) {
        return MLN_PLUGIN_STATUS_CALLBACK_ERROR;
    }
    *handle = model.release();
    return MLN_PLUGIN_STATUS_OK;
} catch (...) {
    return MLN_PLUGIN_STATUS_CALLBACK_ERROR;
}

void destroyResource(void* handle) {
    delete static_cast<Model*>(handle);
}

mln_plugin_status createLayout(const mln_plugin_layout_context_v1* context, void** instance) try {
    if (!context || context->struct_size < sizeof(*context) || !instance) {
        return MLN_PLUGIN_STATUS_INVALID_ARGUMENT;
    }
    auto layout = std::unique_ptr<Layout>(new (std::nothrow) Layout());
    if (!layout) return MLN_PLUGIN_STATUS_CALLBACK_ERROR;
    layout->extent = context->extent;
    startSegment(*layout);
    *instance = layout.release();
    return MLN_PLUGIN_STATUS_OK;
} catch (...) {
    return MLN_PLUGIN_STATUS_CALLBACK_ERROR;
}

mln_plugin_status layoutFeature(void* instance, const mln_plugin_feature_v1* feature) try {
    if (!instance || !feature || feature->struct_size < sizeof(*feature) ||
        feature->geometry_type != MLN_PLUGIN_GEOMETRY_POINT || !feature->points) {
        return MLN_PLUGIN_STATUS_INVALID_ARGUMENT;
    }
    auto& layout = *static_cast<Layout*>(instance);
    // No usable model: draw nothing rather than fail the tile.
    const auto* modelPointer = modelForFeature(*feature);
    if (!modelPointer) return MLN_PLUGIN_STATUS_OK;
    const auto& model = *modelPointer;
    const auto firstVertex = static_cast<uint32_t>(layout.vertices.size());

    for (size_t pointIndex = 0; pointIndex < feature->point_count; ++pointIndex) {
        const auto anchor = feature->points[pointIndex];
        // GeoJSON tile buffers can repeat the same point in adjacent tiles. Emit it only from the
        // canonical tile that owns the anchor.
        if (anchor.x < 0 || anchor.y < 0 || anchor.x >= static_cast<int32_t>(layout.extent) ||
            anchor.y >= static_cast<int32_t>(layout.extent)) {
            continue;
        }
        // A tile holds a bounded number of copies. Splitting segments can re-emit a few vertices, so the bound is
        // approximate.
        if (layout.vertices.size() + model.vertices.size() > maxTileVertices ||
            layout.indices.size() + model.indices.size() > maxTileIndices) {
            break;
        }
        // Indices are 16-bit and relative to the segment, so a triangle that would overflow one starts a new
        // segment and the mesh vertices are re-emitted into it.
        std::unordered_map<uint32_t, uint16_t> localIndices;
        for (size_t triangle = 0; triangle + 2 < model.indices.size(); triangle += 3) {
            size_t missing = 0;
            for (size_t corner = 0; corner < 3; ++corner) {
                missing += localIndices.count(model.indices[triangle + corner]) == 0;
            }
            if (layout.segments.back().vertex_length + missing > std::numeric_limits<uint16_t>::max()) {
                startSegment(layout);
                localIndices.clear();
            }
            auto& segment = layout.segments.back();
            for (size_t corner = 0; corner < 3; ++corner) {
                const uint32_t modelIndex = model.indices[triangle + corner];
                if (modelIndex >= model.vertices.size()) return MLN_PLUGIN_STATUS_CALLBACK_ERROR;
                auto found = localIndices.find(modelIndex);
                if (found == localIndices.end()) {
                    const auto localIndex = static_cast<uint16_t>(segment.vertex_length);
                    const auto& source = model.vertices[modelIndex];
                    Vertex vertex{};
                    vertex.position[0] = anchor.x;
                    vertex.position[1] = anchor.y;
                    std::copy_n(source.position, 3, vertex.model);
                    std::copy_n(source.normal, 3, vertex.normal);
                    std::copy_n(source.color, 4, vertex.color);
                    std::copy_n(source.variantColor, 4, vertex.variantColor);
                    std::copy_n(source.tint, 2, vertex.tint);
                    layout.vertices.push_back(vertex);
                    found = localIndices.emplace(modelIndex, localIndex).first;
                    ++segment.vertex_length;
                }
                layout.indices.push_back(found->second);
                ++segment.index_length;
            }
        }
    }

    if (layout.vertices.size() > firstVertex) {
        layout.featureRanges.push_back({sizeof(mln_plugin_feature_vertex_range_v1),
                                        feature->feature_index,
                                        modelDrawable,
                                        firstVertex,
                                        static_cast<uint32_t>(layout.vertices.size() - firstVertex)});
    }
    return MLN_PLUGIN_STATUS_OK;
} catch (...) {
    return MLN_PLUGIN_STATUS_CALLBACK_ERROR;
}

mln_plugin_status finishLayout(void* instance, mln_plugin_bucket_v1* output) {
    if (!instance || !output || output->struct_size < sizeof(*output)) {
        return MLN_PLUGIN_STATUS_INVALID_ARGUMENT;
    }
    auto& layout = *static_cast<Layout*>(instance);
    layout.segments.erase(std::remove_if(layout.segments.begin(),
                                         layout.segments.end(),
                                         [](const auto& segment) { return segment.index_length == 0; }),
                          layout.segments.end());

    if (!layout.vertices.empty()) {
        layout.streams[0] = {sizeof(mln_plugin_vertex_stream_v1),
                             vertexStream,
                             reinterpret_cast<const uint8_t*>(layout.vertices.data()),
                             layout.vertices.size() * sizeof(Vertex),
                             static_cast<uint32_t>(layout.vertices.size()),
                             sizeof(Vertex)};
    }

    // Attributes 1-3, 7, 9 and 10 are the paint properties, which the host binds itself.
    layout.attributes = {{
        {sizeof(mln_plugin_attribute_binding_v1), 0, vertexStream, offsetof(Vertex, position), 0},
        {sizeof(mln_plugin_attribute_binding_v1), 4, vertexStream, offsetof(Vertex, model), 0},
        {sizeof(mln_plugin_attribute_binding_v1), 5, vertexStream, offsetof(Vertex, normal), 0},
        {sizeof(mln_plugin_attribute_binding_v1), 6, vertexStream, offsetof(Vertex, color), 0},
        {sizeof(mln_plugin_attribute_binding_v1), 8, vertexStream, offsetof(Vertex, variantColor), 0},
        {sizeof(mln_plugin_attribute_binding_v1), 11, vertexStream, offsetof(Vertex, tint), 0},
    }};

    if (!layout.segments.empty()) {
        auto& drawable = layout.drawables[0];
        drawable = {};
        drawable.struct_size = sizeof(drawable);
        drawable.drawable_key = modelDrawable;
        drawable.shader_id = str("gltf");
        drawable.attributes = layout.attributes.data();
        drawable.attribute_count = layout.attributes.size();
        drawable.segments = layout.segments.data();
        drawable.segment_count = layout.segments.size();
        // The draw passes set the depth, stencil, cull and blend state, so the drawable's own flags stay zero.
    }

    output->vertex_streams = layout.vertices.empty() ? nullptr : layout.streams.data();
    output->vertex_stream_count = layout.vertices.empty() ? 0 : 1;
    output->indices = layout.indices.data();
    output->index_count = layout.indices.size();
    output->drawables = layout.segments.empty() ? nullptr : layout.drawables.data();
    output->drawable_count = layout.segments.empty() ? 0 : 1;
    output->query_radius = 0.0f;
    output->feature_vertex_ranges = layout.featureRanges.data();
    output->feature_vertex_range_count = layout.featureRanges.size();
    return MLN_PLUGIN_STATUS_OK;
}

void destroyLayout(void* instance) {
    delete static_cast<Layout*>(instance);
}

// Must stay layout-compatible with GltfUBO in gltf_shader_metal.hpp. Everything from `heading` onwards is
// written by the host through the property bindings below, never by this plugin.
struct alignas(16) DrawableUBO {
    float matrix[16];
    float camera[4];
    float view[4];
    float heading, scale, opacity, variant;
    float interpolation[8];
    float tint[4];
};
static_assert(offsetof(DrawableUBO, heading) == 96);
static_assert(offsetof(DrawableUBO, interpolation) == 112);
static_assert(offsetof(DrawableUBO, tint) == 144);
static_assert(sizeof(DrawableUBO) == 160);

mln_plugin_status updateUniform(const mln_plugin_uniform_context_v1* context,
                                uint32_t id,
                                uint8_t* output,
                                size_t size) {
    // pixels_per_meter is the last field, so a host whose context predates it passes a smaller struct, and the model
    // cannot be sized without it.
    if (!context || context->struct_size < sizeof(*context) || !output || id != 0 || size != sizeof(DrawableUBO)) {
        return MLN_PLUGIN_STATUS_INVALID_ARGUMENT;
    }
    DrawableUBO value{};
    std::copy_n(context->tile_matrix, 16, value.matrix);
    value.camera[0] = context->pixels_to_gl_units[0];
    value.camera[1] = context->pixels_to_gl_units[1];
    value.camera[2] = context->pixels_to_tile_units;
    value.view[0] = static_cast<float>(context->bearing);
    value.view[1] = context->pixel_ratio;
    value.view[2] = context->pixels_per_meter;
    std::memcpy(output, &value, sizeof(value));
    return MLN_PLUGIN_STATUS_OK;
}

constexpr mln_plugin_value number(float n) {
    mln_plugin_value v{};
    v.struct_size = sizeof(v);
    v.type = MLN_PLUGIN_VALUE_FLOAT;
    v.data.float_value = n;
    return v;
}

constexpr mln_plugin_value transparent() {
    mln_plugin_value v{};
    v.struct_size = sizeof(v);
    v.type = MLN_PLUGIN_VALUE_COLOR;
    v.data.color_value = {0, 0, 0, 0};
    return v;
}

constexpr mln_plugin_value boolean(bool b) {
    mln_plugin_value v{};
    v.struct_size = sizeof(v);
    v.type = MLN_PLUGIN_VALUE_BOOLEAN;
    v.data.boolean_value = b;
    return v;
}

// The URL of a .glb file, evaluated when a tile is laid out, for each feature; it takes camera and feature
// expressions, but no feature state or transitions. The host loads it; the plugin only sees it parsed, through
// create_resource.
constexpr mln_plugin_property_descriptor_v1 resourceProperty(mln_plugin_string name) {
    mln_plugin_property_descriptor_v1 p{};
    p.struct_size = sizeof(p);
    p.name = name;
    p.type = MLN_PLUGIN_VALUE_RESOURCE;
    p.default_value.struct_size = sizeof(p.default_value);
    p.default_value.type = MLN_PLUGIN_VALUE_RESOURCE;
    p.expression_capabilities = MLN_PLUGIN_EXPRESSION_CAMERA | MLN_PLUGIN_EXPRESSION_FEATURE |
                                MLN_PLUGIN_EXPRESSION_COMPOSITE;
    p.is_layout = 1;
    return p;
}

// A paint boolean for the whole layer, which picks the draw passes in evaluate_layer, so it takes camera expressions
// only and no transitions.
constexpr mln_plugin_property_descriptor_v1 layerProperty(mln_plugin_string name, mln_plugin_value value) {
    mln_plugin_property_descriptor_v1 p{};
    p.struct_size = sizeof(p);
    p.name = name;
    p.type = value.type;
    p.default_value = value;
    p.expression_capabilities = MLN_PLUGIN_EXPRESSION_CAMERA;
    return p;
}

constexpr mln_plugin_property_descriptor_v1 property(mln_plugin_string name,
                                                     mln_plugin_value value,
                                                     float minimum = -std::numeric_limits<float>::infinity(),
                                                     float maximum = std::numeric_limits<float>::infinity()) {
    mln_plugin_property_descriptor_v1 p{};
    p.struct_size = sizeof(p);
    p.name = name;
    p.type = value.type;
    p.default_value = value;
    p.expression_capabilities = MLN_PLUGIN_EXPRESSION_CAMERA | MLN_PLUGIN_EXPRESSION_FEATURE |
                                MLN_PLUGIN_EXPRESSION_COMPOSITE | MLN_PLUGIN_EXPRESSION_FEATURE_STATE;
    p.supports_transitions = true;
    p.has_minimum = minimum != -std::numeric_limits<float>::infinity();
    p.minimum = p.has_minimum ? minimum : 0;
    p.has_maximum = maximum != std::numeric_limits<float>::infinity();
    p.maximum = p.has_maximum ? maximum : 0;
    return p;
}

const mln_plugin_property_descriptor_v1 properties[] = {
    // The .glb file, with embedded buffers, a feature is drawn as, loaded through the host's file source
    // (asset://, file:// or https://). Usually a feature expression, such as ["get", "model_url"] for a model
    // per feature or a match on ["get", "kind"] for shared ones, so one layer draws several models. A feature
    // whose URL is empty or fails to load is not drawn.
    resourceProperty(str("model-url")),
    // true draws the mesh depth tested against the map, so extrusions can hide it. false draws it above everything
    // beneath it in the layer order.
    layerProperty(str("model-occlusion"), boolean(true)),
    // Degrees clockwise from north, applied on top of the mesh's own forward direction.
    property(str("model-heading"), number(0)),
    // Meters per mesh unit.
    property(str("model-scale"), number(1), 0),
    property(str("model-opacity"), number(1), 0, 1),
    // How far each material's color is blended from its own towards the one it has in the model's first
    // KHR_materials_variants variant: 0 draws the default materials, 1 the variant's. A theme change can so recolor a
    // model, with a transition, without loading another file.
    property(str("model-variant"), number(0), 0, 1),
    // The color that the materials marked with `extras.tint` are recolored towards, each by its own weight and by
    // this color's alpha, and lightened towards white by its `extras.tintLighten`. Transparent, the default, keeps
    // every material's own color, so a state such as an alert can recolor part of a model, with a transition, without
    // loading another file.
    property(str("model-tint"), transparent()),
};

const mln_plugin_shader_attribute_v1 shaderAttributes[] = {
    {sizeof(mln_plugin_shader_attribute_v1), 0, 0, str("a_position"), MLN_PLUGIN_VERTEX_INT16_X2},
    {sizeof(mln_plugin_shader_attribute_v1), 1, 1, str("a_heading"), MLN_PLUGIN_VERTEX_FLOAT_X2},
    {sizeof(mln_plugin_shader_attribute_v1), 2, 2, str("a_scale"), MLN_PLUGIN_VERTEX_FLOAT_X2},
    {sizeof(mln_plugin_shader_attribute_v1), 3, 3, str("a_opacity"), MLN_PLUGIN_VERTEX_FLOAT_X2},
    {sizeof(mln_plugin_shader_attribute_v1), 4, 4, str("a_model"), MLN_PLUGIN_VERTEX_FLOAT_X3},
    {sizeof(mln_plugin_shader_attribute_v1), 5, 5, str("a_normal"), MLN_PLUGIN_VERTEX_FLOAT_X3},
    {sizeof(mln_plugin_shader_attribute_v1), 6, 6, str("a_color"), MLN_PLUGIN_VERTEX_FLOAT_X4},
    {sizeof(mln_plugin_shader_attribute_v1), 7, 7, str("a_variant"), MLN_PLUGIN_VERTEX_FLOAT_X2},
    {sizeof(mln_plugin_shader_attribute_v1), 8, 8, str("a_variant_color"), MLN_PLUGIN_VERTEX_FLOAT_X4},
    {sizeof(mln_plugin_shader_attribute_v1), 9, 9, str("a_tint_min"), MLN_PLUGIN_VERTEX_FLOAT_X4},
    {sizeof(mln_plugin_shader_attribute_v1), 10, 10, str("a_tint_max"), MLN_PLUGIN_VERTEX_FLOAT_X4},
    {sizeof(mln_plugin_shader_attribute_v1), 11, 11, str("a_tint_weight"), MLN_PLUGIN_VERTEX_FLOAT_X2},
};
static_assert(std::size(shaderAttributes) <= MLN_PLUGIN_MAX_VERTEX_ATTRIBUTES);

constexpr mln_plugin_shader_property_binding_v1 binding(mln_plugin_string name,
                                                        uint32_t uniformOffset,
                                                        uint32_t attribute,
                                                        uint32_t interpolationIndex,
                                                        mln_plugin_property_encoding_v1 encoding =
                                                            MLN_PLUGIN_PROPERTY_ENCODING_FLOAT,
                                                        uint32_t maximumAttribute = 0) {
    mln_plugin_shader_property_binding_v1 b{};
    b.struct_size = sizeof(b);
    b.property_name = name;
    b.encoding = encoding;
    b.uniform_id = 0;
    b.uniform_byte_offset = uniformOffset;
    b.minimum_attribute_id = attribute;
    // A scalar packs both endpoints into one attribute; a color needs one for each.
    b.maximum_attribute_id = encoding == MLN_PLUGIN_PROPERTY_ENCODING_COLOR ? maximumAttribute : attribute;
    b.interpolation_uniform_id = 0;
    b.interpolation_uniform_byte_offset = static_cast<uint32_t>(offsetof(DrawableUBO, interpolation) +
                                                                interpolationIndex * sizeof(float));
    return b;
}

// The interpolation index doubles as the float slot the shader reads as u.interpolation[i].
const mln_plugin_shader_property_binding_v1 propertyBindings[] = {
    binding(str("model-heading"), offsetof(DrawableUBO, heading), 1, 0),
    binding(str("model-scale"), offsetof(DrawableUBO, scale), 2, 1),
    binding(str("model-opacity"), offsetof(DrawableUBO, opacity), 3, 2),
    binding(str("model-variant"), offsetof(DrawableUBO, variant), 7, 3),
    binding(str("model-tint"), offsetof(DrawableUBO, tint), 9, 4, MLN_PLUGIN_PROPERTY_ENCODING_COLOR, 10),
};

const mln_plugin_shader_source_v1 shaderSources[] = {
    {sizeof(mln_plugin_shader_source_v1),
     MLN_PLUGIN_BACKEND_METAL,
     str(gltfMetalSource),
     {},
     str("gltfVertex"),
     str("gltfFragment")},
};
const mln_plugin_uniform_block_descriptor_v1 uniforms[] = {
    {sizeof(mln_plugin_uniform_block_descriptor_v1),
     0,
     str("GltfUBO"),
     sizeof(DrawableUBO),
     MLN_PLUGIN_SHADER_STAGE_VERTEX,
     MLN_PLUGIN_UNIFORM_DRAWABLE},
};
const mln_plugin_shader_descriptor_v1 shaders[] = {
    {sizeof(mln_plugin_shader_descriptor_v1),
     str("gltf"),
     shaderSources,
     std::size(shaderSources),
     shaderAttributes,
     std::size(shaderAttributes),
     uniforms,
     std::size(uniforms),
     propertyBindings,
     std::size(propertyBindings),
     0,
     0},
};
// Every drawable is drawn once for each enabled pass; evaluateLayer enables the ones the layer needs. Only the
// overlay pass culls, as the depth test orders the faces of the others, and glTF materials may be double sided, which
// the plugin does not read.
enum Pass : uint32_t {
    // An opaque model, depth tested and written so it orders against itself and the map's extrusions.
    OpaquePass,
    // A translucent model is drawn as fill-extrusion draws a translucent one: depth first, then only its nearest
    // surface, once per pixel across the layer, so it neither shows its inner faces nor blends a pixel twice. A
    // translucent model behind another is hidden by it.
    TranslucentDepthPass,
    TranslucentColorPass,
    // A model with `model-occlusion` false, drawn over everything beneath it. It cannot be depth tested, as the map's
    // depth is what it ignores, so its back faces are culled instead of hidden by its front ones.
    OverlayPass,
};
constexpr mln_plugin_draw_pass_v1 passes[] = {
    {sizeof(mln_plugin_draw_pass_v1), 1, 1, 1, 1, 0, MLN_PLUGIN_CULL_NONE},
    {sizeof(mln_plugin_draw_pass_v1), 1, 1, 0, 0, 0, MLN_PLUGIN_CULL_NONE},
    {sizeof(mln_plugin_draw_pass_v1), 1, 1, 1, 1, 1, MLN_PLUGIN_CULL_NONE},
    {sizeof(mln_plugin_draw_pass_v1), 0, 0, 1, 1, 0, MLN_PLUGIN_CULL_BACK_CCW},
};

const mln_plugin_value* cameraValue(const mln_plugin_property_value_v1* values, size_t count, std::string_view name) {
    for (size_t i = 0; i < count; ++i) {
        if (std::string_view(values[i].name.data, values[i].name.size) == name) return &values[i].value;
    }
    return nullptr;
}

mln_plugin_status evaluateLayer(const mln_plugin_property_value_v1* values,
                                size_t count,
                                mln_plugin_layer_evaluation_v1* output) {
    if (!output || output->struct_size < sizeof(*output) || (count && !values)) {
        return MLN_PLUGIN_STATUS_INVALID_ARGUMENT;
    }
    const auto* occlusion = cameraValue(values, count, "model-occlusion");
    const bool occluded = !occlusion || occlusion->type != MLN_PLUGIN_VALUE_BOOLEAN || occlusion->data.boolean_value;
    // A data-driven opacity is absent from the camera values, and may be below 1 for some features.
    const auto* opacity = cameraValue(values, count, "model-opacity");
    const bool dataDriven = !opacity || opacity->type != MLN_PLUGIN_VALUE_FLOAT;
    const float alpha = dataDriven ? 1.0f : opacity->data.float_value;
    if (!dataDriven && alpha <= 0) {
        output->enabled_passes = 0;
    } else if (!occluded) {
        output->enabled_passes = 1u << OverlayPass;
    } else if (!dataDriven && alpha >= 1) {
        output->enabled_passes = 1u << OpaquePass;
    } else {
        output->enabled_passes = (1u << TranslucentDepthPass) | (1u << TranslucentColorPass);
    }
    return MLN_PLUGIN_STATUS_OK;
}

const mln_plugin_layer_type_v1 layerType = [] {
    mln_plugin_layer_type_v1 v{};
    v.struct_size = sizeof(v);
    v.layer_type = str("gltf");
    v.backend_mask = MLN_PLUGIN_BACKEND_METAL;
    v.properties = properties;
    v.property_count = std::size(properties);
    v.geometry_type_mask = MLN_PLUGIN_GEOMETRY_POINT;
    v.shaders = shaders;
    v.shader_count = std::size(shaders);
    v.create_layout = createLayout;
    v.layout_feature = layoutFeature;
    v.finish_layout = finishLayout;
    v.destroy_layout = destroyLayout;
    v.update_uniform_block = updateUniform;
    // 3D, so the models depth test against the extrusions in every pass and the color pass can deduplicate.
    v.is_3d = 1;
    v.draw_passes = passes;
    v.draw_pass_count = std::size(passes);
    v.evaluate_layer = evaluateLayer;
    v.enable_near_clipped_matrix = 1;
    v.create_resource = createResource;
    v.destroy_resource = destroyResource;
    return v;
}();
const mln_plugin_descriptor_v1 descriptor = {
    sizeof(mln_plugin_descriptor_v1),
    MLN_PLUGIN_ABI_VERSION_1,
    str("org.maplibre.gltf-layer"),
    str(MLN_GLTF_PLUGIN_VERSION),
    MLN_PLUGIN_ABI_VERSION_1,
    MLN_PLUGIN_ABI_VERSION_1,
    &layerType,
    1,
};

} // namespace

extern "C" mln_plugin_status mln_gltf_layer_register(mln_plugin_register_function_v1 registerPlugin,
                                                     char* error,
                                                     size_t capacity) {
    if (!registerPlugin) return MLN_PLUGIN_STATUS_NOT_FOUND;
    return registerPlugin(&descriptor, error, capacity);
}
