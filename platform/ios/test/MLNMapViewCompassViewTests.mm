#import <MapLibre.h>
#import <XCTest/XCTest.h>

#import <mln/math/wrap.hpp>

@interface MLNMapView (MLNCompassButtonTests)
- (void)resetNorthAnimated:(BOOL)animated;
@end

@interface MLNCompassButtonTests : XCTestCase
@property (nonatomic) MLNMapView *mapView;
@end

@implementation MLNCompassButtonTests

- (void)setUp {
  [super setUp];

  [MLNSettings setApiKey:@"pk.feedcafedeadbeefbadebede"];
  NSURL *styleURL = [[NSBundle bundleForClass:[self class]] URLForResource:@"one-liner"
                                                             withExtension:@"json"];
  self.mapView = [[MLNMapView alloc] initWithFrame:UIScreen.mainScreen.bounds styleURL:styleURL];
}

- (void)tearDown {
  self.mapView = nil;
  [MLNSettings setApiKey:nil];

  [super tearDown];
}

- (void)testCompassButton {
  XCTAssertNotNil(self.mapView.compassView);
  XCTAssertTrue([self.mapView.compassView isKindOfClass:[MLNCompassButton class]]);
  XCTAssertTrue(self.mapView.compassView.userInteractionEnabled);
  XCTAssertEqual(self.mapView.compassView.gestureRecognizers.count, (unsigned long)1);
  XCTAssertEqual(self.mapView.compassView.accessibilityTraits, UIAccessibilityTraitButton);
  XCTAssertNotNil(self.mapView.compassView.accessibilityLabel);
  XCTAssertNotNil(self.mapView.compassView.accessibilityHint);
}

- (void)testHiddenOrnamentsAreExcludedFromAccessibility {
  UIWindow *window = [[UIWindow alloc] initWithFrame:UIScreen.mainScreen.bounds];
  [window addSubview:self.mapView];
  [window makeKeyAndVisible];
  MLNPointAnnotation *annotation = [[MLNPointAnnotation alloc] init];
  annotation.coordinate = self.mapView.centerCoordinate;
  annotation.title = @"Accessibility test annotation";
  [self.mapView addAnnotation:annotation];
  NSPredicate *annotationRendered =
      [NSPredicate predicateWithBlock:^BOOL(id object, NSDictionary *bindings) {
        for (NSInteger index = 0; index < [self.mapView accessibilityElementCount]; index++) {
          if ([[[self.mapView accessibilityElementAtIndex:index] accessibilityLabel]
                  isEqualToString:annotation.title]) {
            return YES;
          }
        }
        return NO;
      }];
  [self expectationForPredicate:annotationRendered evaluatedWithObject:nil handler:nil];
  [self waitForExpectationsWithTimeout:10 handler:nil];

  self.mapView.compassView.hidden = NO;
  self.mapView.attributionButton.hidden = NO;
  NSInteger countWithOrnaments = [self.mapView accessibilityElementCount];
  for (NSUInteger mask = 0; mask < 4; mask++) {
    self.mapView.compassView.hidden = (mask & 1) != 0;
    self.mapView.attributionButton.hidden = (mask & 2) != 0;
    NSInteger count = [self.mapView accessibilityElementCount];
    XCTAssertEqual(count, countWithOrnaments - !!(mask & 1) - !!(mask & 2));
    XCTAssertEqual([self.mapView indexOfAccessibilityElement:self.mapView.compassView],
                   (mask & 1) ? NSNotFound : 0);
    XCTAssertEqual([self.mapView indexOfAccessibilityElement:self.mapView.attributionButton],
                   (mask & 2) ? NSNotFound : count - 1);

    BOOL foundAnnotation = NO;
    for (NSInteger index = 0; index < count; index++) {
      id element = [self.mapView accessibilityElementAtIndex:index];
      XCTAssertNotNil(element);
      XCTAssertEqual([self.mapView indexOfAccessibilityElement:element], index);
      XCTAssertFalse((mask & 1) && element == self.mapView.compassView);
      XCTAssertFalse((mask & 2) && element == self.mapView.attributionButton);
      if ([[element accessibilityLabel] isEqualToString:annotation.title]) {
        foundAnnotation = YES;
      }
    }
    XCTAssertTrue(foundAnnotation);
  }
}

