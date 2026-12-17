#import <MapLibre.h>
#import <XCTest/XCTest.h>

#if MLN_WITH_PLUGINS
#include <mln/plugin/plugin_api.h>

// A layer type with metadata only: these tests create layers but draw none.
static mln_plugin_status MLNTestCreateLayout(const mln_plugin_layout_context_v1 *context,
                                             void **layout) {
  return MLN_PLUGIN_STATUS_CALLBACK_ERROR;
}

static mln_plugin_status MLNTestLayoutFeature(void *layout, const mln_plugin_feature_v1 *feature) {
  return MLN_PLUGIN_STATUS_OK;
}

static mln_plugin_status MLNTestFinishLayout(void *layout, mln_plugin_bucket_v1 *bucket) {
  return MLN_PLUGIN_STATUS_OK;
}

static void MLNTestDestroyLayout(void *layout) {}

static NSString *const MLNTestLayerType = @"test.plugin-type-layer";

static void MLNRegisterTestLayerType(void) {
  static dispatch_once_t once;
  dispatch_once(&once, ^{
    static mln_plugin_property_descriptor_v1 properties[2];
    properties[0] = (mln_plugin_property_descriptor_v1){
        .struct_size = sizeof(mln_plugin_property_descriptor_v1),
        .name = {"test-scale", 10},
        .type = MLN_PLUGIN_VALUE_FLOAT,
        .default_value = {sizeof(mln_plugin_value), MLN_PLUGIN_VALUE_FLOAT, {.float_value = 1}},
        .expression_capabilities = MLN_PLUGIN_EXPRESSION_CAMERA,
        .supports_transitions = 1,
    };
    properties[1] = (mln_plugin_property_descriptor_v1){
        .struct_size = sizeof(mln_plugin_property_descriptor_v1),
        .name = {"test-offset", 11},
        .type = MLN_PLUGIN_VALUE_FLOAT2,
        .default_value = {sizeof(mln_plugin_value), MLN_PLUGIN_VALUE_FLOAT2,
                          {.float2_value = {3, 4}}},
    };
    static const mln_plugin_shader_source_v1 source = {
        sizeof(mln_plugin_shader_source_v1), MLN_PLUGIN_BACKEND_METAL, {"vertex", 6}, {NULL, 0}, {"vmain", 5},
        {"fmain", 5}};
    static const mln_plugin_shader_attribute_v1 attribute = {
        sizeof(mln_plugin_shader_attribute_v1), 0, 0, {"a_pos", 5}, MLN_PLUGIN_VERTEX_INT16_X2};
    static const mln_plugin_shader_descriptor_v1 shader = {
        .struct_size = sizeof(mln_plugin_shader_descriptor_v1),
        .shader_id = {"test", 4},
        .sources = &source,
        .source_count = 1,
        .attributes = &attribute,
        .attribute_count = 1,
    };
    static mln_plugin_layer_type_v1 layerType;
    layerType = (mln_plugin_layer_type_v1){
        .struct_size = sizeof(mln_plugin_layer_type_v1),
        .layer_type = {MLNTestLayerType.UTF8String, MLNTestLayerType.length},
        .backend_mask = MLN_PLUGIN_BACKEND_METAL,
        .properties = properties,
        .property_count = 2,
        .geometry_type_mask = MLN_PLUGIN_GEOMETRY_POINT,
        .shaders = &shader,
        .shader_count = 1,
        .create_layout = MLNTestCreateLayout,
        .layout_feature = MLNTestLayoutFeature,
        .finish_layout = MLNTestFinishLayout,
        .destroy_layout = MLNTestDestroyLayout,
    };
    const mln_plugin_descriptor_v1 descriptor = {
        sizeof(mln_plugin_descriptor_v1), MLN_PLUGIN_ABI_VERSION_1, {"test.plugin-type-layer", 22},
        {"1", 1}, 1, 1, &layerType, 1};
    char message[256] = {0};
    const mln_plugin_status status = mln_plugin_register_v1(&descriptor, message, sizeof(message));
    NSCAssert(status == MLN_PLUGIN_STATUS_OK || status == MLN_PLUGIN_STATUS_ALREADY_REGISTERED,
              @"Registration failed: %s", message);
  });
}
#endif

@interface MLNPluginTypeStyleLayerTests : XCTestCase
@end

@implementation MLNPluginTypeStyleLayerTests

- (void)testRejectsTypesWithoutPlugin {
  MLNShapeSource *source = [[MLNShapeSource alloc] initWithIdentifier:@"source" shape:nil options:nil];

  NSError *error;
  XCTAssertNil([[MLNPluginTypeStyleLayer alloc] initWithIdentifier:@"layer"
                                                              type:@"no-such-type"
                                                            source:source
                                                             error:&error]);
  XCTAssertEqualObjects(error.domain, MLNErrorDomain);
  XCTAssertEqual(error.code, MLNErrorCodeInvalidStyleLayer);
  XCTAssertTrue([error.localizedDescription containsString:@"No plugin registered"], @"%@", error);

  // A built-in type has a style layer class of its own.
  error = nil;
  XCTAssertNil([[MLNPluginTypeStyleLayer alloc] initWithIdentifier:@"layer"
                                                              type:@"circle"
                                                            source:source
                                                             error:&error]);
  XCTAssertEqual(error.code, MLNErrorCodeInvalidStyleLayer);
  XCTAssertTrue([error.localizedDescription containsString:@"built-in"], @"%@", error);
}

