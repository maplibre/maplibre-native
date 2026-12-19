#pragma once

#include <mln/style/property_value.hpp>
#include <mln/renderer/property_evaluation_parameters.hpp>

namespace mln {

template <typename T>
class PropertyEvaluator {
public:
    using ResultType = T;
    static constexpr bool useIntegerZoom = false;

    PropertyEvaluator(const PropertyEvaluationParameters& parameters_, T defaultValue_)
        : parameters(parameters_),
          defaultValue(std::move(defaultValue_)) {}

    const PropertyEvaluationParameters& getParameters() const noexcept { return parameters; }

    /// The same evaluator over other parameters, such as those of an earlier global state.
    PropertyEvaluator rebind(const PropertyEvaluationParameters& other) const {
        return PropertyEvaluator(other, defaultValue);
    }

    T operator()(const style::Undefined&) const { return defaultValue; }
    T operator()(const T& constant) const { return constant; }
    T operator()(const style::PropertyExpression<T>& fn) const {
        return fn.evaluate(
            style::expression::EvaluationContext(parameters.z).withGlobalState(parameters.globalState.get()),
            defaultValue);
    }

private:
    const PropertyEvaluationParameters& parameters;
    T defaultValue;
};

} // namespace mln
