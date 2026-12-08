#include "gltf_layer.hpp"
#include <gtest/gtest.h>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <set>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace {
const mln_plugin_descriptor_v1* registered = nullptr;
mln_plugin_status capture(const mln_plugin_descriptor_v1* d, char*, size_t) {
    registered = d;
    return MLN_PLUGIN_STATUS_OK;
}

void append32(std::vector<uint8_t>& out, uint32_t value) {
    for (int i = 0; i < 4; ++i) out.push_back(static_cast<uint8_t>(value >> (8 * i)));
}

void append16(std::vector<uint8_t>& out, uint16_t value) {
    out.push_back(static_cast<uint8_t>(value));
    out.push_back(static_cast<uint8_t>(value >> 8));
}

// A binary glTF of `json` and the buffer `bin`, both padded to 4 bytes as the GLB container requires.
std::vector<uint8_t> makeGLB(std::string json, std::vector<uint8_t> bin) {
    while (json.size() % 4 != 0) json.push_back(' ');
    while (bin.size() % 4 != 0) bin.push_back(0);
    std::vector<uint8_t> glb;
    append32(glb, 0x46546C67); // "glTF"
    append32(glb, 2);
    append32(glb, static_cast<uint32_t>(12 + 8 + json.size() + 8 + bin.size()));
    append32(glb, static_cast<uint32_t>(json.size()));
    append32(glb, 0x4E4F534A); // "JSON"
    glb.insert(glb.end(), json.begin(), json.end());
    append32(glb, static_cast<uint32_t>(bin.size()));
    append32(glb, 0x004E4942); // "BIN\0"
    glb.insert(glb.end(), bin.begin(), bin.end());
    return glb;
}

// The buffer of a triangle at (0, 0, 0), (1, 0, 0), (0, 1, 0): float positions, then 16-bit indices.
std::vector<uint8_t> triangleBuffer() {
    std::vector<uint8_t> bin;
    const float positions[] = {0, 0, 0, 1, 0, 0, 0, 1, 0};
    bin.resize(sizeof(positions));
    std::memcpy(bin.data(), positions, sizeof(positions));
    for (uint16_t index : {0, 1, 2}) append16(bin, index);
    return bin;
}

// A binary glTF holding one triangle with a base color factor, built by hand so the test needs no asset.
// `extra` is inserted at the top level of the JSON, `primitive` into the triangle's primitive.
std::vector<uint8_t> triangleGLB(const std::string& baseColor = "1,0.5,0.25,1",
                                 const std::string& extra = "",
                                 const std::string& primitive = R"("indices":1,)") {
    return makeGLB(
        R"({"asset":{"version":"2.0"},)" + extra + R"("scene":0,"scenes":[{"nodes":[0]}],"nodes":[{"mesh":0}],)" +
            R"("meshes":[{"primitives":[{"attributes":{"POSITION":0},)" + primitive + R"("material":0}]}],)" +
            R"("materials":[{"pbrMetallicRoughness":{"baseColorFactor":[)" + baseColor + R"(]}}],)" +
            R"("buffers":[{"byteLength":44}],)"
            R"("bufferViews":[{"buffer":0,"byteOffset":0,"byteLength":36},{"buffer":0,"byteOffset":36,"byteLength":6}],)"
            R"("accessors":[{"bufferView":0,"componentType":5126,"count":3,"type":"VEC3","min":[0,0,0],"max":[1,1,0]},)"
            R"({"bufferView":1,"componentType":5123,"count":3,"type":"SCALAR"}]})",
        triangleBuffer());
}

// The same triangle with KHR_mesh_quantization positions: normalized unsigned shorts, padded to a 4-byte stride.
std::vector<uint8_t> quantizedTriangleGLB() {
    std::vector<uint8_t> bin;
    for (uint16_t value : {0, 0, 0, 0, 65535, 0, 0, 0, 0, 65535, 0, 0}) append16(bin, value);
    for (uint16_t index : {0, 1, 2}) append16(bin, index);
    return makeGLB(
        R"({"asset":{"version":"2.0"},"extensionsUsed":["KHR_mesh_quantization"],)"
        R"("extensionsRequired":["KHR_mesh_quantization"],"scene":0,"scenes":[{"nodes":[0]}],"nodes":[{"mesh":0}],)"
        R"("meshes":[{"primitives":[{"attributes":{"POSITION":0},"indices":1}]}],)"
        R"("buffers":[{"byteLength":32}],)"
        R"("bufferViews":[{"buffer":0,"byteOffset":0,"byteLength":24,"byteStride":8},)"
        R"({"buffer":0,"byteOffset":24,"byteLength":6}],)"
        R"("accessors":[{"bufferView":0,"componentType":5123,"normalized":true,"count":3,"type":"VEC3",)"
        R"("min":[0,0,0],"max":[65535,65535,0]},)"
        R"({"bufferView":1,"componentType":5123,"count":3,"type":"SCALAR"}]})",
        bin);
}

constexpr const char* triangleViews =
    R"("bufferViews":[{"buffer":0,"byteOffset":0,"byteLength":36},{"buffer":0,"byteOffset":36,"byteLength":6}])";
