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
 from the style JSON, and ``MLNPluginTypeStyleLayer/initWithIdentifier:type:source:``
 creates one to add at runtime. Set its properties by their style-spec names:

 ```swift
 let models = MLNPluginTypeStyleLayer(identifier: "models", type: "gltf", source: source)
 models.predicate = NSPredicate(format: "occluded == NO")
 models.setValue(NSExpression(forKeyPath: "model"), forStyleProperty: "model-url")
 models.setValue(NSExpression(forConstantValue: 2), forStyleProperty: "model-scale")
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
 @param source The source from which to obtain the data to style, or `nil` for
    a type that takes none.
 @return An initialized style layer.
 @throws NSInvalidArgumentException if no plugin registered `type`, if the type
    has a class of its own, or if the plugin rejects the layer.
 */
- (instancetype)initWithIdentifier:(NSString *)identifier
                              type:(NSString *)type
                            source:(nullable MLNSource *)source;

// MARK: Accessing the Layer Type

/**
 The layer type, as in the style JSON.
 */
@property (nonatomic, readonly) NSString *type;

// MARK: Accessing Style Properties

/**
 Sets a layout or paint property by its style-spec name.

 @param value The value as an expression, or `nil` to reset the property to
    its default value.
 @param name The property's style-spec name, such as `model-scale`.
 @throws NSInvalidArgumentException if the layer type has no such property or
    rejects the value.
 */
- (void)setValue:(nullable NSExpression *)value forStyleProperty:(NSString *)name;

/**
 Returns the value of a layout or paint property by its style-spec name.

 @param name The property's style-spec name, such as `model-scale`.
 @return The value as an expression, or `nil` if the property is not set or
    the layer type has no such property.
 */
- (nullable NSExpression *)valueForStyleProperty:(NSString *)name;

@end

NS_ASSUME_NONNULL_END
