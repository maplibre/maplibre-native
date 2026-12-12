#import <MapLibre.h>
#import <XCTest/XCTest.h>

#import "MLNMapView_Private.h"
#import "MLNUserLocation_Private.h"

#include <mln/gfx/rendering_stats.hpp>

@interface MLNMapView (PuckUpdates)
@property (nonatomic, readwrite) MLNUserLocation *userLocation;
- (void)updateViewsWithCurrentUpdateParameters;
- (void)updateUserLocationAnnotationViewAnimatedWithDuration:(NSTimeInterval)duration;
@end

// Control the ridge's visibility result independently of asynchronous tile loading.
@interface MLNPuckTestMapView : MLNMapView
@property (nonatomic) BOOL anchorOccluded;
@end

@implementation MLNPuckTestMapView
- (BOOL)isUserLocationOccludedByTerrain {
  return self.anchorOccluded;
}
@end

@interface MLNAnimationRecordingPuck : MLNUserLocationAnnotationView
@property (nonatomic) NSTimeInterval movementDuration;
@end

@implementation MLNAnimationRecordingPuck
- (void)setCenter:(CGPoint)center {
  [super setCenter:center];
  self.movementDuration = UIView.inheritedAnimationDuration;
}
@end

@interface MLNUserLocationPresentationTests : XCTestCase
@property (nonatomic) MLNPuckTestMapView *map;
@property (nonatomic) MLNAnimationRecordingPuck *puck;
@end

@implementation MLNUserLocationPresentationTests
- (void)setUp {
  [super setUp];
  self.map =
      [[MLNPuckTestMapView alloc] initWithFrame:CGRectMake(0, 0, 256, 256)
                                      styleJSON:@"{\"version\":8,\"sources\":{},\"layers\":[]}"];
  [self.map setCenterCoordinate:CLLocationCoordinate2DMake(47.333, 11.515)
                      zoomLevel:12
                       animated:NO];
  self.map.userLocation = [[MLNUserLocation alloc] initWithMapView:self.map];
  self.map.userLocation.location =
      [[CLLocation alloc] initWithCoordinate:CLLocationCoordinate2DMake(47.333, 11.515)
                                    altitude:0
                          horizontalAccuracy:5
                            verticalAccuracy:-1
                                   timestamp:[NSDate date]];
  self.puck = [[MLNAnimationRecordingPuck alloc] init];
  self.map.userLocationAnnotationView = self.puck;
  XCTAssertFalse(self.puck.hidden);
}

- (void)testReappearingPuckSnapsAndSubsequentVisibleFixAnimates {
  self.map.anchorOccluded = YES;
  [self.map updateUserLocationAnnotationViewAnimatedWithDuration:1];
  XCTAssertTrue(self.puck.hidden);

  self.map.anchorOccluded = NO;
  self.map.userLocation.location = [[CLLocation alloc] initWithLatitude:47.333 longitude:11.52];
  [self.map updateUserLocationAnnotationViewAnimatedWithDuration:1];
  XCTAssertFalse(self.puck.hidden);
  XCTAssertEqual(self.puck.movementDuration, 0);

  self.map.userLocation.location = [[CLLocation alloc] initWithLatitude:47.333 longitude:11.525];
  [self.map updateUserLocationAnnotationViewAnimatedWithDuration:1];
  XCTAssertGreaterThan(self.puck.movementDuration, 0);
}

- (void)testOcclusionHidesPuckButDoesNotChangeViewportVisibility {
  XCTAssertTrue(self.map.userLocationVisible);
  self.map.anchorOccluded = YES;
  [self.map updateUserLocationAnnotationViewAnimatedWithDuration:0];
  XCTAssertTrue(self.puck.hidden);
  XCTAssertTrue(self.map.userLocationVisible);
  [self.map setCenterCoordinate:CLLocationCoordinate2DMake(47.333, 12) zoomLevel:12 animated:NO];
  XCTAssertFalse(self.map.userLocationVisible);
}

- (void)testFlatMapUpdatesPuckBeforeRendering {
  mln::gfx::RenderingStats stats;
  self.map.anchorOccluded = YES;
  [self.map updateViewsWithCurrentUpdateParameters];
  XCTAssertTrue(self.puck.hidden);

  [self.map mapViewWillStartRenderingFrame];
  self.map.anchorOccluded = NO;
  [self.map mapViewDidFinishRenderingFrameFullyRendered:YES renderingStats:stats];
  XCTAssertTrue(self.puck.hidden);

  [self.map updateViewsWithCurrentUpdateParameters];
  XCTAssertFalse(self.puck.hidden);
}
@end
