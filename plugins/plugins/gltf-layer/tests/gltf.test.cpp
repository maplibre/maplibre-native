#include "gltf_layer.hpp"
#include <gtest/gtest.h>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <set>
#include <string>
#include <string_view>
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

// The mesh-space position (the `model` attribute) of vertex `index` of a laid-out bucket.
const float* modelPosition(const mln_plugin_bucket_v1& bucket, size_t index) {
    return reinterpret_cast<const float*>(bucket.vertex_streams[0].data + index * 48 + 4);
}

// The mesh-space normal of vertex `index` of a laid-out bucket.
const float* modelNormal(const mln_plugin_bucket_v1& bucket, size_t index) {
    return reinterpret_cast<const float*>(bucket.vertex_streams[0].data + index * 48 + 16);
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

mln_plugin_property_value_v1 materialColors(std::string_view json) {
    mln_plugin_property_value_v1 property{};
    property.struct_size = sizeof(property);
    property.name = {"model-material-colors", 21};
    property.value.struct_size = sizeof(property.value);
    property.value.type = MLN_PLUGIN_VALUE_STRING;
    property.value.data.string_value = {json.data(), json.size()};
    return property;
}

// Lays out one feature per entry of `models`, all at `points`, with feature indices from `firstIndex`. A feature's
// `model-material-colors` is the entry of `colors` at its index, when there is one.
mln_plugin_bucket_v1 layOut(const mln_plugin_layer_type_v1& layer,
                            const std::vector<mln_plugin_tile_point_v1>& points,
                            const std::vector<void*>& models,
                            void*& instance,
                            uint64_t firstIndex = 3,
                            const std::vector<std::string>& colors = {}) {
    mln_plugin_layout_context_v1 context{};
    context.struct_size = sizeof(context);
    context.extent = 8192;
    instance = nullptr;
    EXPECT_EQ(layer.create_layout(&context, &instance), MLN_PLUGIN_STATUS_OK);
    for (size_t i = 0; i < models.size(); ++i) {
        std::vector<mln_plugin_property_value_v1> properties{modelURL(models[i])};
        if (i < colors.size()) properties.push_back(materialColors(colors[i]));
        mln_plugin_feature_v1 feature{};
        feature.struct_size = sizeof(feature);
        feature.geometry_type = MLN_PLUGIN_GEOMETRY_POINT;
        feature.feature_index = firstIndex + i;
        feature.points = points.data();
        feature.point_count = points.size();
        feature.layout_properties = properties.data();
        feature.layout_property_count = properties.size();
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
    constexpr uint32_t backends = MLN_PLUGIN_BACKEND_OPENGL | MLN_PLUGIN_BACKEND_VULKAN | MLN_PLUGIN_BACKEND_METAL;
    ASSERT_TRUE(layer.backend_mask == backends && layer.enable_near_clipped_matrix);
    ASSERT_TRUE(layer.create_resource && layer.destroy_resource);

    // `model-url` is the .glb file a feature is drawn as, a layout property. `model-occlusion` is a paint property
    // for the whole layer: it picks the draw passes, so it takes camera expressions only.
    ASSERT_TRUE(std::string_view(layer.properties[0].name.data, layer.properties[0].name.size) == "model-url" &&
                layer.properties[0].type == MLN_PLUGIN_VALUE_RESOURCE && layer.properties[0].is_layout &&
                (layer.properties[0].expression_capabilities & MLN_PLUGIN_EXPRESSION_FEATURE));
    ASSERT_TRUE(std::string_view(layer.properties[2].name.data, layer.properties[2].name.size) == "model-occlusion" &&
                layer.properties[2].type == MLN_PLUGIN_VALUE_BOOLEAN && !layer.properties[2].is_layout &&
                layer.properties[2].expression_capabilities == MLN_PLUGIN_EXPRESSION_CAMERA &&
                !layer.properties[2].supports_transitions);

    // A 3D layer with a depth and a color pass, and an overlay pass, chosen per frame.
    ASSERT_TRUE(layer.is_3d && layer.draw_pass_count == 3 && layer.evaluate_layer);
    ASSERT_TRUE(!layer.draw_passes[0].color_write && layer.draw_passes[0].depth_write &&
                layer.draw_passes[1].stencil_dedup && !layer.draw_passes[2].depth_test);
    // Every pass culls back faces, as glTF does for a material that is not double sided.
    for (size_t i = 0; i < layer.draw_pass_count; ++i) ASSERT_EQ(layer.draw_passes[i].cull, MLN_PLUGIN_CULL_BACK_CCW);
    // An occluded layer: the depth then color passes, whatever its opacity, as a material may be translucent even when
    // the layer is not. Without occlusion: the overlay pass only. Transparent: nothing.
    ASSERT_EQ(enabledPasses(layer, {cameraNumber("model-opacity", 1), cameraBoolean("model-occlusion", true)}), 0b011u);
    ASSERT_EQ(enabledPasses(layer, {cameraNumber("model-opacity", 0.5f), cameraBoolean("model-occlusion", true)}),
              0b011u);
    ASSERT_EQ(enabledPasses(layer, {cameraBoolean("model-occlusion", true)}), 0b011u);
    ASSERT_EQ(enabledPasses(layer, {cameraNumber("model-opacity", 0.5f), cameraBoolean("model-occlusion", false)}),
              0b100u);
    ASSERT_EQ(enabledPasses(layer, {cameraNumber("model-opacity", 0), cameraBoolean("model-occlusion", true)}), 0u);

    const auto& shader = layer.shaders[0];
    // `model-material-colors` is a string layout property, evaluated per feature like `model-url`.
    ASSERT_TRUE(std::string_view(layer.properties[1].name.data, layer.properties[1].name.size) ==
                    "model-material-colors" &&
                layer.properties[1].type == MLN_PLUGIN_VALUE_STRING && layer.properties[1].is_layout &&
                (layer.properties[1].expression_capabilities & MLN_PLUGIN_EXPRESSION_FEATURE) &&
                !layer.properties[1].supports_transitions);

    // Every paint property but `model-occlusion` is bound to the shader, and the binding offsets stay inside the
    // uniform block.
    ASSERT_TRUE(shader.property_binding_count + 3 == layer.property_count);
    // A source for each backend the layer type declares.
    uint32_t sourceBackends = 0;
    for (size_t i = 0; i < shader.source_count; ++i) sourceBackends |= shader.sources[i].backend;
    ASSERT_TRUE(sourceBackends == backends);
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
    ASSERT_TRUE(bucket.vertex_streams[0].stride == 48);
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
    // The style's light reaches the shader after the property bindings: the direction towards it, normalized, and its
    // color decoded from sRGB to linear. The host's direction is the one fill extrusions take, whose horizontal part
    // points away from the light, so it is turned around. A light without a direction shines straight down.
    const auto expectLight = [&](std::array<float, 3> direction,
                                 std::array<float, 3> color,
                                 std::array<float, 8> expected,
                                 const char* name) {
        std::copy(direction.begin(), direction.end(), uniformContext.light_direction);
        std::copy(color.begin(), color.end(), uniformContext.light_color);
        ASSERT_EQ(layer.update_uniform_block(&uniformContext, 0, output.data(), output.size()), MLN_PLUGIN_STATUS_OK);
        const float* floats = reinterpret_cast<const float*>(output.data()) + 32;
        for (size_t i = 0; i < expected.size(); ++i)
            EXPECT_NEAR(floats[i], expected[i], 1e-4f) << name << " [" << i << "]";
    };
    expectLight({3, 0, 4}, {1, 0.5f, 0}, {-0.6f, 0, 0.8f, 0, 1, 0.21404f, 0, 0}, "light");
    expectLight({0, 2, 0}, {1, 1, 1}, {0, -1, 0, 0, 1, 1, 1, 0}, "light at the horizon");
    expectLight({0, 0, 0}, {1, 1, 1}, {0, 0, 1, 0, 1, 1, 1, 0}, "no direction");
    expectLight({std::nanf(""), 0, 1}, {1, 1, 1}, {0, 0, 1, 0, 1, 1, 1, 0}, "NaN direction");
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
        const float* color = reinterpret_cast<const float*>(bucket.vertex_streams[0].data + range.first_vertex * 48 +
                                                            28);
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
    // The plugin implements KHR_materials_unlit, so a model that requires it is drawable too.
    void* required = createModel(layer,
                                 triangleGLB("1,1,1,1",
                                             R"("extensionsUsed":["KHR_materials_unlit"],)"
                                             R"("extensionsRequired":["KHR_materials_unlit"],)"));
    layer.destroy_resource(required);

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
    // Mirroring also turns the triangle inside out, so two of its corners swap: both copies wind counterclockwise
    // seen from +z, as the source triangle does, and cull alike.
    ASSERT_EQ(bucket.index_count, 6u);
    const auto windingZ = [&](size_t first) {
        const float* a = modelPosition(bucket, bucket.indices[first]);
        const float* b = modelPosition(bucket, bucket.indices[first + 1]);
        const float* c = modelPosition(bucket, bucket.indices[first + 2]);
        return (b[0] - a[0]) * (c[1] - a[1]) - (b[1] - a[1]) * (c[0] - a[0]);
    };
    EXPECT_GT(windingZ(0), 0.0f);
    EXPECT_GT(windingZ(3), 0.0f);
    layer.destroy_layout(instance);
    layer.destroy_resource(model);

    // A rotation that is not a unit quaternion is normalized rather than scaling and shearing the model: [0, 0, 1, 1]
    // is a quarter turn about z, which takes (1, 0, 0) to (0, 1, 0).
    model = createModel(layer, meshGLB(R"("nodes":[{"mesh":0,"rotation":[0,0,1,1]}],)"));
    bucket = layOut(layer, {{0, 0}}, {model}, instance);
    EXPECT_NEAR(modelPosition(bucket, 1)[0], 0, 1e-6);
    EXPECT_NEAR(modelPosition(bucket, 1)[1], 1, 1e-6);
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
// The linear color (the `color` attribute) of vertex `index` of a laid-out bucket.
const float* vertexColor(const mln_plugin_bucket_v1& bucket, size_t index) {
    return reinterpret_cast<const float*>(bucket.vertex_streams[0].data + index * 48 + 28);
}

// Two triangles of one mesh: the first with the material "body", the second with an unnamed material.
std::vector<uint8_t> namedMaterialsGLB() {
    return makeGLB(R"({"asset":{"version":"2.0"},"scene":0,"scenes":[{"nodes":[0]}],"nodes":[{"mesh":0}],)"
                   R"("meshes":[{"primitives":[{"attributes":{"POSITION":0},"indices":1,"material":0},)"
                   R"({"attributes":{"POSITION":0},"indices":1,"material":1}]}],)"
                   R"("materials":[{"name":"body","pbrMetallicRoughness":{"baseColorFactor":[1,0.5,0.25,1]}},)"
                   R"({"pbrMetallicRoughness":{"baseColorFactor":[0.2,0.2,0.2,1]}}],)"
                   R"("buffers":[{"byteLength":44}],)" +
                       std::string(triangleViews) + "," + triangleAccessors + "}",
                   triangleBuffer());
}

// The colors of the "body" triangle and of the unnamed one when a feature's `model-material-colors` is `json`.
std::pair<std::vector<float>, std::vector<float>> layOutColors(const mln_plugin_layer_type_v1& layer,
                                                               void* model,
                                                               const std::string& json) {
    void* instance = nullptr;
    const auto bucket = layOut(layer, {{0, 0}}, {model}, instance, 3, {json});
    EXPECT_EQ(bucket.vertex_streams[0].vertex_count, 6u);
    std::pair<std::vector<float>, std::vector<float>> result{{vertexColor(bucket, 0), vertexColor(bucket, 0) + 4},
                                                             {vertexColor(bucket, 3), vertexColor(bucket, 3) + 4}};
    layer.destroy_layout(instance);
    return result;
}

void expectColor(const std::vector<float>& actual, const std::vector<float>& expected, const std::string& json) {
    ASSERT_EQ(actual.size(), expected.size());
    for (size_t c = 0; c < expected.size(); ++c) EXPECT_NEAR(actual[c], expected[c], 1e-4f) << json << " [" << c << "]";
}
} // namespace

TEST(GltfLayer, MaterialColors) {
    ASSERT_TRUE(mln_gltf_layer_register(capture, nullptr, 0) == MLN_PLUGIN_STATUS_OK);
    const auto& layer = registered->layer_types[0];
    void* model = createModel(layer, namedMaterialsGLB());
    const std::vector<float> body{1, 0.5f, 0.25f, 1};
    const std::vector<float> unnamed{0.2f, 0.2f, 0.2f, 1};

    // The named material takes the color, decoded from sRGB to linear as the base colors are; `mix` is how far, 1
    // by default; a fourth component replaces the alpha as well. The unnamed material keeps its own color.
    const std::pair<std::string, std::vector<float>> recolored[] = {
        {"", body},
        {R"({"body":{"color":[1,1,1]}})", {1, 1, 1, 1}},
        {R"({"body":{"color":[0.5,0,0]}})", {0.21404f, 0, 0, 1}},
        {R"({"body":{"color":[0,0,0],"mix":0.5}})", {0.5f, 0.25f, 0.125f, 1}},
        {R"({"body":{"color":[0,0,0,0.25]}})", {0, 0, 0, 0.25f}},
        // Out of range numbers are clamped.
        {R"({"body":{"color":[2,-1,0],"mix":4}})", {1, 0, 0, 1}},
        // Other materials, unknown names and entries of another shape are ignored.
        {R"({"trim":{"color":[0,0,0]}})", body},
        // An empty name matches no material, not every unnamed one.
        {R"({"":{"color":[0,0,0]}})", body},
        {R"({"body":{"color":[0,0]}})", body},
        {R"({"body":{"color":[0,0,"0"]}})", body},
        {R"({"body":{"color":[0,0,0],"mix":"1"}})", body},
        {R"({"body":{"mix":1}})", body},
        {R"({"body":[0,0,0]})", body},
        // An entry with a floor and no color keeps the material's color, whatever its `mix`.
        {R"({"body":{"floor":0.5}})", body},
        {R"({"body":{"mix":0.5,"floor":0.5}})", body},
        // So is a value that is not a JSON object.
        {R"([{"body":{"color":[0,0,0]}}])", body},
        {R"({"body":{"color":[0,0,0]})", body},
        {"not json", body},
    };
    for (const auto& [json, expected] : recolored) {
        const auto [bodyColor, unnamedColor] = layOutColors(layer, model, json);
        expectColor(bodyColor, expected, json);
        expectColor(unnamedColor, unnamed, json);
    }

    // Features of one tile each take their own colors.
    void* instance = nullptr;
    const auto bucket = layOut(layer,
                               {{0, 0}},
                               {model, model, model},
                               instance,
                               3,
                               {R"({"body":{"color":[1,1,1]}})", "", R"({"body":{"color":[0,0,0]}})"});
    ASSERT_EQ(bucket.vertex_streams[0].vertex_count, 18u);
    expectColor({vertexColor(bucket, 0), vertexColor(bucket, 0) + 4}, {1, 1, 1, 1}, "first");
    expectColor({vertexColor(bucket, 6), vertexColor(bucket, 6) + 4}, body, "second");
    expectColor({vertexColor(bucket, 12), vertexColor(bucket, 12) + 4}, {0, 0, 0, 1}, "third");
    layer.destroy_layout(instance);

    // A deeply nested value, which usually comes from feature properties, is parsed without recursing on the tile
    // worker's stack, and ignored as any other value that is not an object of colors.
    const std::string nested = std::string(1000000, '[') + std::string(1000000, ']');
    const auto [bodyColor, unnamedColor] = layOutColors(layer, model, nested);
    expectColor(bodyColor, body, "nested");
    expectColor(unnamedColor, unnamed, "nested");
    layer.destroy_resource(model);
}

namespace {
// The shade floor (the `shade` attribute) of vertex `index` of a laid-out bucket.
float vertexShade(const mln_plugin_bucket_v1& bucket, size_t index) {
    return *reinterpret_cast<const float*>(bucket.vertex_streams[0].data + index * 48 + 44);
}

// The shade floor of the "body" triangle of `glb` when a feature's `model-material-colors` is `json`.
float layOutShade(const mln_plugin_layer_type_v1& layer, const std::vector<uint8_t>& glb, const std::string& json) {
    void* model = createModel(layer, glb);
    void* instance = nullptr;
    const auto bucket = layOut(layer, {{0, 0}}, {model}, instance, 3, {json});
    const float shade = vertexShade(bucket, 0);
    layer.destroy_layout(instance);
    layer.destroy_resource(model);
    return shade;
}
} // namespace

TEST(GltfLayer, ShadeFloors) {
    ASSERT_TRUE(mln_gltf_layer_register(capture, nullptr, 0) == MLN_PLUGIN_STATUS_OK);
    const auto& layer = registered->layer_types[0];
    const auto lit = namedMaterialsGLB();
    const auto unlit = makeGLB(
        R"({"asset":{"version":"2.0"},"extensionsUsed":["KHR_materials_unlit"],"scene":0,"scenes":[{"nodes":[0]}],)"
        R"("nodes":[{"mesh":0}],"meshes":[{"primitives":[{"attributes":{"POSITION":0},"indices":1,"material":0}]}],)"
        R"("materials":[{"name":"body","extensions":{"KHR_materials_unlit":{}}}],"buffers":[{"byteLength":44}],)" +
            std::string(triangleViews) + "," + triangleAccessors + "}",
        triangleBuffer());

    // A lit material is shaded down to the default floor, unless its entry gives its own, clamped as `mix` is.
    EXPECT_NEAR(layOutShade(layer, lit, ""), 0.32f, 1e-6f);
    EXPECT_NEAR(layOutShade(layer, lit, R"({"body":{"color":[0,0,0]}})"), 0.32f, 1e-6f);
    EXPECT_NEAR(layOutShade(layer, lit, R"({"body":{"color":[0,0,0],"floor":0.58}})"), 0.58f, 1e-6f);
    EXPECT_NEAR(layOutShade(layer, lit, R"({"body":{"color":[0,0,0],"floor":2}})"), 1.0f, 1e-6f);
    // An entry with a floor that is not a number is ignored whole, as one with a bad `mix` is.
    EXPECT_NEAR(layOutShade(layer, lit, R"({"body":{"color":[0,0,0],"floor":"1"}})"), 0.32f, 1e-6f);
    // A floor needs no color, but a color of the wrong shape still voids the entry.
    EXPECT_NEAR(layOutShade(layer, lit, R"({"body":{"floor":0.58}})"), 0.58f, 1e-6f);
    EXPECT_NEAR(layOutShade(layer, lit, R"({"body":{"color":"red","floor":0.58}})"), 0.32f, 1e-6f);
    // An unlit material is not shaded, whatever floor its entry gives.
    EXPECT_NEAR(layOutShade(layer, unlit, ""), 1.0f, 1e-6f);
    EXPECT_NEAR(layOutShade(layer, unlit, R"({"body":{"color":[0,0,0],"floor":0.1}})"), 1.0f, 1e-6f);
}

namespace {
// The triangle of triangleGLB with the material `material`, a glTF material object.
std::vector<uint8_t> materialGLB(const std::string& material) {
    return makeGLB(R"({"asset":{"version":"2.0"},"scene":0,"scenes":[{"nodes":[0]}],"nodes":[{"mesh":0}],)"
                   R"("meshes":[{"primitives":[{"attributes":{"POSITION":0},"indices":1,"material":0}]}],)"
                   R"("materials":[)" +
                       material + R"(],"buffers":[{"byteLength":44}],)" + triangleViews + "," + triangleAccessors + "}",
                   triangleBuffer());
}

void appendFloat(std::vector<uint8_t>& out, float value) {
    const auto offset = out.size();
    out.resize(offset + sizeof(value));
    std::memcpy(out.data() + offset, &value, sizeof(value));
}

// One mesh of `primitives` primitives, the first drawing the triangle of triangleGLB and every other one reading the
// POSITION accessor `positions` and the index accessor `indices`, whose buffer views `views` are in `bin` after the
// triangle's.
std::vector<uint8_t> manyPrimitivesGLB(size_t primitives,
                                       std::vector<uint8_t> bin,
                                       const std::string& positions,
                                       const std::string& indices,
                                       const std::string& views) {
    // meshGLB wraps the primitive in braces, so the list goes without the outer two.
    std::string list = R"("attributes":{"POSITION":0},"indices":1)";
    for (size_t i = 1; i < primitives; ++i) list += R"(},{"attributes":{"POSITION":2},"indices":3)";
    return meshGLB(R"("scene":0,"scenes":[{"nodes":[0]}],"nodes":[{"mesh":0}],)",
                   R"("accessors":[{"bufferView":0,"componentType":5126,"count":3,"type":"VEC3"},)"
                   R"({"bufferView":1,"componentType":5123,"count":3,"type":"SCALAR"},)" +
                       positions + "," + indices + "]",
                   R"("bufferViews":[{"buffer":0,"byteOffset":0,"byteLength":36},)"
                   R"({"buffer":0,"byteOffset":36,"byteLength":6},)" +
                       views + "]",
                   std::move(bin),
                   list);
}
} // namespace

TEST(GltfLayer, UnreadableAttributes) {
    ASSERT_TRUE(mln_gltf_layer_register(capture, nullptr, 0) == MLN_PLUGIN_STATUS_OK);
    const auto& layer = registered->layer_types[0];

    // A primitive whose positions are not finite would reach the GPU as is, so it is not drawn, and the other
    // primitives are.
    {
        std::vector<uint8_t> bin = triangleBuffer();
        bin.resize(44);
        for (int i = 0; i < 1000; ++i) {
            for (const float value : {0.0f, 0.0f, i == 999 ? std::nanf("") : 0.0f}) appendFloat(bin, value);
        }
        for (uint16_t index : {0, 1, 2}) append16(bin, index);
        void* model = createModel(
            layer,
            manyPrimitivesGLB(2,
                              bin,
                              R"({"bufferView":2,"componentType":5126,"count":1000,"type":"VEC3"})",
                              R"({"bufferView":3,"componentType":5123,"count":3,"type":"SCALAR"})",
                              R"({"buffer":0,"byteOffset":44,"byteLength":12000},)"
                              R"({"buffer":0,"byteOffset":12044,"byteLength":6})"));
        void* instance = nullptr;
        const auto bucket = layOut(layer, {{0, 0}}, {model}, instance);
        ASSERT_EQ(bucket.vertex_streams[0].vertex_count, 3u);
        layer.destroy_layout(instance);
        layer.destroy_resource(model);
    }

    // A zero normal, which an unlit material may hold as it needs none, has no direction to normalize, so it points
    // up as a missing one does rather than reaching the shader as NaN.
    {
        std::vector<uint8_t> bin = triangleBuffer();
        bin.resize(44);
        for (int i = 0; i < 9; ++i) appendFloat(bin, 0.0f);
        void* model = createModel(
            layer,
            meshGLB(R"("scene":0,"scenes":[{"nodes":[0]}],"nodes":[{"mesh":0}],)",
                    R"("accessors":[{"bufferView":0,"componentType":5126,"count":3,"type":"VEC3"},)"
                    R"({"bufferView":1,"componentType":5123,"count":3,"type":"SCALAR"},)"
                    R"({"bufferView":2,"componentType":5126,"count":3,"type":"VEC3"}])",
                    R"("bufferViews":[{"buffer":0,"byteOffset":0,"byteLength":36},)"
                    R"({"buffer":0,"byteOffset":36,"byteLength":6},{"buffer":0,"byteOffset":44,"byteLength":36}])",
                    bin,
                    R"("attributes":{"POSITION":0,"NORMAL":2},"indices":1)"));
        void* instance = nullptr;
        const auto bucket = layOut(layer, {{0, 0}}, {model}, instance);
        ASSERT_EQ(bucket.vertex_streams[0].vertex_count, 3u);
        for (size_t vertex = 0; vertex < 3; ++vertex) {
            const float* normal = modelNormal(bucket, vertex);
            EXPECT_EQ(normal[0], 0.0f);
            EXPECT_EQ(normal[1], 1.0f);
            EXPECT_EQ(normal[2], 0.0f);
        }
        layer.destroy_layout(instance);
        layer.destroy_resource(model);
    }

    // Positions of a component type no glTF attribute uses, here unsigned int, are not read.
    ASSERT_TRUE(rejected(layer,
                         meshGLB(R"("scene":0,"scenes":[{"nodes":[0]}],"nodes":[{"mesh":0}],)",
                                 R"("accessors":[{"bufferView":0,"componentType":5125,"count":3,"type":"VEC3"},)"
                                 R"({"bufferView":1,"componentType":5123,"count":3,"type":"SCALAR"}])")));
}

TEST(GltfLayer, ParseBudgets) {
    ASSERT_TRUE(mln_gltf_layer_register(capture, nullptr, 0) == MLN_PLUGIN_STATUS_OK);
    const auto& layer = registered->layer_types[0];

    // Many primitives share one index accessor whose every triangle points past a one-vertex POSITION accessor. The
    // triangles are dropped, but they were read, so they count toward the bound: the model is refused rather than
    // read for ever, though it draws one triangle.
    {
        std::vector<uint8_t> bin = triangleBuffer();
        bin.resize(44);
        for (const float value : {0.0f, 0.0f, 0.0f}) appendFloat(bin, value);
        for (int i = 0; i < 3000; ++i) append16(bin, 9);
        const auto glb = manyPrimitivesGLB(1000,
                                           bin,
                                           R"({"bufferView":2,"componentType":5126,"count":1,"type":"VEC3"})",
                                           R"({"bufferView":3,"componentType":5123,"count":3000,"type":"SCALAR"})",
                                           R"({"buffer":0,"byteOffset":44,"byteLength":12},)"
                                           R"({"buffer":0,"byteOffset":56,"byteLength":6000})");
        ASSERT_TRUE(rejected(layer, glb));
    }

    // The same for vertices: a primitive whose positions are not finite is not drawn, but the vertices it read
    // count all the same.
    {
        std::vector<uint8_t> bin = triangleBuffer();
        bin.resize(44);
        for (int i = 0; i < 1000; ++i) {
            for (const float value : {0.0f, 0.0f, i == 999 ? std::nanf("") : 0.0f}) appendFloat(bin, value);
        }
        for (uint16_t index : {0, 1, 2}) append16(bin, index);
        const std::string positions = R"({"bufferView":2,"componentType":5126,"count":1000,"type":"VEC3"})";
        const std::string indices = R"({"bufferView":3,"componentType":5123,"count":3,"type":"SCALAR"})";
        const std::string views = R"({"buffer":0,"byteOffset":44,"byteLength":12000},)"
                                  R"({"buffer":0,"byteOffset":12044,"byteLength":6})";
        ASSERT_TRUE(rejected(layer, manyPrimitivesGLB(300, bin, positions, indices, views)));
    }
}

TEST(GltfLayer, TileBudget) {
    ASSERT_TRUE(mln_gltf_layer_register(capture, nullptr, 0) == MLN_PLUGIN_STATUS_OK);
    const auto& layer = registered->layer_types[0];

    // A model whose triangles come back to vertices an earlier 16-bit segment already holds re-emits them: here
    // every triangle emits three, so one copy emits far more vertices than the model has. The tile's bound counts
    // what is emitted, and a copy that would cross it is not drawn at all.
    constexpr uint32_t vertexCount = 3 * 65535;
    constexpr uint32_t triangleCount = 360000;
    std::vector<uint8_t> bin;
    for (uint32_t i = 0; i < vertexCount; ++i) {
        for (const float value : {static_cast<float>(i % 3 == 1), static_cast<float>(i % 3 == 2), 0.0f}) {
            appendFloat(bin, value);
        }
    }
    for (uint32_t triangle = 0; triangle < triangleCount; ++triangle) {
        for (uint32_t corner = 0; corner < 3; ++corner) append32(bin, (3 * triangle + corner) % vertexCount);
    }
    const std::string accessors = R"("accessors":[{"bufferView":0,"componentType":5126,"count":)" +
                                  std::to_string(vertexCount) + R"(,"type":"VEC3"},)" +
                                  R"({"bufferView":1,"componentType":5125,"count":)" +
                                  std::to_string(3 * triangleCount) + R"(,"type":"SCALAR"}])";
    const std::string views = R"("bufferViews":[{"buffer":0,"byteOffset":0,"byteLength":)" +
                              std::to_string(12 * vertexCount) + R"(},{"buffer":0,"byteOffset":)" +
                              std::to_string(12 * vertexCount) + R"(,"byteLength":)" +
                              std::to_string(12 * triangleCount) + "}]";
    void* model = createModel(
        layer, meshGLB(R"("scene":0,"scenes":[{"nodes":[0]}],"nodes":[{"mesh":0}],)", accessors, views, bin));
    void* instance = nullptr;
    auto bucket = layOut(layer, {{0, 0}, {1, 1}}, {model}, instance);
    ASSERT_EQ(bucket.vertex_stream_count, 0u);
    ASSERT_EQ(bucket.index_count, 0u);
    ASSERT_EQ(bucket.drawable_count, 0u);
    layer.destroy_layout(instance);
    layer.destroy_resource(model);

    // A copy that fits is drawn whole, and the copies after the one that does not are not drawn: the bucket holds
    // whole copies of the triangle only.
    model = createModel(layer, triangleGLB());
    std::vector<mln_plugin_tile_point_v1> many(400000);
    for (size_t i = 0; i < many.size(); ++i) many[i] = {static_cast<int16_t>(i % 8000), static_cast<int16_t>(i / 8000)};
    bucket = layOut(layer, many, {model}, instance);
    ASSERT_EQ(bucket.vertex_streams[0].vertex_count % 3, 0u);
    ASSERT_EQ(bucket.index_count, bucket.vertex_streams[0].vertex_count);
    ASSERT_LE(bucket.vertex_streams[0].vertex_count, size_t{1} << 20);
    layer.destroy_layout(instance);
    layer.destroy_resource(model);
}

TEST(GltfLayer, AlphaModes) {
    ASSERT_TRUE(mln_gltf_layer_register(capture, nullptr, 0) == MLN_PLUGIN_STATUS_OK);
    const auto& layer = registered->layer_types[0];
    // The alpha a laid-out triangle of `material` has.
    const auto alpha = [&](const std::string& material) {
        void* model = createModel(layer, materialGLB(material));
        void* instance = nullptr;
        const auto bucket = layOut(layer, {{0, 0}}, {model}, instance);
        const float result = vertexColor(bucket, 0)[3];
        layer.destroy_layout(instance);
        layer.destroy_resource(model);
        return result;
    };
    const std::string color = R"("pbrMetallicRoughness":{"baseColorFactor":[1,1,1,0.4]})";
    // OPAQUE, the default, ignores the alpha of the base color, as glTF has it; BLEND keeps it; MASK draws the
    // primitive opaque when the alpha reaches the cutoff, 0.5 by default, and not at all below it.
    EXPECT_EQ(alpha("{" + color + "}"), 1.0f);
    EXPECT_EQ(alpha("{" + color + R"(,"alphaMode":"OPAQUE"})"), 1.0f);
    EXPECT_NEAR(alpha("{" + color + R"(,"alphaMode":"BLEND"})"), 0.4f, 1e-6);
    EXPECT_EQ(alpha("{" + color + R"(,"alphaMode":"MASK","alphaCutoff":0.3})"), 1.0f);
    ASSERT_TRUE(rejected(layer, materialGLB("{" + color + R"(,"alphaMode":"MASK"})")));
}

TEST(GltfLayer, DoubleSided) {
    ASSERT_TRUE(mln_gltf_layer_register(capture, nullptr, 0) == MLN_PLUGIN_STATUS_OK);
    const auto& layer = registered->layer_types[0];
    void* instance = nullptr;
    const auto windingZ = [](const mln_plugin_bucket_v1& bucket, size_t first) {
        const float* a = modelPosition(bucket, bucket.indices[first]);
        const float* b = modelPosition(bucket, bucket.indices[first + 1]);
        const float* c = modelPosition(bucket, bucket.indices[first + 2]);
        return (b[0] - a[0]) * (c[1] - a[1]) - (b[1] - a[1]) * (c[0] - a[0]);
    };

    // A material that is not double sided is drawn once, and its back is culled.
    void* model = createModel(layer, materialGLB("{}"));
    auto bucket = layOut(layer, {{0, 0}}, {model}, instance);
    ASSERT_EQ(bucket.vertex_streams[0].vertex_count, 3u);
    ASSERT_EQ(bucket.index_count, 3u);
    layer.destroy_layout(instance);
    layer.destroy_resource(model);

    // A double-sided one is drawn turned around as well: its winding is reversed, so its back passes the culling, and
    // its normals are negated, so its back is lit as its front is.
    model = createModel(layer, materialGLB(R"({"doubleSided":true})"));
    bucket = layOut(layer, {{0, 0}}, {model}, instance);
    ASSERT_EQ(bucket.vertex_streams[0].vertex_count, 6u);
    ASSERT_EQ(bucket.index_count, 6u);
    EXPECT_GT(windingZ(bucket, 0), 0.0f);
    EXPECT_LT(windingZ(bucket, 3), 0.0f);
    // The back triangle's corners are the front one's, in reverse, each in the same place and facing the other way.
    const size_t reversed[3] = {0, 2, 1};
    for (size_t corner = 0; corner < 3; ++corner) {
        const auto back = bucket.indices[3 + corner];
        const auto front = bucket.indices[reversed[corner]];
        for (size_t axis = 0; axis < 3; ++axis) {
            EXPECT_EQ(modelPosition(bucket, back)[axis], modelPosition(bucket, front)[axis]);
            EXPECT_EQ(modelNormal(bucket, back)[axis], -modelNormal(bucket, front)[axis]);
        }
    }
    layer.destroy_layout(instance);
    layer.destroy_resource(model);
}

TEST(GltfLayer, StillImage) {
    ASSERT_TRUE(mln_gltf_layer_register(capture, nullptr, 0) == MLN_PLUGIN_STATUS_OK);
    const auto& layer = registered->layer_types[0];
    void* model = createModel(layer, triangleGLB());
    // The copies of the triangle drawn at a point inside the tile and at two in the buffer around it.
    const auto drawnCopies = [&](uint8_t stillImage) {
        mln_plugin_layout_context_v1 context{};
        context.struct_size = sizeof(context);
        context.extent = 8192;
        context.still_image = stillImage;
        void* instance = nullptr;
        EXPECT_EQ(layer.create_layout(&context, &instance), MLN_PLUGIN_STATUS_OK);
        const std::vector<mln_plugin_property_value_v1> properties{modelURL(model)};
        const std::vector<mln_plugin_tile_point_v1> points{{10, 10}, {-1, 0}, {8192, 8200}};
        mln_plugin_feature_v1 feature{};
        feature.struct_size = sizeof(feature);
        feature.geometry_type = MLN_PLUGIN_GEOMETRY_POINT;
        feature.points = points.data();
        feature.point_count = points.size();
        feature.layout_properties = properties.data();
        feature.layout_property_count = properties.size();
        EXPECT_EQ(layer.layout_feature(instance, &feature), MLN_PLUGIN_STATUS_OK);
        mln_plugin_bucket_v1 bucket{};
        bucket.struct_size = sizeof(bucket);
        EXPECT_EQ(layer.finish_layout(instance, &bucket), MLN_PLUGIN_STATUS_OK);
        const size_t copies = bucket.index_count / 3;
        layer.destroy_layout(instance);
        return copies;
    };
    // A continuous map draws a point only from the tile that holds it, as its neighbours draw the rest. A still image
    // or a single tile draws the buffer too, so a model just across the tile edge is not cut off at the seam.
    EXPECT_EQ(drawnCopies(0), 1u);
    EXPECT_EQ(drawnCopies(1), 3u);
    layer.destroy_resource(model);
}