- (void)testRejectsNilArguments {
  // Objective-C callers can pass nil despite the nonnull annotations.
  NSString *nilString = nil;

  NSError *error;
  XCTAssertNil([[MLNPluginTypeStyleLayer alloc] initWithIdentifier:@"layer"
                                                              type:nilString
                                                            source:nil
                                                             error:&error]);
  XCTAssertEqual(error.code, MLNErrorCodeInvalidStyleLayer);

  error = nil;
  XCTAssertNil([[MLNPluginTypeStyleLayer alloc] initWithIdentifier:nilString
                                                              type:@"no-such-type"
                                                            source:nil
                                                             error:&error]);
  XCTAssertEqual(error.code, MLNErrorCodeInvalidStyleLayer);
}

#if MLN_WITH_PLUGINS
- (MLNPluginTypeStyleLayer *)registeredLayer {
  MLNRegisterTestLayerType();
  MLNShapeSource *source = [[MLNShapeSource alloc] initWithIdentifier:@"source" shape:nil options:nil];
  NSError *error;
  MLNPluginTypeStyleLayer *layer = [[MLNPluginTypeStyleLayer alloc] initWithIdentifier:@"layer"
                                                                                  type:MLNTestLayerType
                                                                                source:source
                                                                                 error:&error];
  XCTAssertNotNil(layer, @"%@", error);
  return layer;
}

- (void)testCreatesLayerOfRegisteredType {
  MLNPluginTypeStyleLayer *layer = [self registeredLayer];
  XCTAssertEqualObjects(layer.type, MLNTestLayerType);
  XCTAssertEqualObjects(layer.sourceIdentifier, @"source");

  layer.predicate = [NSPredicate predicateWithFormat:@"occluded == NO"];
  XCTAssertNotNil(layer.predicate);
}

- (void)testSetsAndReadsProperties {
  MLNPluginTypeStyleLayer *layer = [self registeredLayer];
  NSError *error;

  // An unset property reads as its default.
  XCTAssertEqualObjects([layer valueForStyleProperty:@"test-scale"].constantValue, @1);

  XCTAssertTrue([layer setValue:[NSExpression expressionForConstantValue:@2]
               forStyleProperty:@"test-scale"
                          error:&error],
                @"%@", error);
  XCTAssertEqualObjects([layer valueForStyleProperty:@"test-scale"].constantValue, @2);

  XCTAssertTrue([layer setValue:nil forStyleProperty:@"test-scale" error:&error], @"%@", error);
  XCTAssertEqualObjects([layer valueForStyleProperty:@"test-scale"].constantValue, @1);

  XCTAssertNil([layer valueForStyleProperty:@"test-nope"]);
}

- (void)testRoundTripsArrayProperties {
  MLNPluginTypeStyleLayer *layer = [self registeredLayer];
  NSError *error;

  NSExpression *offset = [layer valueForStyleProperty:@"test-offset"];
  XCTAssertEqual(offset.expressionType, NSAggregateExpressionType);
  XCTAssertEqualObjects([offset.collection valueForKey:@"constantValue"], (@[ @3, @4 ]));

  NSArray *set = @[ @1, @2 ];
  XCTAssertTrue([layer setValue:[NSExpression expressionForConstantValue:set]
               forStyleProperty:@"test-offset"
                          error:&error],
                @"%@", error);
  offset = [layer valueForStyleProperty:@"test-offset"];
  XCTAssertEqualObjects([offset.collection valueForKey:@"constantValue"], set);

  // The value read back is one the setter takes.
  XCTAssertTrue([layer setValue:offset forStyleProperty:@"test-offset" error:&error], @"%@", error);
  offset = [layer valueForStyleProperty:@"test-offset"];
  XCTAssertEqualObjects([offset.collection valueForKey:@"constantValue"], set);
}

- (void)testSetsTransitions {
  MLNPluginTypeStyleLayer *layer = [self registeredLayer];
  NSError *error;

  NSDictionary *set = @{@"duration" : @300, @"delay" : @50};
  XCTAssertTrue([layer setValue:[NSExpression expressionForConstantValue:set]
               forStyleProperty:@"test-scale-transition"
                          error:&error],
                @"%@", error);
  NSExpression *transition = [layer valueForStyleProperty:@"test-scale-transition"];
  NSDictionary *options = transition.constantValue;
  XCTAssertEqualObjects([options[@"duration"] constantValue], @300);
  XCTAssertEqualObjects([options[@"delay"] constantValue], @50);

  // The value read back is one the setter takes.
  XCTAssertTrue([layer setValue:transition forStyleProperty:@"test-scale-transition" error:&error],
                @"%@", error);
}

- (void)testReportsInvalidValues {
  MLNPluginTypeStyleLayer *layer = [self registeredLayer];

  NSError *error;
  XCTAssertFalse([layer setValue:[NSExpression expressionForConstantValue:@2]
                forStyleProperty:@"test-nope"
                           error:&error]);
  XCTAssertEqual(error.code, MLNErrorCodeInvalidStyleLayer);

  error = nil;
  XCTAssertFalse([layer setValue:[NSExpression expressionForConstantValue:@"wide"]
                forStyleProperty:@"test-scale"
                           error:&error]);
  XCTAssertEqual(error.code, MLNErrorCodeInvalidStyleLayer);

  NSString *nilName = nil;
  error = nil;
  XCTAssertFalse([layer setValue:[NSExpression expressionForConstantValue:@2]
                forStyleProperty:nilName
                           error:&error]);
  XCTAssertEqual(error.code, MLNErrorCodeInvalidStyleLayer);
  XCTAssertNil([layer valueForStyleProperty:nilName]);

  // An expression with no style JSON form reports an error instead of raising.
  error = nil;
  XCTAssertFalse([layer setValue:[NSExpression expressionForEvaluatedObject]
                forStyleProperty:@"test-scale"
                           error:&error]);
  XCTAssertEqual(error.code, MLNErrorCodeInvalidStyleLayer);
}
#endif

@end
