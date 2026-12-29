#import "MLNMapOptions.h"

@interface MLNMapOptions ()

@end

@implementation MLNMapOptions

- (instancetype _Nonnull)init {
  self = [super init];
  if (self) {
    _styleURL = nil;
    _styleJSON = nil;
    _pluginLayers = nil;
    _actionJournalOptions = [[MLNActionJournalOptions alloc] init];
    _fastPFOREnabled = NO;
    _antialiasingSampleCount = 1;
    _featureInfoEnabled = NO;
  }

  return self;
}

@end
