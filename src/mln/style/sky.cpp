#include <mln/style/sky.hpp>
#include <mln/style/sky_impl.hpp>
#include <mln/style/sky_observer.hpp>
#include <mln/style/conversion/property_value.hpp>
#include <mln/style/conversion/transition_options.hpp>
#include <mln/style/conversion_impl.hpp>

#include <mapbox/eternal.hpp>

#include <utility>

namespace mln {
namespace style {

namespace {
SkyObserver nullObserver;
} // namespace

Sky::Sky(Immutable<Sky::Impl> impl_)
    : impl(std::move(impl_)),
      observer(&nullObserver) {}

Sky::Sky()
    : Sky(makeMutable<Impl>()) {}

Sky::~Sky() = default;

void Sky::setObserver(SkyObserver* observer_) {
    observer = observer_ ? observer_ : &nullObserver;
}

Mutable<Sky::Impl> Sky::mutableImpl() const {
    return makeMutable<Impl>(*impl);
}

using namespace conversion;

namespace {

enum class Property : uint8_t {
    SkyColor,
    HorizonColor,
    FogColor,
    FogGroundBlend,
    HorizonFogBlend,
    SkyHorizonBlend,
    AtmosphereBlend,
    SkyColorTransition,
    HorizonColorTransition,
    FogColorTransition,
    FogGroundBlendTransition,
    HorizonFogBlendTransition,
    SkyHorizonBlendTransition,
    AtmosphereBlendTransition,
};

constexpr const auto properties = mapbox::eternal::hash_map<mapbox::eternal::string, uint8_t>(
    {{"sky-color", static_cast<uint8_t>(Property::SkyColor)},
     {"horizon-color", static_cast<uint8_t>(Property::HorizonColor)},
     {"fog-color", static_cast<uint8_t>(Property::FogColor)},
     {"fog-ground-blend", static_cast<uint8_t>(Property::FogGroundBlend)},
     {"horizon-fog-blend", static_cast<uint8_t>(Property::HorizonFogBlend)},
     {"sky-horizon-blend", static_cast<uint8_t>(Property::SkyHorizonBlend)},
     {"atmosphere-blend", static_cast<uint8_t>(Property::AtmosphereBlend)},
     {"sky-color-transition", static_cast<uint8_t>(Property::SkyColorTransition)},
     {"horizon-color-transition", static_cast<uint8_t>(Property::HorizonColorTransition)},
     {"fog-color-transition", static_cast<uint8_t>(Property::FogColorTransition)},
     {"fog-ground-blend-transition", static_cast<uint8_t>(Property::FogGroundBlendTransition)},
     {"horizon-fog-blend-transition", static_cast<uint8_t>(Property::HorizonFogBlendTransition)},
     {"sky-horizon-blend-transition", static_cast<uint8_t>(Property::SkyHorizonBlendTransition)},
     {"atmosphere-blend-transition", static_cast<uint8_t>(Property::AtmosphereBlendTransition)}});

} // namespace

std::optional<Error> Sky::setProperty(const std::string& name, const Convertible& value) {
    const auto it = properties.find(name.c_str());
    if (it == properties.end()) {
        return Error{"sky doesn't support property '" + name + "'"};
    }

    Error error;
    switch (static_cast<Property>(it->second)) {
        case Property::SkyColor: {
            auto typedValue = convert<PropertyValue<Color>>(value, error, false, false);
            if (!typedValue) return error;
            setSkyColor(*typedValue);
            return std::nullopt;
        }
        case Property::HorizonColor: {
            auto typedValue = convert<PropertyValue<Color>>(value, error, false, false);
            if (!typedValue) return error;
            setHorizonColor(*typedValue);
            return std::nullopt;
        }
        case Property::FogColor: {
            auto typedValue = convert<PropertyValue<Color>>(value, error, false, false);
            if (!typedValue) return error;
            setFogColor(*typedValue);
            return std::nullopt;
        }
        case Property::FogGroundBlend: {
            auto typedValue = convert<PropertyValue<float>>(value, error, false, false);
            if (!typedValue) return error;
            setFogGroundBlend(*typedValue);
            return std::nullopt;
        }
        case Property::HorizonFogBlend: {
            auto typedValue = convert<PropertyValue<float>>(value, error, false, false);
            if (!typedValue) return error;
            setHorizonFogBlend(*typedValue);
            return std::nullopt;
        }
        case Property::SkyHorizonBlend: {
            auto typedValue = convert<PropertyValue<float>>(value, error, false, false);
            if (!typedValue) return error;
            setSkyHorizonBlend(*typedValue);
            return std::nullopt;
        }
        case Property::AtmosphereBlend: {
            auto typedValue = convert<PropertyValue<float>>(value, error, false, false);
            if (!typedValue) return error;
            setAtmosphereBlend(*typedValue);
            return std::nullopt;
        }
        case Property::SkyColorTransition: {
            auto transition = convert<TransitionOptions>(value, error);
            if (!transition) return error;
            setSkyColorTransition(*transition);
            return std::nullopt;
        }
        case Property::HorizonColorTransition: {
            auto transition = convert<TransitionOptions>(value, error);
            if (!transition) return error;
            setHorizonColorTransition(*transition);
            return std::nullopt;
        }
        case Property::FogColorTransition: {
            auto transition = convert<TransitionOptions>(value, error);
            if (!transition) return error;
            setFogColorTransition(*transition);
            return std::nullopt;
        }
        case Property::FogGroundBlendTransition: {
            auto transition = convert<TransitionOptions>(value, error);
            if (!transition) return error;
            setFogGroundBlendTransition(*transition);
            return std::nullopt;
        }
        case Property::HorizonFogBlendTransition: {
            auto transition = convert<TransitionOptions>(value, error);
            if (!transition) return error;
            setHorizonFogBlendTransition(*transition);
            return std::nullopt;
        }
        case Property::SkyHorizonBlendTransition: {
            auto transition = convert<TransitionOptions>(value, error);
            if (!transition) return error;
            setSkyHorizonBlendTransition(*transition);
            return std::nullopt;
        }
        case Property::AtmosphereBlendTransition: {
            auto transition = convert<TransitionOptions>(value, error);
            if (!transition) return error;
            setAtmosphereBlendTransition(*transition);
            return std::nullopt;
        }
    }
    return Error{"sky doesn't support property '" + name + "'"};
}

StyleProperty Sky::getProperty(const std::string& name) const {
    const auto it = properties.find(name.c_str());
    if (it == properties.end()) {
        return {};
    }

    switch (static_cast<Property>(it->second)) {
        case Property::SkyColor:
            return makeStyleProperty(getSkyColor());
        case Property::HorizonColor:
            return makeStyleProperty(getHorizonColor());
        case Property::FogColor:
            return makeStyleProperty(getFogColor());
        case Property::FogGroundBlend:
            return makeStyleProperty(getFogGroundBlend());
        case Property::HorizonFogBlend:
            return makeStyleProperty(getHorizonFogBlend());
        case Property::SkyHorizonBlend:
            return makeStyleProperty(getSkyHorizonBlend());
        case Property::AtmosphereBlend:
            return makeStyleProperty(getAtmosphereBlend());
        case Property::SkyColorTransition:
            return makeStyleProperty(getSkyColorTransition());
        case Property::HorizonColorTransition:
            return makeStyleProperty(getHorizonColorTransition());
        case Property::FogColorTransition:
            return makeStyleProperty(getFogColorTransition());
        case Property::FogGroundBlendTransition:
            return makeStyleProperty(getFogGroundBlendTransition());
        case Property::HorizonFogBlendTransition:
            return makeStyleProperty(getHorizonFogBlendTransition());
        case Property::SkyHorizonBlendTransition:
            return makeStyleProperty(getSkyHorizonBlendTransition());
        case Property::AtmosphereBlendTransition:
            return makeStyleProperty(getAtmosphereBlendTransition());
    }
    return {};
}

Color Sky::getDefaultSkyColor() {
    return SkySkyColor::defaultValue();
}

PropertyValue<Color> Sky::getSkyColor() const {
    return impl->properties.template get<SkySkyColor>().value;
}

void Sky::setSkyColor(PropertyValue<Color> property) {
    auto impl_ = mutableImpl();
    impl_->properties.template get<SkySkyColor>().value = std::move(property);
    impl = std::move(impl_);
    observer->onSkyChanged(*this);
}

void Sky::setSkyColorTransition(const TransitionOptions& options) {
    auto impl_ = mutableImpl();
    impl_->properties.template get<SkySkyColor>().options = options;
    impl = std::move(impl_);
    observer->onSkyChanged(*this);
}

TransitionOptions Sky::getSkyColorTransition() const {
    return impl->properties.template get<SkySkyColor>().options;
}

Color Sky::getDefaultHorizonColor() {
    return SkyHorizonColor::defaultValue();
}

PropertyValue<Color> Sky::getHorizonColor() const {
    return impl->properties.template get<SkyHorizonColor>().value;
}

void Sky::setHorizonColor(PropertyValue<Color> property) {
    auto impl_ = mutableImpl();
    impl_->properties.template get<SkyHorizonColor>().value = std::move(property);
    impl = std::move(impl_);
    observer->onSkyChanged(*this);
}

void Sky::setHorizonColorTransition(const TransitionOptions& options) {
    auto impl_ = mutableImpl();
    impl_->properties.template get<SkyHorizonColor>().options = options;
    impl = std::move(impl_);
    observer->onSkyChanged(*this);
}

TransitionOptions Sky::getHorizonColorTransition() const {
    return impl->properties.template get<SkyHorizonColor>().options;
}

Color Sky::getDefaultFogColor() {
    return SkyFogColor::defaultValue();
}

PropertyValue<Color> Sky::getFogColor() const {
    return impl->properties.template get<SkyFogColor>().value;
}

void Sky::setFogColor(PropertyValue<Color> property) {
    auto impl_ = mutableImpl();
    impl_->properties.template get<SkyFogColor>().value = std::move(property);
    impl = std::move(impl_);
    observer->onSkyChanged(*this);
}

void Sky::setFogColorTransition(const TransitionOptions& options) {
    auto impl_ = mutableImpl();
    impl_->properties.template get<SkyFogColor>().options = options;
    impl = std::move(impl_);
    observer->onSkyChanged(*this);
}

TransitionOptions Sky::getFogColorTransition() const {
    return impl->properties.template get<SkyFogColor>().options;
}

float Sky::getDefaultFogGroundBlend() {
    return SkyFogGroundBlend::defaultValue();
}

PropertyValue<float> Sky::getFogGroundBlend() const {
    return impl->properties.template get<SkyFogGroundBlend>().value;
}

void Sky::setFogGroundBlend(PropertyValue<float> property) {
    auto impl_ = mutableImpl();
    impl_->properties.template get<SkyFogGroundBlend>().value = std::move(property);
    impl = std::move(impl_);
    observer->onSkyChanged(*this);
}

void Sky::setFogGroundBlendTransition(const TransitionOptions& options) {
    auto impl_ = mutableImpl();
    impl_->properties.template get<SkyFogGroundBlend>().options = options;
    impl = std::move(impl_);
    observer->onSkyChanged(*this);
}

TransitionOptions Sky::getFogGroundBlendTransition() const {
    return impl->properties.template get<SkyFogGroundBlend>().options;
}

float Sky::getDefaultHorizonFogBlend() {
    return SkyHorizonFogBlend::defaultValue();
}

PropertyValue<float> Sky::getHorizonFogBlend() const {
    return impl->properties.template get<SkyHorizonFogBlend>().value;
}

void Sky::setHorizonFogBlend(PropertyValue<float> property) {
    auto impl_ = mutableImpl();
    impl_->properties.template get<SkyHorizonFogBlend>().value = std::move(property);
    impl = std::move(impl_);
    observer->onSkyChanged(*this);
}

void Sky::setHorizonFogBlendTransition(const TransitionOptions& options) {
    auto impl_ = mutableImpl();
    impl_->properties.template get<SkyHorizonFogBlend>().options = options;
    impl = std::move(impl_);
    observer->onSkyChanged(*this);
}

TransitionOptions Sky::getHorizonFogBlendTransition() const {
    return impl->properties.template get<SkyHorizonFogBlend>().options;
}

float Sky::getDefaultSkyHorizonBlend() {
    return SkySkyHorizonBlend::defaultValue();
}

PropertyValue<float> Sky::getSkyHorizonBlend() const {
    return impl->properties.template get<SkySkyHorizonBlend>().value;
}

void Sky::setSkyHorizonBlend(PropertyValue<float> property) {
    auto impl_ = mutableImpl();
    impl_->properties.template get<SkySkyHorizonBlend>().value = std::move(property);
    impl = std::move(impl_);
    observer->onSkyChanged(*this);
}

void Sky::setSkyHorizonBlendTransition(const TransitionOptions& options) {
    auto impl_ = mutableImpl();
    impl_->properties.template get<SkySkyHorizonBlend>().options = options;
    impl = std::move(impl_);
    observer->onSkyChanged(*this);
}

TransitionOptions Sky::getSkyHorizonBlendTransition() const {
    return impl->properties.template get<SkySkyHorizonBlend>().options;
}

float Sky::getDefaultAtmosphereBlend() {
    return SkyAtmosphereBlend::defaultValue();
}

PropertyValue<float> Sky::getAtmosphereBlend() const {
    return impl->properties.template get<SkyAtmosphereBlend>().value;
}

void Sky::setAtmosphereBlend(PropertyValue<float> property) {
    auto impl_ = mutableImpl();
    impl_->properties.template get<SkyAtmosphereBlend>().value = std::move(property);
    impl = std::move(impl_);
    observer->onSkyChanged(*this);
}

void Sky::setAtmosphereBlendTransition(const TransitionOptions& options) {
    auto impl_ = mutableImpl();
    impl_->properties.template get<SkyAtmosphereBlend>().options = options;
    impl = std::move(impl_);
    observer->onSkyChanged(*this);
}

TransitionOptions Sky::getAtmosphereBlendTransition() const {
    return impl->properties.template get<SkyAtmosphereBlend>().options;
}

} // namespace style
} // namespace mln
