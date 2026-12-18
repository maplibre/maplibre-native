#import <MapLibre.h>
#import <XCTest/XCTest.h>

#import "MLNNetworkConfiguration_Private.h"

#include <mln/util/logging.hpp>

@interface MLNLoggingConfigurationTests : XCTestCase
@property (nonatomic) MLNLoggingLevel originalLoggingLevel;
@property (nonatomic) NSMutableArray<NSString *> *loggedMessages;
@end

@implementation MLNLoggingConfigurationTests

- (void)setUp {
  [super setUp];
  MLNLoggingConfiguration *configuration = MLNLoggingConfiguration.sharedConfiguration;
  self.originalLoggingLevel = configuration.loggingLevel;
  self.loggedMessages = [NSMutableArray array];
  NSMutableArray<NSString *> *loggedMessages = self.loggedMessages;
  configuration.loggingLevel = MLNLoggingLevelError;
  configuration.handler =
      ^(MLNLoggingLevel level, NSString *filePath, NSUInteger line, NSString *message) {
        @synchronized(loggedMessages) {
          [loggedMessages addObject:message];
        }
      };
}

- (void)tearDown {
  MLNLoggingConfiguration *configuration = MLNLoggingConfiguration.sharedConfiguration;
  configuration.handler = nil;
  configuration.loggingLevel = self.originalLoggingLevel;
  [super tearDown];
}

- (BOOL)wasMessageLogged:(NSString *)message {
  @synchronized(self.loggedMessages) {
    return [self.loggedMessages containsObject:message];
  }
}

// https://github.com/maplibre/maplibre-native/issues/5253
- (void)testCoreMessageWithPercentSignsIsLoggedAsText {
  mln::Log::Error(mln::Event::General,
                  "Requesting: file:///Application%20Support/missing.pmtiles failed (%@)");

  XCTAssertTrue(
      [self wasMessageLogged:@"[event]:General [code]:-1 [message]:Requesting: "
                             @"file:///Application%20Support/missing.pmtiles failed (%@)"],
      @"Logged messages: %@", self.loggedMessages);
}

- (void)testNetworkErrorWithPercentSignsIsLoggedAsText {
  id<MLNNativeNetworkDelegate> networkDelegate =
      (id<MLNNativeNetworkDelegate>)MLNNetworkConfiguration.sharedManager;
  [networkDelegate
      errorLog:@"Requesting: file:///Application%20Support/missing.pmtiles failed (%@)"];

  XCTAssertTrue([self wasMessageLogged:
                          @"Requesting: file:///Application%20Support/missing.pmtiles failed (%@)"],
                @"Logged messages: %@", self.loggedMessages);
}

@end
