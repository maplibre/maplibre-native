#pragma once

#include <mln/renderer/cross_faded_property_evaluator.hpp>
#include <mln/renderer/possibly_evaluated_property_value.hpp>
#include <mln/renderer/property_evaluation_parameters.hpp>
#include <mln/style/property_value.hpp>

#include <cmath>

namespace mln {

template <typename T, bool useIntegerZoom_ = false>
class DataDrivenPropertyEvaluator {
public:
    using ResultType = PossiblyEvaluatedPropertyValue<T>;
    static constexpr bool useIntegerZoom = useIntegerZoom_;

    DataDrivenPropertyEvaluator(const PropertyEvaluationParameters& parameters_, T defaultValue_)
        : parameters(parameters_),
          defaultValue(std::move(defaultValue_)) {}

    const PropertyEvaluationParameters& getParameters() const noexcept { return parameters; }

    /// The same evaluator over other parameters, such as those of an earlier global state.
    DataDrivenPropertyEvaluator rebind(const PropertyEvaluationParameters& other) const {
        return DataDrivenPropertyEvaluator(other, defaultValue);
    }

    ResultType operator()(const style::Undefined&) const { return ResultType(defaultValue); }

    ResultType operator()(const T& constant) const { return ResultType(constant); }

    ResultType operator()(const style::PropertyExpression<T>& expression) const {
        // Expressions that depend on the feature or on runtime-loaded images
        // cannot be evaluated yet and are kept for later per-feature
        // evaluation. Global-state-only expressions can be evaluated
        // immediately with the state carried by the evaluation parameters.
        const bool needsFeature = !expression.isFeatureConstant() ||
                                  (expression.getDependencies() & style::expression::Dependency::Image);
        if constexpr (useIntegerZoom) { // Compiler will optimize out the unused branch.
            if (needsFeature) {
                auto returnExpression = expression;
                returnExpression.setUseIntegerZoom(true);
                returnExpression.captureGlobalState(parameters.globalState);
                return ResultType(returnExpression);
            }
            return ResultType(expression.evaluate(style::expression::EvaluationContext(std::floor(parameters.z))
                                                      .withGlobalState(parameters.globalState.get()),
                                                  defaultValue));
        } else {
            if (needsFeature) {
                auto returnExpression = expression;
                returnExpression.captureGlobalState(parameters.globalState);
                return ResultType(returnExpression);
            }
            return ResultType(expression.evaluate(
                style::expression::EvaluationContext(parameters.z).withGlobalState(parameters.globalState.get()),
                defaultValue));
        }
    }

private:
    const PropertyEvaluationParameters& parameters;
    T defaultValue;
};

template <typename T>
class DataDrivenPropertyEvaluator<Faded<T>> {
public:
    using ResultType = PossiblyEvaluatedPropertyValue<Faded<T>>;
    static constexpr bool useIntegerZoom = false;

    DataDrivenPropertyEvaluator(const PropertyEvaluationParameters& parameters_, T defaultValue_)
        : parameters(parameters_),
          defaultValue(std::move(defaultValue_)) {}

    const PropertyEvaluationParameters& getParameters() const noexcept { return parameters; }

    /// The same evaluator over other parameters, such as those of an earlier global state.
    DataDrivenPropertyEvaluator rebind(const PropertyEvaluationParameters& other) const {
        return DataDrivenPropertyEvaluator(other, defaultValue);
    }

    ResultType operator()(const T& constant) const { return ResultType(calculate(constant, constant, constant)); }

    ResultType operator()(const style::Undefined&) const {
        return ResultType(calculate(defaultValue, defaultValue, defaultValue));
    }

    ResultType operator()(const style::PropertyExpression<T>& expression) const {
        if (!expression.isFeatureConstant() || !expression.isRuntimeConstant()) {
            auto returnExpression = expression;
            returnExpression.captureGlobalState(parameters.globalState);
            return ResultType(returnExpression);
        } else {
            const T evaluated = expression.evaluate(std::floor(parameters.z));
            return ResultType(calculate(evaluated, evaluated, evaluated));
        }
    }

private:
    Faded<T> calculate(const T& min, const T& mid, const T& max) const {
        const float z = parameters.z;
        return z > parameters.zoomHistory.lastIntegerZoom ? Faded<T>{min, mid} : Faded<T>{max, mid};
    };

    const PropertyEvaluationParameters& parameters;
    T defaultValue;
};

} // namespace mln
