#pragma once

#include <mln/renderer/possibly_evaluated_property_value.hpp>
#include <mln/renderer/property_evaluation_parameters.hpp>
#include <mln/renderer/transition_parameters.hpp>
#include <mln/style/color_ramp_property_value.hpp>
#include <mln/style/conversion/stringify.hpp>
#include <mln/style/transition_options.hpp>
#include <mln/util/convert.hpp>
#include <mln/util/indexed_tuple.hpp>
#include <mln/util/interpolate.hpp>
#include <mln/util/ignore.hpp>
#include <mln/util/logging.hpp>

#include <tuple>

namespace mln {

class GeometryTileFeature;

namespace style {

template <class Value>
class Transitioning {
public:
    Transitioning() = default;

    explicit Transitioning(Value value_)
        : value(std::move(value_)) {}

    Transitioning(Value value_, Transitioning<Value> prior_, const TransitionOptions& transition, TimePoint now)
        : value(std::move(value_)) {
        // Still modes render at TimePoint::max(): nothing to transition, and the sums below would overflow.
        if (transition.isDefined() && now != TimePoint::max()) {
            begin = now + transition.delay.value_or(Duration::zero());
            end = begin + transition.duration.value_or(Duration::zero());
            prior = {std::move(prior_)};
        }
    }

    template <class Evaluator>
    typename Evaluator::ResultType evaluate(const Evaluator& evaluator, TimePoint now) const {
        if (globalState) {
            // This step showed under an earlier global state and keeps reading it.
            auto parameters = evaluator.getParameters();
            parameters.globalState = globalState;
            return evaluateStep(evaluator.rebind(parameters), evaluator, now);
        }
        return evaluateStep(evaluator, evaluator, now);
    }

    bool hasTransition() const noexcept { return bool(prior); }

    bool isTransitioning(TimePoint now) const {
        return hasTransition() && (begin <= now) && (now < end) && !value.isDataDriven();
    }

    bool isUndefined() const noexcept { return value.isUndefined(); }

    /// Whether this step's value reads one of `keys` where it could transition; a null
    /// set means the keys are unknown, and every reference counts.
    bool readsGlobalState(const std::set<std::string>* keys) const {
        return !value.isDataDriven() && (value.getDependencies() & expression::Dependency::GlobalState) &&
               expression::globalStateRefsIntersect(value.getGlobalStateRefs(), keys);
    }

    /// Keeps every step that reads a key `change` changed on the state from before it,
    /// so that it goes on showing what it showed. A step kept on an earlier state stays there.
    void retainPriorGlobalState(const GlobalStateChange& change) {
        if (!globalState && readsGlobalState(change.changedKeys.get())) {
            globalState = change.priorState;
        }
        if (prior) {
            prior->get().retainPriorGlobalState(change);
        }
    }

    Value& getValue() noexcept { return value; }
    const Value& getValue() const noexcept { return value; }

private:
    /// Evaluates this step's value with `own`, and the steps before it with `current`.
    template <class Evaluator>
    typename Evaluator::ResultType evaluateStep(const Evaluator& own, const Evaluator& current, TimePoint now) const {
        auto finalValue = value.evaluate(own);
        if (!prior) {
            // No prior value.
            return finalValue;
        } else if (now >= end) {
            // Transition from prior value is now complete.
            prior = {};
            return finalValue;
        } else if (value.isDataDriven()) {
            // Transitions to data-driven properties are not supported.
            // We snap immediately to the data-driven value so that, when we
            // perform layout, we see the data-driven function and can use it to
            // populate vertex buffers.
            prior = {};
            return finalValue;
        } else if (now < begin) {
            // Transition hasn't started yet.
            return prior->get().evaluate(current, now);
        } else {
            // Interpolate between recursively-calculated prior value and final.
            float t = std::chrono::duration<float>(now - begin) / (end - begin);
            return util::interpolate(prior->get().evaluate(current, now),
                                     finalValue,
                                     static_cast<float>(util::DEFAULT_TRANSITION_EASE.solve(t, 0.001)));
        }
    }

    mutable std::optional<mapbox::util::recursive_wrapper<Transitioning<Value>>> prior;
    TimePoint begin;
    TimePoint end;
    Value value;
    /// The global state this step reads instead of the current one; null for the current one.
    std::shared_ptr<const GlobalStateMap> globalState;
};

template <class Value>
class Transitionable {
public:
    Value value;
    TransitionOptions options;