constexpr const char* triangleAccessors =
    R"("accessors":[{"bufferView":0,"componentType":5126,"count":3,"type":"VEC3"},)"
    R"({"bufferView":1,"componentType":5123,"count":3,"type":"SCALAR"}])";

// A binary glTF of one mesh, built from its parts. `graph` holds the top-level scene and node members, each with a
// trailing comma, and the buffer is `bin`.
std::vector<uint8_t> meshGLB(const std::string& graph,
                             const std::string& accessors = triangleAccessors,
                             const std::string& views = triangleViews,
                             std::vector<uint8_t> bin = triangleBuffer(),
                             const std::string& primitive = R"("attributes":{"POSITION":0},"indices":1)") {
    const size_t byteLength = (bin.size() + 3) / 4 * 4;
    return makeGLB(R"({"asset":{"version":"2.0"},)" + graph + R"("meshes":[{"primitives":[{)" + primitive + "}]}]," +
                       R"("buffers":[{"byteLength":)" + std::to_string(byteLength) + "}]," + views + "," + accessors +
                       "}",
                   std::move(bin));
}

// The bytes of one laid-out vertex: anchor, mesh position, normal, color, variant color, tint weight and lightening.
constexpr size_t vertexStride = 68;

// The mesh-space position (the `model` attribute) of vertex `index` of a laid-out bucket.
const float* modelPosition(const mln_plugin_bucket_v1& bucket, size_t index) {
    return reinterpret_cast<const float*>(bucket.vertex_streams[0].data + index * vertexStride + 4);
}

// The mesh-space normal of vertex `index` of a laid-out bucket.
const float* modelNormal(const mln_plugin_bucket_v1& bucket, size_t index) {
    return reinterpret_cast<const float*>(bucket.vertex_streams[0].data + index * vertexStride + 16);
}

// Whether create_resource refuses `glb`, leaving no handle.
bool rejected(const mln_plugin_layer_type_v1& layer, const std::vector<uint8_t>& glb) {
    void* handle = &handle;
    const auto status = layer.create_resource({"test://model.glb", 16}, glb.data(), glb.size(), &handle);
    if (handle) layer.destroy_resource(handle);
    return status == MLN_PLUGIN_STATUS_CALLBACK_ERROR && !handle;
}

mln_plugin_property_value_v1 modelURL(void* model) {
    mln_plugin_property_value_v1 property{};
    property.struct_size = sizeof(property);
    property.name = {"model-url", 9};
    property.value.struct_size = sizeof(property.value);
    property.value.type = MLN_PLUGIN_VALUE_RESOURCE;
    property.value.data.resource_value = {{"test://model.glb", 16}, model};
    return property;
}

// Lays out one feature per entry of `models`, all at `points`, with feature indices from `firstIndex`.
mln_plugin_bucket_v1 layOut(const mln_plugin_layer_type_v1& layer,
                            const std::vector<mln_plugin_tile_point_v1>& points,
                            const std::vector<void*>& models,
                            void*& instance,
                            uint64_t firstIndex = 3) {
    mln_plugin_layout_context_v1 context{};
    context.struct_size = sizeof(context);
    context.extent = 8192;
    instance = nullptr;
    EXPECT_EQ(layer.create_layout(&context, &instance), MLN_PLUGIN_STATUS_OK);
    for (size_t i = 0; i < models.size(); ++i) {
        const auto property = modelURL(models[i]);
        mln_plugin_feature_v1 feature{};
        feature.struct_size = sizeof(feature);
        feature.geometry_type = MLN_PLUGIN_GEOMETRY_POINT;
        feature.feature_index = firstIndex + i;
        feature.points = points.data();
        feature.point_count = points.size();
        feature.layout_properties = &property;
        feature.layout_property_count = 1;
        EXPECT_EQ(layer.layout_feature(instance, &feature), MLN_PLUGIN_STATUS_OK);
    }
    mln_plugin_bucket_v1 bucket{};
    bucket.struct_size = sizeof(bucket);
    EXPECT_EQ(layer.finish_layout(instance, &bucket), MLN_PLUGIN_STATUS_OK);
    return bucket;
}

mln_plugin_property_value_v1 cameraNumber(std::string_view name, float value) {
    mln_plugin_property_value_v1 property{};
    property.struct_size = sizeof(property);
    property.name = {name.data(), name.size()};
    property.value.struct_size = sizeof(property.value);
    property.value.type = MLN_PLUGIN_VALUE_FLOAT;
    property.value.data.float_value = value;
    return property;
}

mln_plugin_property_value_v1 cameraBoolean(std::string_view name, bool value) {
    mln_plugin_property_value_v1 property{};
    property.struct_size = sizeof(property);
    property.name = {name.data(), name.size()};
    property.value.struct_size = sizeof(property.value);
    property.value.type = MLN_PLUGIN_VALUE_BOOLEAN;
    property.value.data.boolean_value = value;
    return property;
}

