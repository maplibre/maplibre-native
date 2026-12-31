#pragma once

#include <mln/renderer/layer_tweaker.hpp>

namespace mln {

/// Sets the uniforms of the drawable that composites a layer rendered to a texture onto the target with one opacity
class LayerCompositeTweaker : public LayerTweaker {
public:
    LayerCompositeTweaker(std::string id_, Immutable<style::LayerProperties> properties)
        : LayerTweaker(std::move(id_), properties) {}

    ~LayerCompositeTweaker() override = default;

    /// The opacity the whole layer is drawn with
    void setOpacity(float opacity_) noexcept { opacity = opacity_; }

    void execute(LayerGroupBase&, const PaintParameters&) override;

private:
    float opacity = 1.0f;
};

} // namespace mln