    Transitioning<Value> transition(const TransitionParameters& params, Transitioning<Value> prior) const {
        return Transitioning<Value>(value, std::move(prior), options.reverseMerge(params.transition), params.now);
    }
};

template <class T>
struct ConstantType {
    using Type = T;
};

template <class T>
struct ConstantType<PossiblyEvaluatedPropertyValue<T>> {
    using Type = T;
};

/// Whether a change of the global state transitions the property from what it showed: the style
/// spec lets it transition, and its values interpolate rather than switching at the end.
template <class P>
struct TransitionsOnGlobalStateChange
    : std::bool_constant<P::SupportsTransition &&
                         util::Interpolatable<typename ConstantType<typename P::PossiblyEvaluatedType>::Type>::value> {
};

template <class P>
struct IsDataDriven : std::integral_constant<bool, P::IsDataDriven> {};

template <class P>
struct IsOverridable : std::integral_constant<bool, P::IsOverridable> {};

template <class Ps>
struct ConstantsMask;

template <class... Ps>
struct ConstantsMask<TypeList<Ps...>> {
    template <class Properties>
    static unsigned long getMask(const Properties& properties) {
        const auto result = std::apply(
            [](auto... v) { return (v | ...); },
            std::make_tuple(
                0ul, (properties.template get<Ps>().isConstant() ? (1ul << TypeIndex<Ps, Ps...>::value) : 0ul)...));
        return result;
    }
};

template <class... Ps>
class Properties {
public:
    /*
        For style properties we implement a two step evaluation process: if you
       have a zoom level, you can evaluate a set of unevaluated property values,
       producing a set of possibly evaluated values, where undefined, constant,
       or camera function values have been fully evaluated, and source or
       composite function values have not.

        Once you also have a particular feature, you can evaluate that set of
       possibly evaluated values fully, producing a set of fully evaluated
       values.

        This is in theory maximally efficient in terms of avoiding repeated
       evaluation of camera functions, though it's more of a historical accident
       than a purposeful optimization.
    */

    using PropertyTypes = TypeList<Ps...>;
    using TransitionableTypes = TypeList<typename Ps::TransitionableType...>;
    using UnevaluatedTypes = TypeList<typename Ps::UnevaluatedType...>;
    using PossiblyEvaluatedTypes = TypeList<typename Ps::PossiblyEvaluatedType...>;
    using EvaluatedTypes = TypeList<typename Ps::Type...>;

    using DataDrivenProperties = FilteredTypeList<PropertyTypes, IsDataDriven>;
    using OverridableProperties = FilteredTypeList<PropertyTypes, IsOverridable>;

    using Dependency = expression::Dependency;

    template <class TypeList>
    using Tuple = IndexedTuple<PropertyTypes, TypeList>;

    class Evaluated : public Tuple<EvaluatedTypes> {
    public:
        template <class... Us>
        Evaluated(Us&&... us)
            : Tuple<EvaluatedTypes>(std::forward<Us>(us)...) {}
    };

    class PossiblyEvaluated : public Tuple<PossiblyEvaluatedTypes> {
    public:
        template <class... Us>
        PossiblyEvaluated(Us&&... us)
            : Tuple<PossiblyEvaluatedTypes>(std::forward<Us>(us)...) {}

        template <class T>
        static T evaluate(float, const GeometryTileFeature&, const T& t, const T&) {
            return t;
        }

        template <class T>
        static T evaluate(float, const GeometryTileFeature&, const CanonicalTileID&, const T& t, const T&) {
            return t;
        }

        template <class T>
        static T evaluate(float z,
                          const GeometryTileFeature& feature,
                          const PossiblyEvaluatedPropertyValue<T>& v,
                          const T& defaultValue) {
            return v.match([&](const T& t) { return t; },
                           [&](const PropertyExpression<T>& t) { return t.evaluate(z, feature, defaultValue); });
        }

        template <class T>
        static T evaluate(float z,
                          const GeometryTileFeature& feature,
                          const PossiblyEvaluatedPropertyValue<T>& v,
                          const T& defaultValue,
                          const std::set<std::string>& availableImages) {
            return v.match(
                [&](const T& t) { return t; },
                [&](const PropertyExpression<T>& t) { return t.evaluate(z, feature, availableImages, defaultValue); });
        }