// The passes evaluate_layer enables for the camera values `values`.
uint32_t enabledPasses(const mln_plugin_layer_type_v1& layer, const std::vector<mln_plugin_property_value_v1>& values) {
    mln_plugin_layer_evaluation_v1 output{};
    output.struct_size = sizeof(output);
    output.enabled_passes = 0xff;
    EXPECT_EQ(layer.evaluate_layer(values.data(), values.size(), &output), MLN_PLUGIN_STATUS_OK);
    return output.enabled_passes;
}

// The paint or layout property of `layer` named `name`.
const mln_plugin_property_descriptor_v1& propertyNamed(const mln_plugin_layer_type_v1& layer, std::string_view name) {
    for (size_t i = 0; i < layer.property_count; ++i) {
        if (std::string_view(layer.properties[i].name.data, layer.properties[i].name.size) == name) {
            return layer.properties[i];
        }
    }
    ADD_FAILURE() << "No property " << name;
    return layer.properties[0];
}

void* createModel(const mln_plugin_layer_type_v1& layer, const std::vector<uint8_t>& glb) {
    void* handle = nullptr;
    EXPECT_EQ(layer.create_resource({"test://model.glb", 16}, glb.data(), glb.size(), &handle), MLN_PLUGIN_STATUS_OK);
    EXPECT_NE(handle, nullptr);
    return handle;
}
} // namespace

