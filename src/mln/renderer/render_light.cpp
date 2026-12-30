#include <mln/renderer/render_light.hpp>

namespace mln {

RenderLight::RenderLight(Immutable<style::Light::Impl> impl_)
    : impl(std::move(impl_)),
      transitioning(impl->properties.untransitioned()) {}

void RenderLight::transition(const TransitionParameters& parameters) {
    transitioning = impl->properties.transitioned(parameters, std::move(transitioning));
}

void RenderLight::transitionGlobalState(const TransitionParameters& parameters, const GlobalStateChange& change) {
    transitioning = impl->properties.transitionedGlobalState(parameters, change, std::move(transitioning));
}

void RenderLight::evaluate(const PropertyEvaluationParameters& parameters) {
    evaluated = transitioning.evaluate(parameters);
}

bool RenderLight::hasTransition() const {
    return transitioning.hasTransition();
}

const EvaluatedLight& RenderLight::getEvaluated() const {
    return evaluated;
}

} // namespace mln
