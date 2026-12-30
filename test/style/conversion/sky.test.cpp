#include <mln/test/util.hpp>

#include <mln/style/conversion/json.hpp>
#include <mln/style/conversion/sky.hpp>
#include <mln/style/conversion_impl.hpp>
#include <mln/style/rapidjson_conversion.hpp>
#include <mln/util/color.hpp>
#include <mln/util/chrono.hpp>
#include <mln/util/rapidjson.hpp>

using namespace mln;
using namespace mln::style;
using namespace mln::style::conversion;

TEST(StyleConversion, Sky) {
    Error error;

    auto parseSky = [&](const std::string& src) {
        return convertJSON<Sky>(src, error);
    };

    {
        // Every property left out takes the style spec's default.
        auto sky = parseSky("{}");
        ASSERT_TRUE(sky);
        EXPECT_TRUE(sky->getSkyColor().isUndefined());
        EXPECT_EQ(Sky::getDefaultSkyColor(), *Color::parse("#88C6FC"));
        EXPECT_EQ(Sky::getDefaultHorizonColor(), Color::white());
        EXPECT_EQ(Sky::getDefaultFogColor(), Color::white());
        EXPECT_EQ(Sky::getDefaultFogGroundBlend(), 0.5f);
        EXPECT_EQ(Sky::getDefaultHorizonFogBlend(), 0.8f);
        EXPECT_EQ(Sky::getDefaultSkyHorizonBlend(), 0.8f);
        EXPECT_EQ(Sky::getDefaultAtmosphereBlend(), 0.8f);
    }

    {
        auto sky = parseSky(R"({
            "sky-color": "#199EF3",
            "horizon-color": "#00ff00",
            "fog-color": "#ff0000",
            "fog-ground-blend": 0.25,
            "horizon-fog-blend": 0,
            "sky-horizon-blend": 1,
            "atmosphere-blend": ["interpolate", ["linear"], ["zoom"], 0, 1, 10, 0],
            "sky-color-transition": {"duration": 400, "delay": 100}
        })");
        ASSERT_TRUE(sky) << error.message;
        ASSERT_TRUE(sky->getSkyColor().isConstant());
        EXPECT_EQ(sky->getSkyColor().asConstant(), *Color::parse("#199EF3"));
        EXPECT_EQ(sky->getHorizonColor().asConstant(), *Color::parse("#00ff00"));
        EXPECT_EQ(sky->getFogColor().asConstant(), Color::red());
        EXPECT_EQ(sky->getFogGroundBlend().asConstant(), 0.25f);
        EXPECT_EQ(sky->getHorizonFogBlend().asConstant(), 0.0f);
        EXPECT_EQ(sky->getSkyHorizonBlend().asConstant(), 1.0f);
        ASSERT_TRUE(sky->getAtmosphereBlend().isExpression());
        EXPECT_FALSE(sky->getAtmosphereBlend().asExpression().isZoomConstant());
        EXPECT_EQ(sky->getSkyColorTransition().duration, mln::Duration(mln::Milliseconds(400)));
        EXPECT_EQ(sky->getSkyColorTransition().delay, mln::Duration(mln::Milliseconds(100)));

        const mln::JSValue fogColor("blue");
        EXPECT_FALSE(sky->setProperty("fog-color", &fogColor));
        EXPECT_EQ(sky->getFogColor().asConstant(), Color::blue());
        EXPECT_NE(sky->getProperty("fog-color").getKind(), StyleProperty::Kind::Undefined);
        EXPECT_EQ(sky->getProperty("fog-color").getValue(), Color::blue().serialize());
        EXPECT_EQ(sky->getProperty("fog-ground-blend").getValue(), mln::Value(0.25));
        EXPECT_EQ(sky->getProperty("fog-colour").getKind(), StyleProperty::Kind::Undefined);
    }

    {
        auto sky = parseSky("[]");
        EXPECT_FALSE(sky);
        EXPECT_EQ(error.message, "sky must be an object");
    }

    {
        auto sky = parseSky(R"({"sky-color": 3})");
        EXPECT_FALSE(sky);
    }

    {
        // A key the sky does not know is left out and the rest kept, as root light and terrain do: a
        // key added to the spec later does not hide the sky.
        auto sky = parseSky(R"({"sky-colour": "red", "sky-color": "#00ff00"})");
        ASSERT_TRUE(sky) << error.message;
        EXPECT_EQ(sky->getSkyColor().asConstant(), *Color::parse("#00ff00"));
        EXPECT_TRUE(sky->getFogColor().isUndefined());
    }

    {
        // Set at runtime, an unknown property is an error that names it.
        Sky sky;
        const mln::JSValue red("red");
        const std::optional<Error> setError = sky.setProperty("sky-colour", &red);
        ASSERT_TRUE(setError);
        EXPECT_EQ(setError->message, "sky doesn't support property 'sky-colour'");
    }
}