TEST(GltfLayer, DescriptorParserAndLayout) {
    ASSERT_TRUE(mln_gltf_layer_register(nullptr, nullptr, 0) == MLN_PLUGIN_STATUS_NOT_FOUND);
    ASSERT_TRUE(mln_gltf_layer_register(capture, nullptr, 0) == MLN_PLUGIN_STATUS_OK);
    ASSERT_TRUE(registered && registered->layer_type_count == 1);
    const auto& layer = registered->layer_types[0];
    ASSERT_TRUE(std::string_view(layer.layer_type.data, layer.layer_type.size) == "gltf");
    ASSERT_TRUE(layer.backend_mask == MLN_PLUGIN_BACKEND_METAL && layer.enable_near_clipped_matrix);
    ASSERT_TRUE(layer.create_resource && layer.destroy_resource);

    // `model-url` is the .glb file a feature is drawn as, a layout property. `model-occlusion` is a paint property
    // for the whole layer: it picks the draw passes, so it takes camera expressions only.
    ASSERT_TRUE(std::string_view(layer.properties[0].name.data, layer.properties[0].name.size) == "model-url" &&
                layer.properties[0].type == MLN_PLUGIN_VALUE_RESOURCE && layer.properties[0].is_layout &&
                (layer.properties[0].expression_capabilities & MLN_PLUGIN_EXPRESSION_FEATURE));
    ASSERT_TRUE(std::string_view(layer.properties[1].name.data, layer.properties[1].name.size) == "model-occlusion" &&
                layer.properties[1].type == MLN_PLUGIN_VALUE_BOOLEAN && !layer.properties[1].is_layout &&
                layer.properties[1].expression_capabilities == MLN_PLUGIN_EXPRESSION_CAMERA &&
                !layer.properties[1].supports_transitions);

    // A 3D layer with an opaque pass, a translucent depth and color pass, and an overlay pass, chosen per frame.
    ASSERT_TRUE(layer.is_3d && layer.draw_pass_count == 4 && layer.evaluate_layer);
    ASSERT_TRUE(layer.draw_passes[2].stencil_dedup && !layer.draw_passes[1].color_write &&
                !layer.draw_passes[3].depth_test && layer.draw_passes[3].cull == MLN_PLUGIN_CULL_BACK_CCW);
    // An opaque occluded layer: one pass that writes depth. A constant opacity below 1, or a data-driven one, which
    // is absent from the camera values: the depth then color passes. Without occlusion: the overlay pass only.
    // Transparent: nothing.
    ASSERT_TRUE(enabledPasses(layer, {cameraNumber("model-opacity", 1), cameraBoolean("model-occlusion", true)}) ==
                0b0001);
    ASSERT_TRUE(enabledPasses(layer, {cameraNumber("model-opacity", 0.5f), cameraBoolean("model-occlusion", true)}) ==
                0b0110);
    ASSERT_TRUE(enabledPasses(layer, {cameraBoolean("model-occlusion", true)}) == 0b0110);
    ASSERT_TRUE(enabledPasses(layer, {cameraNumber("model-opacity", 0.5f), cameraBoolean("model-occlusion", false)}) ==
                0b1000);
    ASSERT_TRUE(enabledPasses(layer, {cameraNumber("model-opacity", 0), cameraBoolean("model-occlusion", true)}) == 0);

    // Every paint property is bound to the shader, and the binding offsets stay inside the uniform block.
    const auto& shader = layer.shaders[0];
    ASSERT_TRUE(shader.property_binding_count + 2 == layer.property_count);
    ASSERT_TRUE(shader.attribute_count <= MLN_PLUGIN_MAX_VERTEX_ATTRIBUTES);
    std::set<uint32_t> locations;
    for (size_t i = 0; i < shader.attribute_count; ++i) {
        ASSERT_TRUE(locations.emplace(shader.attributes[i].location).second);
        ASSERT_TRUE(shader.attributes[i].attribute_id == shader.attributes[i].location);
    }
    const auto& uniform = shader.uniform_blocks[0];
    ASSERT_TRUE(uniform.byte_size % 16 == 0);
    for (size_t i = 0; i < shader.property_binding_count; ++i) {
        const auto& binding = shader.property_bindings[i];
        ASSERT_TRUE(binding.uniform_byte_offset + 4 <= uniform.byte_size);
        ASSERT_TRUE(binding.minimum_attribute_id < shader.attribute_count);
        ASSERT_TRUE(binding.interpolation_uniform_byte_offset + 4 <= uniform.byte_size);
        // The shader reads the factor as u.interpolation[i].
        ASSERT_TRUE((binding.interpolation_uniform_byte_offset - 112) / sizeof(float) == i);
    }

    // A malformed or empty asset is rejected and yields no handle.
    const uint8_t garbage[] = {1, 2, 3, 4, 5, 6, 7, 8};
    void* handle = &handle;
    ASSERT_TRUE(layer.create_resource({"test://bad.glb", 14}, garbage, sizeof(garbage), &handle) ==
                MLN_PLUGIN_STATUS_CALLBACK_ERROR);
    ASSERT_TRUE(handle == nullptr);
    ASSERT_TRUE(layer.create_resource({"test://empty.glb", 16}, nullptr, 0, &handle) ==
                MLN_PLUGIN_STATUS_CALLBACK_ERROR);
    ASSERT_TRUE(handle == nullptr);

    // A feature without a model (its URL is empty, or the model failed to load) is skipped.
    void* instance = nullptr;
    auto bucket = layOut(layer, {{10, 10}}, {nullptr}, instance);
    ASSERT_TRUE(bucket.drawable_count == 0 && bucket.index_count == 0);
    layer.destroy_layout(instance);

    const auto glb = triangleGLB();
    void* triangle = createModel(layer, glb);

    // Two in-tile points; the out-of-tile pair belongs to the neighbouring tiles.
    bucket = layOut(layer, {{0, 0}, {8191, 8191}, {8192, 0}, {-1, 0}}, {triangle}, instance);
    ASSERT_TRUE(bucket.vertex_stream_count == 1 && bucket.vertex_streams[0].vertex_count == 6);
    ASSERT_TRUE(bucket.vertex_streams[0].stride == vertexStride);
    ASSERT_TRUE(bucket.index_count == 6 && bucket.drawable_count == 1);
    for (size_t i = 0; i < bucket.index_count; ++i) ASSERT_TRUE(bucket.indices[i] < 6);
    ASSERT_TRUE(bucket.feature_vertex_ranges[0].feature_index == 3);
    // The material's base color factor reaches the vertex stream.
    const float* firstVertex = reinterpret_cast<const float*>(bucket.vertex_streams[0].data + 28);
    ASSERT_TRUE(firstVertex[0] == 1.0f && firstVertex[1] == 0.5f && firstVertex[2] == 0.25f && firstVertex[3] == 1.0f);
    layer.destroy_layout(instance);

    // Enough points to overflow one 16-bit segment: the layout must split rather than wrap.
    std::vector<mln_plugin_tile_point_v1> many(40000);
    for (size_t i = 0; i < many.size(); ++i) many[i] = {static_cast<int16_t>(i % 8000), static_cast<int16_t>(i / 8000)};
    bucket = layOut(layer, many, {triangle}, instance);
    ASSERT_TRUE(bucket.drawables[0].segment_count >= 2);
    for (size_t i = 0; i < bucket.drawables[0].segment_count; ++i) {
        ASSERT_TRUE(bucket.drawables[0].segments[i].vertex_length <= 65535);
    }
    layer.destroy_layout(instance);

    // The host's pixels-per-meter reaches the shader through view.z.
    mln_plugin_uniform_context_v1 uniformContext{};
    uniformContext.struct_size = sizeof(uniformContext);
    uniformContext.pixels_per_meter = 4.5f;
    std::vector<uint8_t> output(uniform.byte_size);
    ASSERT_TRUE(layer.update_uniform_block(&uniformContext, 0, output.data(), output.size()) == MLN_PLUGIN_STATUS_OK);
    ASSERT_TRUE(reinterpret_cast<const float*>(output.data())[20 + 2] == 4.5f);
    // A host whose context predates pixels_per_meter passes a smaller struct, which is refused rather than read past.
    uniformContext.struct_size = offsetof(mln_plugin_uniform_context_v1, pixels_per_meter);
    ASSERT_EQ(layer.update_uniform_block(&uniformContext, 0, output.data(), output.size()),
              MLN_PLUGIN_STATUS_INVALID_ARGUMENT);

    // One layer, one tile, many models: every feature draws the model at its `model-url`, and each
    // feature's vertices carry its own model's material.
    constexpr int modelCount = 100;
    std::vector<void*> models;
    for (int i = 0; i < modelCount; ++i)
        models.push_back(createModel(layer, triangleGLB(std::to_string(i / 100.0) + ",0,0,1")));
    std::vector<void*> featureModels;
    for (int i = 0; i < 2 * modelCount; ++i) featureModels.push_back(models[i % modelCount]);
    bucket = layOut(layer, {{5, 5}}, featureModels, instance, 100);
    ASSERT_TRUE(bucket.drawable_count == 1 && bucket.feature_vertex_range_count == featureModels.size());
    ASSERT_TRUE(bucket.index_count == 3 * featureModels.size());
    for (size_t i = 0; i < bucket.feature_vertex_range_count; ++i) {
        const auto& range = bucket.feature_vertex_ranges[i];
        ASSERT_TRUE(range.feature_index == 100 + i && range.vertex_count == 3);
        const float* color = reinterpret_cast<const float*>(bucket.vertex_streams[0].data +
                                                            range.first_vertex * vertexStride + 28);
        ASSERT_TRUE(color[0] == static_cast<float>((i % modelCount) / 100.0));
    }
    layer.destroy_layout(instance);

    for (void* model : models) layer.destroy_resource(model);
    layer.destroy_resource(triangle);
}