- (void)testVisibilityAdaptive {
  XCTAssertEqual(self.mapView.compassView.compassVisibility, MLNOrnamentVisibilityAdaptive,
                 @"Adaptive should be the default visibility setting.");
  XCTAssertEqual(self.mapView.compassView.alpha, 0, @"Compass should not initially be visible.");

  self.mapView.zoomLevel = 15.f;
  [self.mapView setDirection:45.f animated:false];
  XCTAssertEqualWithAccuracy(self.mapView.direction, 45, 0.001);
  XCTAssertEqual(self.mapView.compassView.alpha, 1,
                 @"Compass should become visible when direction changes.");

  [self.mapView resetNorthAnimated:NO];
  XCTAssertEqual(self.mapView.direction, 0);
  XCTAssertEqual(self.mapView.compassView.alpha, 0,
                 @"Compass should hide itself when direction is north.");
}

- (void)testVisibilityHidden {
  self.mapView.compassView.compassVisibility = MLNOrnamentVisibilityHidden;
  XCTAssertEqual(self.mapView.compassView.compassVisibility, MLNOrnamentVisibilityHidden);
  XCTAssertEqual(self.mapView.compassView.alpha, 0, @"Compass should not initially be visible.");

  self.mapView.zoomLevel = 15.f;
  [self.mapView setDirection:45.f animated:false];
  XCTAssertEqualWithAccuracy(self.mapView.direction, 45, 0.001);
  XCTAssertEqual(self.mapView.compassView.alpha, 0,
                 @"Compass should stay hidden when direction changes.");
}

- (void)testVisibilityVisible {
  self.mapView.compassView.compassVisibility = MLNOrnamentVisibilityVisible;
  XCTAssertEqual(self.mapView.compassView.compassVisibility, MLNOrnamentVisibilityVisible);
  XCTAssertEqual(self.mapView.compassView.alpha, 1, @"Compass should initially be visible.");

  self.mapView.zoomLevel = 15.f;
  [self.mapView setDirection:45.f animated:false];
  XCTAssertEqualWithAccuracy(self.mapView.direction, 45, 0.001);
  XCTAssertEqual(self.mapView.compassView.alpha, 1,
                 @"Compass should continue to be visible when direction changes.");

  [self.mapView resetNorthAnimated:NO];
  XCTAssertEqual(self.mapView.direction, 0);
  XCTAssertEqual(self.mapView.compassView.alpha, 1,
                 @"Compass should continue to be visible when direction is north.");
}

- (void)testCompassRotation {
  self.mapView.zoomLevel = 15;

  for (NSNumber *degrees in
       @[ @-999, @-359, @-240, @-180, @-90, @-45, @0, @45, @90, @180, @240, @360, @999 ]) {
    self.mapView.direction = [degrees doubleValue];
    CGFloat wrappedDirection = mln::util::wrap(-self.mapView.direction, 0., 360.);
    CGAffineTransform rotation =
        CGAffineTransformMakeRotation(MLNRadiansFromDegrees(wrappedDirection));
    XCTAssertTrue(
        CGAffineTransformEqualToTransform(self.mapView.compassView.transform, rotation),
        @"Compass transform direction %f° should equal wrapped transform direction %f° (~%.f°).",
        [self degreesFromAffineTransform:self.mapView.compassView.transform],
        [self degreesFromAffineTransform:rotation], wrappedDirection);
  }
}

- (CGFloat)degreesFromAffineTransform:(CGAffineTransform)transform {
  CGFloat angle = atan2f(transform.b, transform.a);
  return MLNDegreesFromRadians(angle);
}

@end
