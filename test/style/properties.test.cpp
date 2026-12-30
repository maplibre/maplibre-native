#include <mln/test/util.hpp>

#include <mln/style/properties.hpp>
#include <mln/style/layers/fill_layer_properties.hpp>
#include <mln/style/layers/heatmap_layer_properties.hpp>
#include <mln/style/light_impl.hpp>
#include <mln/style/conversion/json.hpp>
#include <mln/style/conversion/property_value.hpp>
#include <mln/style/expression/dsl.hpp>
#include <mln/renderer/property_evaluator.hpp>
#include <mln/renderer/data_driven_property_evaluator.hpp>

using namespace mln;
using namespace mln::style;
using namespace std::literals::chrono_literals;

float evaluate(Transitioning<PropertyValue<float>>& property, Duration delta = Duration::zero()) {
    ZoomHistory zoomHistory;
    zoomHistory.update(0, TimePoint::min() + delta);

    PropertyEvaluationParameters parameters{zoomHistory, TimePoint::min() + delta, Duration::zero()};

    PropertyEvaluator<float> evaluator{parameters, 0.0f};

    return property.evaluate(evaluator, parameters.now);
}

PossiblyEvaluatedPropertyValue<float> evaluateDataExpression(Transitioning<PropertyValue<float>>& property,
                                                             Duration delta = Duration::zero()) {
    ZoomHistory zoomHistory;
    zoomHistory.update(0, TimePoint::min() + delta);

    PropertyEvaluationParameters parameters{zoomHistory, TimePoint::min() + delta, Duration::zero()};

    DataDrivenPropertyEvaluator<float> evaluator{parameters, 0.0f};

    return property.evaluate(evaluator, parameters.now);
}

TEST(TransitioningPropertyValue, EvaluateDefaultValue) {
    Transitioning<PropertyValue<float>> property;
    ASSERT_EQ(0.0f, evaluate(property));
}

TEST(TransitioningPropertyValue, EvaluateUntransitionedConstant) {
    Transitioning<PropertyValue<float>> property{
        PropertyValue<float>(1.0f), Transitioning<PropertyValue<float>>(), TransitionOptions(), TimePoint::min()};

    ASSERT_EQ(1.0f, evaluate(property));
}

TEST(TransitioningPropertyValue, EvaluateTransitionedConstantWithoutDelay) {
    TransitionOptions transition;
    transition.duration = {1000ms};

    Transitioning<PropertyValue<float>> t0{
        PropertyValue<float>(0.0f), Transitioning<PropertyValue<float>>(), TransitionOptions(), TimePoint::min()};

    Transitioning<PropertyValue<float>> t1{PropertyValue<float>(1.0f), t0, transition, TimePoint::min()};

    ASSERT_FLOAT_EQ(0.0f, evaluate(t1, 0ms));
    ASSERT_FLOAT_EQ(0.823099f, evaluate(t1, 500ms));
    ASSERT_FLOAT_EQ(1.0f, evaluate(t1, 1500ms));
}

TEST(TransitioningPropertyValue, EvaluateTransitionedConstantWithDelay) {
    TransitionOptions transition;
    transition.delay = {1000ms};
    transition.duration = {1000ms};

    Transitioning<PropertyValue<float>> t0{
        PropertyValue<float>(0.0f), Transitioning<PropertyValue<float>>(), TransitionOptions(), TimePoint::min()};

    Transitioning<PropertyValue<float>> t1{PropertyValue<float>(1.0f), t0, transition, TimePoint::min()};

    ASSERT_FLOAT_EQ(0.0f, evaluate(t1, 0ms));
    ASSERT_FLOAT_EQ(0.0f, evaluate(t1, 500ms));
    ASSERT_FLOAT_EQ(0.0f, evaluate(t1, 612ms));
    ASSERT_FLOAT_EQ(0.823099f, evaluate(t1, 1500ms));
    ASSERT_FLOAT_EQ(1.0f, evaluate(t1, 2500ms));
}

TEST(TransitioningDataDrivenPropertyValue, Evaluate) {
    TransitionOptions transition;
    transition.delay = {1000ms};
    transition.duration = {1000ms};

    Transitioning<PropertyValue<float>> t0{
        PropertyValue<float>(0.0f), Transitioning<PropertyValue<float>>(), TransitionOptions(), TimePoint::min()};

    using namespace mln::style::expression::dsl;
    PropertyExpression<float> expression(number(get("property_name")));

    Transitioning<PropertyValue<float>> t1{PropertyValue<float>(expression), t0, transition, TimePoint::min()};

    ASSERT_TRUE(evaluateDataExpression(t0, 0ms).isConstant());
    ASSERT_FALSE(evaluateDataExpression(t1, 0ms).isConstant())
        << "A paint property transition to a data-driven evaluates immediately "
           "to the final value (see "
           "https://github.com/mapbox/mapbox-gl-native/issues/8237).";
}

