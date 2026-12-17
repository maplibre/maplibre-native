package org.maplibre.android.style.layers;

import androidx.annotation.Keep;
import androidx.annotation.NonNull;
import androidx.annotation.Nullable;
import androidx.annotation.UiThread;

import com.google.gson.JsonElement;

import org.maplibre.android.style.expressions.Expression;

import java.util.HashMap;
import java.util.Map;

/**
 * A layer of a type that a plugin registered at runtime, such as {@code gltf}.
 * <p>
 * Such a type has no class of its own in this SDK, so its layers use this class instead:
 * {@link org.maplibre.android.maps.Style#getLayer(String)} returns one for a layer of that type
 * from the style JSON, and {@link #PluginLayer(String, String, String)} creates one to add at
 * runtime. Set its properties by their style-spec names, as with any other layer:
 * </p>
 * <pre>{@code
 * PluginLayer models = new PluginLayer("models", "gltf", "points")
 *   .withProperties(
 *     new LayoutPropertyValue<>("model-url", "asset://car.glb"),
 *     new PaintPropertyValue<>("model-scale", 2f));
 * style.addLayerBelow(models, "road-label");
 * }</pre>
 * A {@code *-transition} property takes a {@link Map} with {@code duration} and {@code delay} in
 * milliseconds, as in the style JSON, in place of the {@link TransitionOptions} of the other
 * layers. A {@code null} value resets a property to the type's default value:
 * <pre>{@code
 * Map<String, Object> transition = new HashMap<>();
 * transition.put("duration", 300);
 * transition.put("delay", 0);
 * models.setProperties(
 *   new PaintPropertyValue<>("model-scale-transition", transition),
 *   new PaintPropertyValue<>("model-scale", 4f));
 *
 * models.setProperties(new PaintPropertyValue<>("model-scale", null));
 * }</pre>
 * As on the other layers, a property the type does not have or a value it rejects is logged and
 * ignored, not thrown: {@link #getProperty(String)} shows what was set.
 * A plugin can wrap this class in one with typed properties.
 */
@UiThread
public class PluginLayer extends Layer {

  /**
   * Creates a PluginLayer.
   *
   * @param nativePtr pointer used by core
   */
  @Keep
  PluginLayer(long nativePtr) {
    super(nativePtr);
  }

  /**
   * Creates a layer of a type that a plugin registered.
   *
   * @param layerId  the id of the layer
   * @param type     the layer type, as in the style JSON
   * @param sourceId the id of the source the layer draws; a type that draws source features
   *                 rejects null
   * @throws IllegalArgumentException when no plugin registered {@code type}, when the type has a
   *                                  Layer class of its own, or when the plugin rejects the layer
   */
  public PluginLayer(@NonNull String layerId, @NonNull String type, @Nullable String sourceId) {
    super();
    Map<String, Object> options = new HashMap<>();
    if (sourceId != null) {
      options.put("source", sourceId);
    }
    initialize(layerId, type, options);
  }

  @Keep
  protected native void initialize(String layerId, String type, Object options);

  /**
   * Set a property or properties.
   *
   * @param properties the var-args properties
   * @return This
   */
  @NonNull
  public PluginLayer withProperties(@NonNull PropertyValue<?>... properties) {
    setProperties(properties);
    return this;
  }

  /**
   * Get the layer type, as in the style JSON.
   *
   * @return the layer type
   */
  @NonNull
  public String getType() {
    checkThread();
    return nativeGetType();
  }

  /**
   * Get the source id.
   *
   * @return id of the source, empty for a type that takes none
   */
  @NonNull
  public String getSourceId() {
    checkThread();
    return nativeGetSourceId();
  }

  /**
   * Set the source layer.
   *
   * @param sourceLayer the source layer to set
   */
  public void setSourceLayer(@NonNull String sourceLayer) {
    checkThread();
    nativeSetSourceLayer(sourceLayer);
  }

  /**
   * Set the source layer.
   *
   * @param sourceLayer the source layer to set
   * @return This
   */
  @NonNull
  public PluginLayer withSourceLayer(@NonNull String sourceLayer) {
    setSourceLayer(sourceLayer);
    return this;
  }

  /**
   * Get the source layer.
   *
   * @return sourceLayer the source layer to get
   */
  @NonNull
  public String getSourceLayer() {
    checkThread();
    return nativeGetSourceLayer();
  }

  /**
   * Set a single expression filter.
   *
   * @param filter the expression filter to set
   */
  public void setFilter(@NonNull Expression filter) {
    checkThread();
    nativeSetFilter(filter.toArray());
  }

  /**
   * Set a single expression filter.
   *
   * @param filter the expression filter to set
   * @return This
   */
  @NonNull
  public PluginLayer withFilter(@NonNull Expression filter) {
    setFilter(filter);
    return this;
  }

  /**
   * Get a single expression filter.
   *
   * @return the expression filter to get
   */
  @Nullable
  public Expression getFilter() {
    checkThread();
    JsonElement jsonElement = nativeGetFilter();
    if (jsonElement != null) {
      return Expression.Converter.convert(jsonElement);
    } else {
      return null;
    }
  }

  /**
   * Get the value of a layout or paint property, or of a {@code *-transition} property, as it
   * would appear in the style JSON.
   *
   * @param name the property's style-spec name, such as {@code "model-scale"}
   * @return the value, or the type's default value for a property that is not set; null when the
   *     type has no such property, or for an image property that is not set
   */
  @Nullable
  public JsonElement getProperty(@NonNull String name) {
    checkThread();
    return nativeGetProperty(name);
  }

  @NonNull
  @Keep
  private native String nativeGetType();

  @Nullable
  @Keep
  private native JsonElement nativeGetProperty(String name);

  @Override
  @Keep
  protected native void finalize() throws Throwable;
}
