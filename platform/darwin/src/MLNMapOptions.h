#import <Foundation/Foundation.h>

#import "MLNActionJournalOptions.h"
#import "MLNFoundation.h"

NS_ASSUME_NONNULL_BEGIN

/**
 The ``MLNMapOptions`` object provides a way to set map properties for each instance
 */
MLN_EXPORT
@interface MLNMapOptions : NSObject

/**
 URL of the map style to display. The URL may be a full HTTP
 or HTTPS URL, a canonical URL or a path to a local file relative
 to the application’s resource path. Specify `nil` for the default style.
 */
@property (nonatomic, nullable) NSURL *styleURL;

/**
 JSON string of the map style to display. The JSON must conform to the
 <a href="https://maplibre.org/maplibre-style-spec/">MapLibre Style Specification</a>.
 Specify `nil` for the default style.
 Ignored if `styleURL` is set to a non-nil value.
 */

@property (nonatomic, nullable) NSString *styleJSON;

/**
 Action journal  options
 */
@property (nonatomic, nonnull) MLNActionJournalOptions *actionJournalOptions;

/**
 List of plugin classes
 */
@property NSArray *pluginLayers;

/**
    Enable FastPFOR decoding for vector tiles. Defaults to `NO`.
 */
@property (nonatomic) bool fastPFOREnabled;

/**
 The number of samples per pixel used to anti-alias the edges of the map's geometry, such as
 fill extrusions and model layers, with multisampling. Defaults to `1`, which disables
 multisampling.

 A count the device does not support falls back to the highest supported count below it. Only the
 Metal renderer on iOS honors it; macOS ignores it for now. Multisampling costs memory and GPU time
 in proportion to the count, so measure before enabling it.
 */
@property (nonatomic) NSUInteger antialiasingSampleCount;

/**
    Enable reporting of rendered feature IDs and bounds through frame statistics. Defaults to `NO`.

    This option sets the initial value of `MLNMapView.captureRenderedFeatureInfo`.
 */
@property (nonatomic) bool featureInfoEnabled __attribute__((deprecated(
    "Set MLNMapView.captureRenderedFeatureInfo instead, which can be switched on and off at any "
    "time.")));

@end

NS_ASSUME_NONNULL_END