TEST(GltfLayer, AssetVariants) {
    ASSERT_TRUE(mln_gltf_layer_register(capture, nullptr, 0) == MLN_PLUGIN_STATUS_OK);
    const auto& layer = registered->layer_types[0];
    void* instance = nullptr;

    // A model that requires an extension the plugin does not implement, such as Draco compression, is rejected
    // rather than drawn from accessors that lack its vertices.
    const auto draco = triangleGLB("1,1,1,1",
                                   R"("extensionsUsed":["KHR_draco_mesh_compression"],)"
                                   R"("extensionsRequired":["KHR_draco_mesh_compression"],)");
    void* handle = &handle;
    ASSERT_TRUE(layer.create_resource({"test://draco.glb", 16}, draco.data(), draco.size(), &handle) ==
                MLN_PLUGIN_STATUS_CALLBACK_ERROR);
    ASSERT_TRUE(handle == nullptr);
    // An extension that is only used, not required, leaves the model drawable.
    void* used = createModel(layer, triangleGLB("1,1,1,1", R"("extensionsUsed":["KHR_materials_unlit"],)"));
    layer.destroy_resource(used);

    // Normalized integer positions map onto [0, 1], so a quantized triangle has the size of the float one.
    void* quantized = createModel(layer, quantizedTriangleGLB());
    auto bucket = layOut(layer, {{0, 0}}, {quantized}, instance);
    ASSERT_TRUE(bucket.vertex_stream_count == 1 && bucket.vertex_streams[0].vertex_count == 3 &&
                bucket.index_count == 3);
    const float expected[3][3] = {{0, 0, 0}, {1, 0, 0}, {0, 1, 0}};
    for (size_t vertex = 0; vertex < 3; ++vertex) {
        const float* position = modelPosition(bucket, vertex);
        for (size_t axis = 0; axis < 3; ++axis) ASSERT_TRUE(position[axis] == expected[vertex][axis]);
    }
    layer.destroy_layout(instance);
    layer.destroy_resource(quantized);

    // A primitive without indices draws its vertices as triangles, in order.
    void* nonIndexed = createModel(layer, triangleGLB("1,1,1,1", "", ""));
    bucket = layOut(layer, {{0, 0}}, {nonIndexed}, instance);
    ASSERT_TRUE(bucket.vertex_streams[0].vertex_count == 3 && bucket.index_count == 3);
    for (size_t i = 0; i < 3; ++i) ASSERT_TRUE(bucket.indices[i] == i);
    ASSERT_TRUE(modelPosition(bucket, 1)[0] == 1.0f && modelPosition(bucket, 2)[1] == 1.0f);
    layer.destroy_layout(instance);
    layer.destroy_resource(nonIndexed);
}

namespace {
// The variant color (the `a_variant_color` attribute) of vertex `index` of a laid-out bucket.
const float* variantColor(const mln_plugin_bucket_v1& bucket, size_t index) {
    return reinterpret_cast<const float*>(bucket.vertex_streams[0].data + index * vertexStride + 44);
}

// A triangle drawn with material 0, which `mapping`, a list of KHR_materials_variants mappings, replaces per variant.
std::vector<uint8_t> variantTriangleGLB(const std::string& mapping) {
    return makeGLB(R"({"asset":{"version":"2.0"},"extensionsUsed":["KHR_materials_variants"],)"
                   R"("extensions":{"KHR_materials_variants":{"variants":[{"name":"dark"},{"name":"other"}]}},)"
                   R"("scene":0,"scenes":[{"nodes":[0]}],"nodes":[{"mesh":0}],)"
                   R"("meshes":[{"primitives":[{"attributes":{"POSITION":0},"indices":1,"material":0,)"
                   R"("extensions":{"KHR_materials_variants":{"mappings":[)" +
                       mapping +
                       R"(]}}}]}],)"
                       R"("materials":[{"pbrMetallicRoughness":{"baseColorFactor":[1,1,1,1]}},)"
                       R"({"pbrMetallicRoughness":{"baseColorFactor":[0,0.25,0.5,1]}},)"
                       R"({"pbrMetallicRoughness":{"baseColorFactor":[0.75,0,0,1]}}],)"
                       R"("buffers":[{"byteLength":44}],)" +
                       triangleViews + "," + triangleAccessors + "}",
                   triangleBuffer());
}
} // namespace

