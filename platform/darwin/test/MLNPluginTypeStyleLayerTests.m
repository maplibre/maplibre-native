#import <MapLibre.h>
#import <XCTest/XCTest.h>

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
  XCTAssertNotNil(error.localizedDescription);

  // A built-in type has a style layer class of its own.
  error = nil;
  XCTAssertNil([[MLNPluginTypeStyleLayer alloc] initWithIdentifier:@"layer"
                                                              type:@"circle"
                                                            source:source
                                                             error:&error]);
  XCTAssertEqual(error.code, MLNErrorCodeInvalidStyleLayer);
}

@end
