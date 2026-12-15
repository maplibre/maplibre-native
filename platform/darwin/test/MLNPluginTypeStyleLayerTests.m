#import <MapLibre.h>
#import <XCTest/XCTest.h>

@interface MLNPluginTypeStyleLayerTests : XCTestCase
@end

@implementation MLNPluginTypeStyleLayerTests

- (void)testRejectsTypesWithoutPlugin {
  MLNShapeSource *source = [[MLNShapeSource alloc] initWithIdentifier:@"source" shape:nil options:nil];

  XCTAssertThrowsSpecificNamed(
      [[MLNPluginTypeStyleLayer alloc] initWithIdentifier:@"layer" type:@"no-such-type" source:source],
      NSException, NSInvalidArgumentException);
  // A built-in type has a style layer class of its own.
  XCTAssertThrowsSpecificNamed(
      [[MLNPluginTypeStyleLayer alloc] initWithIdentifier:@"layer" type:@"circle" source:source],
      NSException, NSInvalidArgumentException);
}

@end