        template <class T>
        static T evaluate(float z,
                          const GeometryTileFeature& feature,
                          const PossiblyEvaluatedPropertyValue<T>& v,
                          const T& defaultValue,
                          const std::set<std::string>& availableImages,
                          const CanonicalTileID& canonical) {
            return v.match([&](const T& t) { return t; },
                           [&](const PropertyExpression<T>& t) {
                               return t.evaluate(z, feature, availableImages, canonical, defaultValue);
                           });
        }

        template <class T>
        static T evaluate(float z,
                          const GeometryTileFeature& feature,
                          const CanonicalTileID& canonical,
                          const PossiblyEvaluatedPropertyValue<T>& v,
                          const T& defaultValue) {
            return v.match(
                [&](const T& t) { return t; },
                [&](const PropertyExpression<T>& t) { return t.evaluate(z, feature, canonical, defaultValue); });
        }

        template <class T>
        static T evaluate(float z,
                          const GeometryTileFeature& feature,
                          const FeatureState& state,
                          const PossiblyEvaluatedPropertyValue<T>& v,
                          const T& defaultValue) {
            return v.match([&](const T& t) { return t; },
                           [&](const PropertyExpression<T>& t) { return t.evaluate(z, feature, state, defaultValue); });
        }

        template <class P>
        auto evaluate(float z, const GeometryTileFeature& feature) const {
            return evaluate(z, feature, this->template get<P>(), P::defaultValue());
        }

        template <class P>
        auto evaluate(float z, const GeometryTileFeature& feature, const CanonicalTileID& canonical) const {
            return evaluate(z, feature, canonical, this->template get<P>(), P::defaultValue());
        }

        template <class P>
        auto evaluate(float z, const GeometryTileFeature& feature, const FeatureState& state) const {
            return evaluate(z, feature, state, this->template get<P>(), P::defaultValue());
        }

        template <class P>
        auto evaluate(float z, const GeometryTileFeature& feature, const std::set<std::string>& availableImages) const {
            return evaluate(z, feature, this->template get<P>(), P::defaultValue(), availableImages);
        }

        template <class P>
        auto evaluate(float z,
                      const GeometryTileFeature& feature,
                      const std::set<std::string>& availableImages,
                      const CanonicalTileID& canonical) const {
            return evaluate(z, feature, this->template get<P>(), P::defaultValue(), availableImages, canonical);
        }

        Evaluated evaluate(float z, const GeometryTileFeature& feature) const {
            return Evaluated{evaluate<Ps>(z, feature)...};
        }

        /// Extract dependencies from a possibly-evaluated property which may have an expression.
        template <class P>
        Dependency getDependencies(const P&) const noexcept {
            return Dependency::None;
        }
        template <class P>
        Dependency getDependencies(const PossiblyEvaluatedPropertyValue<P>& v) const noexcept {
            return v.getDependencies();
        }
        template <class P>
        Dependency getDependencies(const PossiblyEvaluatedPropertyValue<Faded<P>>& v) const noexcept {
            return v.getDependencies();
        }

        Dependency getDependencies() const noexcept {
            Dependency result = Dependency::None;
            util::ignore({(result |= getDependencies(this->template get<Ps>()))...});
            return result;
        }

        void collectGlobalStateRefs(std::set<std::string>& refs) const {
            util::ignore({(collectGlobalStateRefs(this->template get<Ps>(), refs), 0)...});
        }

    private:
        template <class P>
        void collectGlobalStateRefs(const P&, std::set<std::string>&) const noexcept {}
        template <class P>
        void collectGlobalStateRefs(const PossiblyEvaluatedPropertyValue<P>& v, std::set<std::string>& refs) const {
            if (const auto* propertyRefs = v.getGlobalStateRefs()) {
                refs.insert(propertyRefs->begin(), propertyRefs->end());
            }
        }
        template <class P>
        void collectGlobalStateRefs(const PossiblyEvaluatedPropertyValue<Faded<P>>& v,
                                    std::set<std::string>& refs) const {
            if (const auto* propertyRefs = v.getGlobalStateRefs()) {
                refs.insert(propertyRefs->begin(), propertyRefs->end());
            }
        }

    public:
        unsigned long constantsMask() const noexcept { return ConstantsMask<DataDrivenProperties>::getMask(*this); }
    };

    class Unevaluated : public Tuple<UnevaluatedTypes> {
    public:
        template <class... Us>
        Unevaluated(Us&&... us)
            : Tuple<UnevaluatedTypes>(std::forward<Us>(us)...) {}

        bool hasTransition() const {
            bool result = false;
            util::ignore({result |= this->template get<Ps>().hasTransition()...});
            return result;
        }

