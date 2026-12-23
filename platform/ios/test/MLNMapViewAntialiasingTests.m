#import <MetalKit/MetalKit.h>
#import <XCTest/XCTest.h>

#import "MLNMapOptions.h"
#import "MLNMapView.h"

@interface MLNMapViewAntialiasingTests : XCTestCase
@end

@implementation MLNMapViewAntialiasingTests

- (nullable MTKView *)metalViewOfMapView:(MLNMapView *)mapView {
  for (UIView *subview in mapView.subviews) {
    if ([subview isKindOfClass:[MTKView class]]) {
      return (MTKView *)subview;
    }
  }
  return nil;
}

- (void)testAntialiasingSampleCountDefaultsToOne {
  XCTAssertEqual([[MLNMapOptions alloc] init].antialiasingSampleCount, 1u);
}

- (void)testMapViewIsNotMultisampledByDefault {
  MLNMapView *mapView = [[MLNMapView alloc] initWithFrame:CGRectMake(0, 0, 64, 64)
                                                  options:[[MLNMapOptions alloc] init]];
  MTKView *metalView = [self metalViewOfMapView:mapView];
  if (!metalView) {
    XCTSkip(@"The map view does not render with Metal.");
  }

  XCTAssertEqual(metalView.sampleCount, 1u);
}

- (void)testMapViewIsMultisampledWithTheRequestedSampleCount {
  MLNMapOptions *options = [[MLNMapOptions alloc] init];
  options.antialiasingSampleCount = 4;
  MLNMapView *mapView = [[MLNMapView alloc] initWithFrame:CGRectMake(0, 0, 64, 64) options:options];
  MTKView *metalView = [self metalViewOfMapView:mapView];
  if (!metalView) {
    XCTSkip(@"The map view does not render with Metal.");
  }

  const NSUInteger expected = [metalView.device supportsTextureSampleCount:4] ? 4 : 1;
  XCTAssertEqual(metalView.sampleCount, expected);
}

@end