TEST(TransitionableProperties, PropertyWithoutTransitionTakesNewValueAtOnce) {
    static_assert(FillColor::SupportsTransition);
    static_assert(!FillTranslateAnchor::SupportsTransition);
    static_assert(!HeatmapColor::SupportsTransition);
    static_assert(!LightAnchor::SupportsTransition);

    FillPaintProperties::Transitionable paint;
    auto unevaluated = paint.untransitioned();
    paint.get<FillColor>().value = Color::red();
    paint.get<FillTranslateAnchor>().value = TranslateAnchorType::Viewport;

    TransitionOptions transition;
    transition.duration = {1000ms};
    unevaluated = paint.transitioned({.now = TimePoint::min(), .transition = transition}, std::move(unevaluated));

    EXPECT_TRUE(unevaluated.get<FillColor>().hasTransition());
    EXPECT_FALSE(unevaluated.get<FillTranslateAnchor>().hasTransition());

    ZoomHistory zoomHistory;
    zoomHistory.update(0, TimePoint::min());
    const auto evaluated = unevaluated.evaluate(
        PropertyEvaluationParameters{zoomHistory, TimePoint::min(), Duration::zero()});
    EXPECT_EQ(TranslateAnchorType::Viewport, evaluated.get<FillTranslateAnchor>());
}

namespace {

template <class T>
PropertyValue<T> parse(const std::string& json) {
    conversion::Error error;
    auto value = conversion::convertJSON<PropertyValue<T>>(json, error, false, false);
    if (!value) {
        ADD_FAILURE() << error.message;
        return {};
    }
    return *value;
}

std::shared_ptr<const GlobalStateMap> widthState(double width) {
    return std::make_shared<const GlobalStateMap>(GlobalStateMap{{"width", width}});
}

TransitionParameters transitionAt(Duration delta) {
    TransitionOptions transition;
    transition.duration = {1000ms};
    return {.now = TimePoint::min() + delta, .transition = transition};
}

GlobalStateChange globalStateChange(std::shared_ptr<const GlobalStateMap> priorState, const std::string& key) {
    return {.priorState = std::move(priorState),
            .changedKeys = std::make_shared<const std::set<std::string>>(std::set<std::string>{key})};
}

float evaluate(const Transitioning<PropertyValue<float>>& property,
               std::shared_ptr<const GlobalStateMap> globalState,
               Duration delta) {
    ZoomHistory zoomHistory;
    zoomHistory.update(0, TimePoint::min() + delta);

    PropertyEvaluationParameters parameters{zoomHistory, TimePoint::min() + delta, Duration::zero()};
    parameters.globalState = std::move(globalState);

    PropertyEvaluator<float> evaluator{parameters, 0.0f};

    return property.evaluate(evaluator, parameters.now);
}

} // namespace

TEST(TransitionableProperties, GlobalStateChangeTransitionsFromPriorState) {
    LightProperties::Transitionable light;
    light.get<LightIntensity>().value = parse<float>(R"(["global-state", "width"])");
    auto transitioning = light.untransitioned();
    ASSERT_FLOAT_EQ(0.0f, evaluate(transitioning.get<LightIntensity>(), widthState(0), 0ms));

    transitioning = light.transitionedGlobalState(
        transitionAt(0ms), globalStateChange(widthState(0), "width"), std::move(transitioning));

    // Only the property that reads the changed key transitions.
    EXPECT_FALSE(transitioning.get<LightColor>().hasTransition());
    const auto& intensity = transitioning.get<LightIntensity>();
    EXPECT_FLOAT_EQ(0.0f, evaluate(intensity, widthState(1), 0ms));
    EXPECT_FLOAT_EQ(0.823099f, evaluate(intensity, widthState(1), 500ms));
    EXPECT_FLOAT_EQ(1.0f, evaluate(intensity, widthState(1), 1500ms));
}

