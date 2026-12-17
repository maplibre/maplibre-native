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

static NSError *MLNInvalidStyleLayerError(NSString *description) {
  return [NSError errorWithDomain:MLNErrorDomain
                             code:MLNErrorCodeInvalidStyleLayer
                         userInfo:@{NSLocalizedDescriptionKey : description}];
}

// The style JSON for a value of the named property. Transition options are an
// object of numbers, not an expression, so a constant dictionary for one passes
// through, its values unwrapped if they are constant expressions.
static id MLNJSONObjectForStyleProperty(NSExpression *value, NSString *name) {
  if (!value) {
    return nil;
  }
  if ([name hasSuffix:@"-transition"] && value.expressionType == NSConstantValueExpressionType &&
      [value.constantValue isKindOfClass:[NSDictionary class]]) {
    NSMutableDictionary *options = [NSMutableDictionary dictionary];
    [(NSDictionary *)value.constantValue
        enumerateKeysAndObjectsUsingBlock:^(id key, id option, __unused BOOL *stop) {
          options[key] = [option isKindOfClass:[NSExpression class]]
                             ? ((NSExpression *)option).constantValue
                             : option;
        }];
    return options;
  }
  return value.mgl_jsonExpressionObject;
}

@implementation MLNPluginTypeStyleLayer

- (instancetype)initWithIdentifier:(NSString *)identifier
                              type:(NSString *)type
                            source:(MLNSource *)source
                             error:(NSError **)error {
  MLNLogDebug(@"Initializing %@ with identifier: %@ type: %@ source: %@",
              NSStringFromClass([self class]), identifier, type, source);
  if (!identifier || !type) {
    if (error) {
      *error = MLNInvalidStyleLayerError(@"The identifier and type of a layer must not be nil");
    }
    return nil;
  }
  auto *manager = mln::LayerManagerDarwin::get();
  if (!manager->isPluginLayerType(type.UTF8String)) {
    if (error) {
      // A type the manager knows but no plugin registered is a built-in one.
      NSString *description =
          manager->hasLayerType(type.UTF8String)
              ? [NSString
                    stringWithFormat:
                        @"\"%@\" is a built-in layer type; use its style layer class instead", type]
              : [NSString stringWithFormat:@"No plugin registered the layer type \"%@\"", type];
      *error = MLNInvalidStyleLayerError(description);
    }
    return nil;
  }

  NSDictionary *options = source ? @{@"source" : source.identifier} : @{};
  mln::style::conversion::Error conversionError;
  auto layer =
      manager->createLayer(type.UTF8String, identifier.UTF8String,
                           mln::style::conversion::makeConvertible(options), conversionError);
  if (!layer) {
    if (error) {
      *error = MLNInvalidStyleLayerError(@(conversionError.message.c_str()));
    }
    return nil;
  }
  return self = [super initWithPendingLayer:std::move(layer)];
}

- (NSString *)type {
  MLNAssertStyleLayerIsValid();

  return @(self.rawLayer->getTypeInfo()->type);
}

- (NSString *)sourceIdentifier {
  MLNAssertStyleLayerIsValid();

  const auto &sourceID = self.rawLayer->getSourceID();
  return sourceID.empty() ? nil : @(sourceID.c_str());
}

- (NSString *)sourceLayerIdentifier {
  MLNAssertStyleLayerIsValid();

  const auto &layerID = self.rawLayer->getSourceLayer();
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

- (BOOL)setValue:(NSExpression *)value forStyleProperty:(NSString *)name error:(NSError **)error {
  MLNAssertStyleLayerIsValid();
  MLNLogDebug(@"Setting %@: %@", name, value);

  if (!name) {
    if (error) {
      *error = MLNInvalidStyleLayerError(@"The name of a style property must not be nil");
    }
    return NO;
  }
  id json = nil;
  @try {
    json = MLNJSONObjectForStyleProperty(value, name);
  } @catch (NSException *exception) {
    // An expression with no style JSON form, such as SELF, raises here.
    if (error) {
      *error = MLNInvalidStyleLayerError(
          [NSString stringWithFormat:@"Invalid value for %@: %@", name, exception.reason]);
    }
    return NO;
  }
  const auto conversionError =
      self.rawLayer->setProperty(name.UTF8String, mln::style::conversion::makeConvertible(json));
  if (conversionError) {
    if (error) {
      *error = MLNInvalidStyleLayerError([NSString
          stringWithFormat:@"Invalid value for %@: %s", name, conversionError->message.c_str()]);
    }
    return NO;
  }
  return YES;
}

- (NSExpression *)valueForStyleProperty:(NSString *)name {
  MLNAssertStyleLayerIsValid();

  if (!name) {
    return nil;
  }
  const mln::style::StyleProperty property = self.rawLayer->getProperty(name.UTF8String);
  if (property.getKind() == mln::style::StyleProperty::Kind::Undefined) {
    return nil;
  }
  id json = MLNJSONObjectFromMBGLValue(property.getValue());
  if (property.getKind() == mln::style::StyleProperty::Kind::Transition) {
    // Transition options are an object of numbers, not an expression: keep
    // them as numbers, the form the setter takes.
    return [NSExpression expressionForConstantValue:json];
  }
  if (property.getKind() == mln::style::StyleProperty::Kind::Constant &&
      [json isKindOfClass:[NSArray class]]) {
    // A bare array reads as an expression; a constant one is a literal.
    json = @[ @"literal", json ];
  }
  return [NSExpression expressionWithMLNJSONObject:json];
}

@end
