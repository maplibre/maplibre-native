#pragma once

#include <mln/style/light_impl.hpp>
#include <mln/util/immutable.hpp>

namespace mln {

class TransitionParameters;
class GlobalStateChange;
class PropertyEvaluationParameters;

using TransitioningLight = style::LightProperties::Unevaluated;
using EvaluatedLight = style::LightProperties::PossiblyEvaluated;

class RenderLight {
public:
    RenderLight(Immutable<style::Light::Impl>);

    void transition(const TransitionParameters&);
    /// Transitions the properties that read a key `change` changed from what they showed under the prior state.
    void transitionGlobalState(const TransitionParameters&, const GlobalStateChange&);
    void evaluate(const PropertyEvaluationParameters&);
    bool hasTransition() const;

    const EvaluatedLight& getEvaluated() const;

    Immutable<style::Light::Impl> impl;

private:
    TransitioningLight transitioning;
    EvaluatedLight evaluated;
};

} // namespace mln
