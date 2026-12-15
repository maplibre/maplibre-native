#import "MLNPluginTypeStyleLayer.h"

#import "MLNConversion.h"
#import "MLNLoggingConfiguration_Private.h"
#import "MLNSource.h"
#import "MLNStyleLayerManager.h"
#import "MLNStyleLayer_Private.h"
#import "MLNStyleValue_Private.h"
#import "NSExpression+MLNPrivateAdditions.h"
#import "NSPredicate+MLNPrivateAdditions.h"

#include <mln/style/conversion_impl.hpp>
#include <mln/style/style_property.hpp>

@implementation MLNPluginTypeStyleLayer

- (instancetype)initWithIdentifier:(NSString *)identifier
                              type:(NSString *)type
                            source:(MLNSource *)source {
  MLNLogDebug(@"Initializing %@ with identifier: %@ type: %@ source: %@",
              NSStringFromClass([self class]), identifier, type, source);
  if (!mln::LayerManagerDarwin::get()->isPluginLayerType(type.UTF8String)) {
    [NSException raise:NSInvalidArgumentException
                format:@"\"%@\" is not a layer type registered by a plugin; use the style layer "
                       @"class of that type instead",
                       type];
  }

  NSDictionary *options = source ? @{@"source" : source.identifier} : @{};
  mln::style::conversion::Error error;
  auto layer = mln::LayerManagerDarwin::get()->createLayer(
      type.UTF8String, identifier.UTF8String, mln::style::conversion::makeConvertible(options),
      error);
  if (!layer) {
    [NSException raise:NSInvalidArgumentException format:@"%s", error.message.c_str()];
  }
  return self = [super initWithPendingLayer:std::move(layer)];
}

- (NSString *)type {
  MLNAssertStyleLayerIsValid();

  return @(self.rawLayer->getTypeInfo()->type);
}

- (NSString *)sourceIdentifier {
  MLNAssertStyleLayerIsValid();

  const auto& sourceID = self.rawLayer->getSourceID();
  return sourceID.empty() ? nil : @(sourceID.c_str());
}

- (NSString *)sourceLayerIdentifier {
  MLNAssertStyleLayerIsValid();

  const auto& layerID = self.rawLayer->getSourceLayer();
  return layerID.empty() ? nil : @(layerID.c_str());
}

- (void)setSourceLayerIdentifier:(NSString *)sourceLayerIdentifier {
  MLNAssertStyleLayerIsValid();
  MLNLogDebug(@"Setting sourceLayerIdentifier: %@", sourceLayerIdentifier);

  self.rawLayer->setSourceLayer(sourceLayerIdentifier.UTF8String ?: "");
}

- (void)setPredicate:(NSPredicate *)predicate {
  MLNAssertStyleLayerIsValid();
  MLNLogDebug(@"Setting predicate: %@", predicate);

  self.rawLayer->setFilter(predicate ? predicate.mgl_filter : mln::style::Filter());
}

- (NSPredicate *)predicate {
  MLNAssertStyleLayerIsValid();

  return [NSPredicate mgl_predicateWithFilter:self.rawLayer->getFilter()];
}

- (void)setValue:(NSExpression *)value forStyleProperty:(NSString *)name {
  MLNAssertStyleLayerIsValid();
  MLNLogDebug(@"Setting %@: %@", name, value);

  id json = value ? value.mgl_jsonExpressionObject : nil;
  const auto error = self.rawLayer->setProperty(name.UTF8String,
                                                mln::style::conversion::makeConvertible(json));
  if (error) {
    [NSException raise:NSInvalidArgumentException
                format:@"Invalid value for %@: %s", name, error->message.c_str()];
  }
}

- (NSExpression *)valueForStyleProperty:(NSString *)name {
  MLNAssertStyleLayerIsValid();

  const mln::style::StyleProperty property = self.rawLayer->getProperty(name.UTF8String);
  if (property.getKind() == mln::style::StyleProperty::Kind::Undefined) {
    return nil;
  }
  return [NSExpression expressionWithMLNJSONObject:MLNJSONObjectFromMBGLValue(property.getValue())];
}

@end