        template <class P>
        auto evaluate(const PropertyEvaluationParameters& parameters) const {
            using Evaluator = typename P::EvaluatorType;
            return this->template get<P>().evaluate(Evaluator(parameters, P::defaultValue()), parameters.now);
        }

        PossiblyEvaluated evaluate(const PropertyEvaluationParameters& parameters) const {
            return PossiblyEvaluated{evaluate<Ps>(parameters)...};
        }

        /// Evaluate the property if necessary, or produce a copy of the previous value if appropriate
        template <class P>
        auto maybeEvaluate(const PropertyEvaluationParameters& parameters,
                           const typename P::EvaluatorType::ResultType& oldResult) const {
            using Evaluator = typename P::EvaluatorType;
            const auto& property = this->template get<P>();
            const bool needEvaluate = parameters.layerChanged || parameters.hasCrossfade || property.hasTransition() ||
                                      (parameters.zoomChanged && (getDependencies(property) & Dependency::Zoom)) ||
                                      (parameters.globalStateChanged &&
                                       (getDependencies(property) & Dependency::GlobalState) &&
                                       expression::globalStateRefsIntersect(getGlobalStateRefs(property),
                                                                            parameters.changedGlobalStateKeys.get()));
            return needEvaluate ? property.evaluate(Evaluator(parameters, P::defaultValue()), parameters.now)
                                : oldResult;
        }

        /// Optionally evaluate each property or produce a copy of the previous value, if appropriate.
        PossiblyEvaluated evaluate(const PropertyEvaluationParameters& parameters,
                                   const PossiblyEvaluated& previous) const {
            return PossiblyEvaluated{maybeEvaluate<Ps>(parameters, previous.template get<Ps>())...};
        }

        template <class Writer>
        void stringify(Writer& writer) const {
            writer.StartObject();
            util::ignore({(conversion::stringify<Ps>(writer, this->template get<Ps>()), 0)...});
            writer.EndObject();
        }

        unsigned long constantsMask() const { return ConstantsMask<DataDrivenProperties>::getMask(*this); }

        /// Get the combined dependencies of any contained expressions
        constexpr Dependency getDependencies() const noexcept {
            Dependency result = Dependency::None;
            util::ignore({(result |= getDependencies(this->template get<Ps>()))...});
            return result;
        }

        using GPUExpressions = std::array<gfx::UniqueGPUExpression, UnevaluatedTypes::TypeCount>;

        /// Update the GPU expressions, if applicable, for each item in the tuple.
        /// @return true if any are updated (including being cleared)
        bool updateGPUExpressions(Unevaluated::GPUExpressions& exprs, TimePoint now) const {
            const auto results = util::to_array(std::make_tuple(updateGPUExpression<Ps>(exprs, now)...));
            return std::any_of(results.begin(), results.end(), [](bool x) { return x; });
        }

    protected:
        // gather dependencies for each type that can appear in this tuple

        template <class P>
        Dependency getDependencies(const PropertyValue<P>& v) const noexcept {
            return v.getDependencies();
        }

        template <class P>
        Dependency getDependencies(const Transitioning<P>& v) const noexcept {
            return v.getValue().getDependencies();
        }

        // gather referenced global-state property names, mirroring getDependencies

        template <class P>
        const std::set<std::string>* getGlobalStateRefs(const PropertyValue<P>& v) const noexcept {
            return v.getGlobalStateRefs();
        }

        template <class P>
        const std::set<std::string>* getGlobalStateRefs(const Transitioning<P>& v) const noexcept {
            return v.getValue().getGlobalStateRefs();
        }

        template <class P>
        void collectGlobalStateRefs(const P& v, std::set<std::string>& refs) const {
            if (const auto* propertyRefs = getGlobalStateRefs(v)) {
                refs.insert(propertyRefs->begin(), propertyRefs->end());
            }
        }

    public:
        void collectGlobalStateRefs(std::set<std::string>& refs) const {
            util::ignore({(collectGlobalStateRefs(this->template get<Ps>(), refs), 0)...});
        }

    protected:
        template <typename P>
        bool updateGPUExpression(Unevaluated::GPUExpressions& exprs, TimePoint now) const {
            constexpr auto index = TypeIndex<P, Ps...>::value;
            constexpr bool forceIntZoom = P::EvaluatorType::useIntegerZoom;
            return updateGPUExpression(exprs[index], this->template get<P>(), now, forceIntZoom);
        }