TEST(GltfLayer, MaterialVariants) {
    ASSERT_TRUE(mln_gltf_layer_register(capture, nullptr, 0) == MLN_PLUGIN_STATUS_OK);
    const auto& layer = registered->layer_types[0];
    void* instance = nullptr;

    // `model-variant` is a paint property with transitions, bound to the shader like the others.
    const auto& property = propertyNamed(layer, "model-variant");
    ASSERT_TRUE(property.type == MLN_PLUGIN_VALUE_FLOAT && !property.is_layout && property.supports_transitions &&
                property.has_minimum && property.minimum == 0 && property.has_maximum && property.maximum == 1);

    // Each vertex carries its material's color in the first variant next to its own color.
    void* mapped = createModel(layer,
                               variantTriangleGLB(R"({"material":2,"variants":[1]},{"material":1,"variants":[0]})"));
    auto bucket = layOut(layer, {{0, 0}}, {mapped}, instance);
    for (size_t vertex = 0; vertex < 3; ++vertex) {
        const float* color = variantColor(bucket, vertex);
        ASSERT_TRUE(color[0] == 0.0f && color[1] == 0.25f && color[2] == 0.5f && color[3] == 1.0f);
        ASSERT_TRUE(reinterpret_cast<const float*>(bucket.vertex_streams[0].data + vertex * vertexStride + 28)[0] ==
                    1.0f);
    }
    layer.destroy_layout(instance);
    layer.destroy_resource(mapped);

    // A primitive with no material in the first variant, or one out of range, keeps its own color there.
    for (const char* mapping : {R"({"material":2,"variants":[1]})", R"({"material":9,"variants":[0]})"}) {
        void* unmapped = createModel(layer, variantTriangleGLB(mapping));
        bucket = layOut(layer, {{0, 0}}, {unmapped}, instance);
        const float* color = variantColor(bucket, 0);
        ASSERT_TRUE(color[0] == 1.0f && color[1] == 1.0f && color[2] == 1.0f && color[3] == 1.0f);
        layer.destroy_layout(instance);
        layer.destroy_resource(unmapped);
    }

    // A model without the extension draws the same color in both.
    void* plain = createModel(layer, triangleGLB());
    bucket = layOut(layer, {{0, 0}}, {plain}, instance);
    const float* color = variantColor(bucket, 0);
    ASSERT_TRUE(color[0] == 1.0f && color[1] == 0.5f && color[2] == 0.25f && color[3] == 1.0f);
    layer.destroy_layout(instance);
    layer.destroy_resource(plain);
}

