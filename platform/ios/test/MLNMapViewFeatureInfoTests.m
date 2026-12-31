#import <MapLibre.h>
#import <XCTest/XCTest.h>

@interface MLNMapViewFeatureInfoTests : XCTestCase
@end

@implementation MLNMapViewFeatureInfoTests

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"

- (void)testFeatureInfoEnabledDefaultsToNo {
  MLNMapOptions *options = [[MLNMapOptions alloc] init];
  XCTAssertFalse(options.featureInfoEnabled);

  MLNMapView *mapView = [[MLNMapView alloc] initWithFrame:CGRectMake(0, 0, 64, 64)
                                                  options:options];
  XCTAssertFalse(mapView.isCapturingRenderedFeatureInfo);
}

- (void)testFeatureInfoEnabledSetsInitialCapture {
  MLNMapOptions *options = [[MLNMapOptions alloc] init];
  options.featureInfoEnabled = YES;

  MLNMapView *mapView = [[MLNMapView alloc] initWithFrame:CGRectMake(0, 0, 64, 64)
                                                  options:options];
  XCTAssertTrue(mapView.isCapturingRenderedFeatureInfo);

  mapView.captureRenderedFeatureInfo = NO;
  XCTAssertFalse(mapView.isCapturingRenderedFeatureInfo);
}

- (void)testFeatureInfoEnabledInterfaceBuilderAttribute {
  MLNMapView *mapView = [[MLNMapView alloc] initWithFrame:CGRectZero];
  // A storyboard sets the user-defined runtime attribute by key-value coding.
  [mapView setValue:@YES forKey:@"featureInfoEnabled"];
  XCTAssertEqualObjects([mapView valueForKey:@"featureInfoEnabled"], @YES);
}

#pragma clang diagnostic pop

@end
