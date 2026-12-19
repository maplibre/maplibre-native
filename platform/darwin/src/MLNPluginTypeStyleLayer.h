#import <Foundation/Foundation.h>

#import "MLNFoundation.h"
#import "MLNVectorStyleLayer.h"

NS_ASSUME_NONNULL_BEGIN

@class MLNSource;

/**
 An ``MLNPluginTypeStyleLayer`` is a style layer of a type that a plugin registered
 at runtime through the C plugin API, such as `gltf`.

 Such a type has no class of its own in this SDK, so its layers use this class
 instead: ``MLNStyle/layerWithIdentifier:`` returns one for a layer of that type
 from the style JSON, and ``MLNPluginTypeStyleLayer/initWithIdentifier:type:source:error:``
 creates one to add at runtime. Set its properties by their style-spec names:

 ```swift
 let models = try MLNPluginTypeStyleLayer(identifier: "models", type: "gltf", source: source)
 models.predicate = NSPredicate(format: "occluded == NO")
 try models.setValue(NSExpression(forKeyPath: "model"), forStyleProperty: "model-url")
 try models.setValue(NSExpression(forConstantValue: 2), forStyleProperty: "model-scale")
 mapView.style?.insertLayer(models, below: roadLabels)
 ```

 A plugin can wrap this class in one with typed properties.
 */
MLN_EXPORT
@interface MLNPluginTypeStyleLayer : MLNVectorStyleLayer

// MARK: Initializing a Style Layer

/**
 Returns a style layer of a type that a plugin registered.

 @param identifier A string that uniquely identifies the layer in the style to
    which it is added.
 @param type The layer type, as in the style JSON.
 @param source The source from which to obtain the data to style. A type that
    draws source features rejects `nil`.
 @param error If the layer cannot be created, upon return contains an
    `MLNErrorCodeInvalidStyleLayer` error that describes why: no plugin
    registered `type`, the type has a class of its own, or the plugin rejects
    the layer.
 @return An initialized style layer, or `nil` if it cannot be created.
 */
- (nullable instancetype)initWithIdentifier:(NSString *)identifier
                                       type:(NSString *)type
                                     source:(nullable MLNSource *)source
                                      error:(NSError **)error;

// MARK: Accessing the Layer Type

/**
 The layer type, as in the style JSON.
 */
@property (nonatomic, readonly) NSString *type;

// MARK: Accessing Style Properties

/**
 Sets a layout or paint property, or a `*-transition` property, by its
 style-spec name.

 @param value The value as an expression, or `nil` to reset the property to
    its default value. For a `*-transition` property, a constant dictionary
    with `duration` and `delay` in milliseconds.
 @param name The property's style-spec name, such as `model-scale` or
    `model-scale-transition`.
 @param error If the layer type has no such property or rejects the value,
    upon return contains an `MLNErrorCodeInvalidStyleLayer` error that
    describes why.
 @return `YES` if the value was set.
 */
- (BOOL)setValue:(nullable NSExpression *)value
    forStyleProperty:(NSString *)name
               error:(NSError **)error;

/**
 Returns the value of a layout or paint property, or of a `*-transition`
 property, by its style-spec name.

 @param name The property's style-spec name, such as `model-scale`.
 @return The value as an expression, or the type's default value for a
    property that is not set. For a `*-transition` property, a constant
    dictionary of `NSNumber`s with `duration` and `delay` in milliseconds,
    as the setter takes. `nil` if the layer type has no such property, or
    for an image property that is not set.
 */
- (nullable NSExpression *)valueForStyleProperty:(NSString *)name;

@end

NS_ASSUME_NONNULL_END