TEST(GltfLayer, NodeGraph) {
    ASSERT_TRUE(mln_gltf_layer_register(capture, nullptr, 0) == MLN_PLUGIN_STATUS_OK);
    const auto& layer = registered->layer_types[0];
    void* instance = nullptr;
    const auto drawnVertices = [&](const std::vector<uint8_t>& glb) {
        void* model = createModel(layer, glb);
        const auto bucket = layOut(layer, {{0, 0}}, {model}, instance);
        const size_t count = bucket.vertex_stream_count ? bucket.vertex_streams[0].vertex_count : 0;
        layer.destroy_layout(instance);
        layer.destroy_resource(model);
        return count;
    };

    // A node that is its own child, twice, would be drawn 2^64 times. Every node is drawn once.
    ASSERT_EQ(drawnVertices(meshGLB(R"("scene":0,"scenes":[{"nodes":[0]}],"nodes":[{"mesh":0,"children":[0,0]}],)")),
              3u);
    // A node with two parents, which glTF forbids, is drawn once too.
    ASSERT_EQ(drawnVertices(meshGLB(R"("scene":0,"scenes":[{"nodes":[0,1]}],)"
                                    R"("nodes":[{"children":[2,2]},{"children":[2]},{"mesh":0}],)")),
              3u);

    // Without a scene the roots are the nodes that are nobody's child, so a child is drawn once, under its parent.
    void* model = createModel(layer, meshGLB(R"("nodes":[{"children":[1],"translation":[2,0,0]},{"mesh":0}],)"));
    auto bucket = layOut(layer, {{0, 0}}, {model}, instance);
    ASSERT_EQ(bucket.vertex_streams[0].vertex_count, 3u);
    ASSERT_EQ(modelPosition(bucket, 0)[0], 2.0f);
    ASSERT_EQ(modelPosition(bucket, 1)[0], 3.0f);
    layer.destroy_layout(instance);
    layer.destroy_resource(model);

    // Normals transform by the inverse transpose: a non-uniform scale keeps them perpendicular to the surface, and
    // a mirroring one flips them with it.
    std::vector<uint8_t> bin = triangleBuffer();
    bin.resize(44);
    const float normal = static_cast<float>(1 / std::sqrt(2.0));
    for (int i = 0; i < 3; ++i) {
        for (const float value : {normal, normal, 0.0f}) {
            const auto offset = bin.size();
            bin.resize(offset + sizeof(value));
            std::memcpy(bin.data() + offset, &value, sizeof(value));
        }
    }
    const std::string views =
        R"("bufferViews":[{"buffer":0,"byteOffset":0,"byteLength":36},{"buffer":0,"byteOffset":36,"byteLength":6},)"
        R"({"buffer":0,"byteOffset":44,"byteLength":36}])";
    const std::string accessors = R"("accessors":[{"bufferView":0,"componentType":5126,"count":3,"type":"VEC3"},)"
                                  R"({"bufferView":1,"componentType":5123,"count":3,"type":"SCALAR"},)"
                                  R"({"bufferView":2,"componentType":5126,"count":3,"type":"VEC3"}])";
    const std::string primitive = R"("attributes":{"POSITION":0,"NORMAL":2},"indices":1)";
    model = createModel(
        layer,
        meshGLB(
            R"("nodes":[{"mesh":0,"scale":[2,1,1]},{"mesh":0,"scale":[-1,1,1]}],)", accessors, views, bin, primitive));
    bucket = layOut(layer, {{0, 0}}, {model}, instance);
    ASSERT_EQ(bucket.vertex_streams[0].vertex_count, 6u);
    // (1, 1, 0) under a scale of (2, 1, 1) is (0.5, 1, 0) normalized, where the model matrix would give (2, 1, 0).
    EXPECT_NEAR(modelNormal(bucket, 0)[0], 1 / std::sqrt(5.0), 1e-6);
    EXPECT_NEAR(modelNormal(bucket, 0)[1], 2 / std::sqrt(5.0), 1e-6);
    EXPECT_NEAR(modelNormal(bucket, 0)[2], 0, 1e-6);
    // Mirrored in x, (1, 1, 0) becomes (-1, 1, 0).
    EXPECT_NEAR(modelNormal(bucket, 3)[0], -normal, 1e-6);
    EXPECT_NEAR(modelNormal(bucket, 3)[1], normal, 1e-6);
    layer.destroy_layout(instance);
    layer.destroy_resource(model);
}

TEST(GltfLayer, HostileAssets) {
    ASSERT_TRUE(mln_gltf_layer_register(capture, nullptr, 0) == MLN_PLUGIN_STATUS_OK);
    const auto& layer = registered->layer_types[0];
    const std::string scene = R"("scene":0,"scenes":[{"nodes":[0]}],"nodes":[{"mesh":0}],)";

    // An accessor count past the data the file holds, an accessor without a buffer view, which glTF would fill
    // with zeros, and a buffer the file has no data for, all declaring a billion vertices.
    const std::string indices = R"({"bufferView":1,"componentType":5123,"count":3,"type":"SCALAR"}])";
    ASSERT_TRUE(rejected(
        layer,
        meshGLB(scene,
                R"("accessors":[{"bufferView":0,"componentType":5126,"count":1000000000,"type":"VEC3"},)" + indices)));
    ASSERT_TRUE(rejected(
        layer, meshGLB(scene, R"("accessors":[{"componentType":5126,"count":1000000000,"type":"VEC3"},)" + indices)));
    ASSERT_TRUE(rejected(layer, meshGLB(scene, triangleAccessors, triangleViews, {})));
    // Positions of the wrong type, and float indices, are not read.
    ASSERT_TRUE(rejected(
        layer,
        meshGLB(scene, R"("accessors":[{"bufferView":0,"componentType":5126,"count":4,"type":"VEC2"},)" + indices)));
    ASSERT_TRUE(rejected(layer,
                         meshGLB(scene,
                                 R"("accessors":[{"bufferView":0,"componentType":5126,"count":3,"type":"VEC3"},)"
                                 R"({"bufferView":1,"componentType":5126,"count":1,"type":"SCALAR"}])")));

    // One mesh named by enough nodes to hold more vertices than a model may.
    std::string nodes = R"("nodes":[)";
    for (int i = 0; i < 90000; ++i) nodes += i ? R"(,{"mesh":0})" : R"({"mesh":0})";
    ASSERT_TRUE(rejected(layer, meshGLB(nodes + "],")));

    // An index past the vertices drops its own triangle only, not the triangles after it.
    std::vector<uint8_t> bin = triangleBuffer();
    bin.resize(36);
    for (uint16_t index : {0, 1, 9, 0, 1, 2}) append16(bin, index);
    void* model = createModel(
        layer,
        meshGLB(
            scene,
            R"("accessors":[{"bufferView":0,"componentType":5126,"count":3,"type":"VEC3"},)"
            R"({"bufferView":1,"componentType":5123,"count":6,"type":"SCALAR"}])",
            R"("bufferViews":[{"buffer":0,"byteOffset":0,"byteLength":36},{"buffer":0,"byteOffset":36,"byteLength":12}])",
            bin));
    void* instance = nullptr;
    auto bucket = layOut(layer, {{0, 0}}, {model}, instance);
    ASSERT_EQ(bucket.index_count, 3u);
    ASSERT_EQ(modelPosition(bucket, 1)[0], 1.0f);
    ASSERT_EQ(modelPosition(bucket, 2)[1], 1.0f);
    layer.destroy_layout(instance);
    layer.destroy_resource(model);

    // A tile holds a bounded number of copies of a model: the points past the bound are not drawn.
    model = createModel(layer, triangleGLB());
    std::vector<mln_plugin_tile_point_v1> many(400000);
    for (size_t i = 0; i < many.size(); ++i) many[i] = {static_cast<int16_t>(i % 8000), static_cast<int16_t>(i / 8000)};
    bucket = layOut(layer, many, {model}, instance);
    ASSERT_GT(bucket.vertex_streams[0].vertex_count, 0u);
    ASSERT_LE(bucket.vertex_streams[0].vertex_count, size_t{1} << 20);
    layer.destroy_layout(instance);
    layer.destroy_resource(model);
}

