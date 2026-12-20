#import <QuartzCore/QuartzCore.h>
#import <XCTest/XCTest.h>

#include <mln/util/unitbezier.hpp>

mln::util::UnitBezier MLNUnitBezierForMediaTimingFunction(CAMediaTimingFunction *function);

@interface MLNMediaTimingFunctionTests : XCTestCase
@end

@implementation MLNMediaTimingFunctionTests

- (void)testCustomControlPoints {
  CAMediaTimingFunction *function =
      [CAMediaTimingFunction functionWithControlPoints:0.25f :0.5f :0.75f :1.0f];
  auto curve = MLNUnitBezierForMediaTimingFunction(function);
  XCTAssertEqual(curve.getP1().first, 0.25);
  XCTAssertEqual(curve.getP1().second, 0.5);
  XCTAssertEqual(curve.getP2().first, 0.75);
  XCTAssertEqual(curve.getP2().second, 1.0);
}

- (void)testEaseOutIsAheadOfLinearAtMidpoint {
  auto curve = MLNUnitBezierForMediaTimingFunction(
      [CAMediaTimingFunction functionWithName:kCAMediaTimingFunctionEaseOut]);
  XCTAssertEqualWithAccuracy(curve.solve(0.5, 1e-6), 0.68464, 1e-5);
}

- (void)testNilUsesDefaultTimingFunction {
  auto curve = MLNUnitBezierForMediaTimingFunction(nil);
  auto expected = MLNUnitBezierForMediaTimingFunction(
      [CAMediaTimingFunction functionWithName:kCAMediaTimingFunctionDefault]);
  XCTAssertTrue(curve == expected);
}

@end