TEST(TransitionableProperties, GlobalStateChangeContinuesFromValueShown) {
    LightProperties::Transitionable light;
    light.get<LightIntensity>().value = parse<float>(R"(["global-state", "width"])");
    auto transitioning = light.transitionedGlobalState(
        transitionAt(0ms), globalStateChange(widthState(0), "width"), light.untransitioned());
    ASSERT_FLOAT_EQ(0.823099f, evaluate(transitioning.get<LightIntensity>(), widthState(1), 500ms));

    // Changing the state back halfway starts from the value shown, not from the state now read.
    transitioning = light.transitionedGlobalState(
        transitionAt(500ms), globalStateChange(widthState(1), "width"), std::move(transitioning));

    const auto& intensity = transitioning.get<LightIntensity>();
    EXPECT_FLOAT_EQ(0.823099f, evaluate(intensity, widthState(0), 500ms));
    EXPECT_FLOAT_EQ(0.0f, evaluate(intensity, widthState(0), 2500ms));
}

TEST(TransitionableProperties, GlobalStateChangeWithLayerChangeTransitionsFromValueShown) {
    LightProperties::Transitionable light;
    light.get<LightIntensity>().value = parse<float>(R"(["global-state", "width"])");
    auto transitioning = light.transitionedGlobalState(
        transitionAt(0ms), globalStateChange(widthState(0), "width"), light.untransitioned());

    // The state changes and the property is set in the same frame.
    transitioning = light.transitionedGlobalState(
        transitionAt(500ms), globalStateChange(widthState(1), "width"), std::move(transitioning));
    light.get<LightIntensity>().value = 2.0f;
    transitioning = light.transitioned(transitionAt(500ms), std::move(transitioning));

    const auto& intensity = transitioning.get<LightIntensity>();
    EXPECT_FLOAT_EQ(0.823099f, evaluate(intensity, widthState(0), 500ms));
    EXPECT_FLOAT_EQ(2.0f, evaluate(intensity, widthState(0), 2500ms));
}

TEST(TransitionableProperties, GlobalStateChangeKeepsRunningTransitionOnPriorState) {
    LightProperties::Transitionable light;
    light.get<LightIntensity>().value = parse<float>(R"(["global-state", "width"])");
    auto transitioning = light.untransitioned();
    light.get<LightIntensity>().value = 0.5f;
    transitioning = light.transitioned(transitionAt(0ms), std::move(transitioning));

    // The value no longer reads the state, but the one it transitions from does.
    transitioning = light.transitionedGlobalState(
        transitionAt(0ms), globalStateChange(widthState(0), "width"), std::move(transitioning));

    EXPECT_FLOAT_EQ(0.5f * 0.823099f, evaluate(transitioning.get<LightIntensity>(), widthState(1), 500ms));
}

TEST(TransitionableProperties, GlobalStateChangeOfUnreadKeyKeepsValue) {
    LightProperties::Transitionable light;
    light.get<LightIntensity>().value = parse<float>(R"(["global-state", "width"])");

    auto transitioning = light.transitionedGlobalState(
        transitionAt(0ms), globalStateChange(widthState(0), "color"), light.untransitioned());

    EXPECT_FALSE(transitioning.get<LightIntensity>().hasTransition());
    EXPECT_FLOAT_EQ(1.0f, evaluate(transitioning.get<LightIntensity>(), widthState(1), 0ms));
}

TEST(TransitionableProperties, GlobalStateChangeSnapsValuesThatDoNotInterpolate) {
    static_assert(TransitionsOnGlobalStateChange<FillOpacity>::value);
    static_assert(!TransitionsOnGlobalStateChange<FillTranslateAnchor>::value);
    static_assert(!TransitionsOnGlobalStateChange<FillPattern>::value);

    FillPaintProperties::Transitionable paint;
    paint.get<FillOpacity>().value = parse<float>(R"(["global-state", "width"])");
    paint.get<FillTranslateAnchor>().value = parse<TranslateAnchorType>(
        R"(["case", ["global-state", "width"], "viewport", "map"])");
    paint.get<FillPattern>().value = parse<expression::Image>(R"(["image", ["global-state", "width"]])");

    const auto unevaluated = paint.transitionedGlobalState(
        transitionAt(0ms), globalStateChange(widthState(0), "width"), paint.untransitioned());

    // The spec doesn't let the anchor transition, and pattern images switch rather than interpolate.
    EXPECT_TRUE(unevaluated.get<FillOpacity>().hasTransition());
    EXPECT_FALSE(unevaluated.get<FillTranslateAnchor>().hasTransition());
    EXPECT_FALSE(unevaluated.get<FillPattern>().hasTransition());
}