        template <class P>
        static bool updateGPUExpression(gfx::UniqueGPUExpression& expr,
                                        const PropertyValue<P>& val,
                                        TimePoint /*now*/,
                                        bool intZoom) {
            if (val.isExpression() && val.asExpression().isGPUCapable()) {
                if (!expr) {
                    expr = val.asExpression().getGPUExpression(intZoom);
                    return true;
                }
            } else if (expr) {
                // Previously set and shouldn't be
                expr.reset();
                return true;
            }
            return false;
        }
        template <class P>
        static bool updateGPUExpression(gfx::UniqueGPUExpression& expr,
                                        const Transitioning<P>& val,
                                        TimePoint now,
                                        bool intZoom) {
            if (val.isTransitioning(now)) {
                if (expr) {
                    expr.reset();
                    return true;
                }
                return false;
            }
            return updateGPUExpression(expr, val.getValue(), now, intZoom);
        }
        static bool updateGPUExpression(gfx::UniqueGPUExpression&,
                                        const style::ColorRampPropertyValue&,
                                        TimePoint,
                                        bool) {
            return false;
        }
    };

    class Transitionable : public Tuple<TransitionableTypes> {
    public:
        template <class... Us>
        Transitionable(Us&&... us)
            : Tuple<TransitionableTypes>(std::forward<Us>(us)...) {}

        Unevaluated transitioned(const TransitionParameters& parameters, Unevaluated&& prior) const {
            return Unevaluated{transitionProperty<Ps>(parameters, std::move(prior.template get<Ps>()))...};
        }

        /// Transitions the values that read a key `change` changed from what they showed under the prior state.
        Unevaluated transitionedGlobalState(const TransitionParameters& parameters,
                                            const GlobalStateChange& change,
                                            Unevaluated&& prior) const {
            return Unevaluated{
                transitionPropertyGlobalState<Ps>(parameters, change, std::move(prior.template get<Ps>()))...};
        }

        Unevaluated untransitioned() const {
            return Unevaluated{typename Ps::UnevaluatedType(this->template get<Ps>().value)...};
        }

        bool hasDataDrivenPropertyDifference(const Transitionable& other) const {
            bool result = false;
            util::ignore({(result |= this->template get<Ps>().value.hasDataDrivenPropertyDifference(
                               other.template get<Ps>().value))...});
            return result;
        }

        Dependency getDependencies() const noexcept {
            Dependency result = Dependency::None;
            util::ignore({(result |= getDependencies(this->template get<Ps>()))...});
            return result;
        }

    protected:
        /// A property the style spec does not let transition takes its new value at once.
        template <class P>
        typename P::UnevaluatedType transitionProperty(const TransitionParameters& parameters,
                                                       typename P::UnevaluatedType&& prior) const {
            if constexpr (P::SupportsTransition) {
                return this->template get<P>().transition(parameters, std::move(prior));
            } else {
                return typename P::UnevaluatedType(this->template get<P>().value);
            }
        }

        template <class P>
        typename P::UnevaluatedType transitionPropertyGlobalState(const TransitionParameters& parameters,
                                                                  const GlobalStateChange& change,
                                                                  typename P::UnevaluatedType&& prior) const {
            if constexpr (TransitionsOnGlobalStateChange<P>::value) {
                const bool reads = prior.readsGlobalState(change.changedKeys.get());
                prior.retainPriorGlobalState(change);
                if (reads) {
                    return this->template get<P>().transition(parameters, std::move(prior));
                }
            }
            return std::move(prior);
        }

        template <typename P>
        Dependency getDependencies(const style::Transitionable<PropertyValue<P>>& v) const noexcept {
            return v.value.getDependencies();
        }
        Dependency getDependencies(const style::ColorRampPropertyValue& v) const noexcept {
            return v.getDependencies();
        }
        Dependency getDependencies(const style::Transitionable<ColorRampPropertyValue>& v) const noexcept {
            return v.value.getDependencies();
        }
    };
};

template <class... Ps>
using ConcatenateProperties = typename TypeListConcat<typename Ps::PropertyTypes...>::template ExpandInto<Properties>;

template <typename T, class... Is, class... Ts>
auto constOrDefault(const IndexedTuple<TypeList<Is...>, TypeList<Ts...>>& evaluated) {
    return evaluated.template get<T>().constantOr(T::defaultValue());
}

} // namespace style
} // namespace mln