namespace {
// The tint weight and lightening (the `a_tint_weight` attribute) of vertex `index` of a laid-out bucket.
const float* tintWeight(const mln_plugin_bucket_v1& bucket, size_t index) {
    return reinterpret_cast<const float*>(bucket.vertex_streams[0].data + index * vertexStride + 60);
}

// A triangle whose material carries `extras`, a JSON object, or none when it is empty.
std::vector<uint8_t> extrasTriangleGLB(const std::string& extras) {
    const std::string material = extras.empty() ? "" : R"(,"extras":)" + extras;
    return makeGLB(R"({"asset":{"version":"2.0"},"scene":0,"scenes":[{"nodes":[0]}],"nodes":[{"mesh":0}],)"
                   R"("meshes":[{"primitives":[{"attributes":{"POSITION":0},"indices":1,"material":0}]}],)"
                   R"("materials":[{"pbrMetallicRoughness":{"baseColorFactor":[1,1,1,1]})" +
                       material + R"(}],)" + R"("buffers":[{"byteLength":44}],)" + triangleViews + "," +
                       triangleAccessors + "}",
                   triangleBuffer());
}
} // namespace

TEST(GltfLayer, MaterialTint) {
    ASSERT_TRUE(mln_gltf_layer_register(capture, nullptr, 0) == MLN_PLUGIN_STATUS_OK);
    const auto& layer = registered->layer_types[0];
    void* instance = nullptr;

    // `model-tint` is a color paint property with transitions, transparent by default so nothing is recolored.
    const auto& property = propertyNamed(layer, "model-tint");
    ASSERT_TRUE(property.type == MLN_PLUGIN_VALUE_COLOR && !property.is_layout && property.supports_transitions &&
                property.default_value.data.color_value.a == 0);

    // A color binding takes one attribute for each endpoint and a float4 in the uniform block.
    const auto& shader = layer.shaders[0];
    const auto& binding = shader.property_bindings[shader.property_binding_count - 1];
    ASSERT_TRUE(std::string_view(binding.property_name.data, binding.property_name.size) == "model-tint" &&
                binding.encoding == MLN_PLUGIN_PROPERTY_ENCODING_COLOR &&
                binding.minimum_attribute_id != binding.maximum_attribute_id &&
                binding.maximum_attribute_id < shader.attribute_count &&
                binding.uniform_byte_offset + 16 <= shader.uniform_blocks[0].byte_size);

    // Each vertex carries its material's `extras.tint` and `extras.tintLighten`, clamped to 0...1; a boolean is all
    // or nothing.
    const std::tuple<const char*, float, float> cases[] = {
        {R"({"tint":true})", 1.0f, 0.0f},
        {R"({"tint":false})", 0.0f, 0.0f},
        {R"({"tint":0.25})", 0.25f, 0.0f},
        {R"({"tint":1})", 1.0f, 0.0f},
        {R"({"tint":4})", 1.0f, 0.0f},
        {R"({"tint":-1})", 0.0f, 0.0f},
        {R"({"tint":"yes"})", 0.0f, 0.0f},
        {R"({"tint":true,"tintLighten":0.5})", 1.0f, 0.5f},
        {R"({"tint":true,"tintLighten":2})", 1.0f, 1.0f},
        {R"({"other":1})", 0.0f, 0.0f},
        {"", 0.0f, 0.0f},
    };
    for (const auto& [extras, weight, lighten] : cases) {
        void* model = createModel(layer, extrasTriangleGLB(extras));
        const auto bucket = layOut(layer, {{0, 0}}, {model}, instance);
        for (size_t vertex = 0; vertex < 3; ++vertex) {
            ASSERT_EQ(tintWeight(bucket, vertex)[0], weight) << extras;
            ASSERT_EQ(tintWeight(bucket, vertex)[1], lighten) << extras;
        }
        layer.destroy_layout(instance);
        layer.destroy_resource(model);
    }
}
