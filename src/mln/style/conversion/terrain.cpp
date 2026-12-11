#include <mln/style/conversion/terrain.hpp>
#include <mln/style/conversion/constant.hpp>
#include <mln/style/conversion_impl.hpp>

#include <cmath>
#include <limits>

namespace mln {
namespace style {
namespace conversion {

std::optional<Terrain> Converter<Terrain>::operator()(const Convertible& value, Error& error) const {
    if (!isObject(value)) {
        error.message = "terrain must be an object";
        return std::nullopt;
    }

    // Parse source (required)
    std::optional<Convertible> sourceValue = objectMember(value, "source");
    if (!sourceValue) {
        error.message = "terrain must have a source";
        return std::nullopt;
    }

    std::optional<std::string> source = toString(*sourceValue);
    if (!source) {
        error.message = "terrain source must be a string";
        return std::nullopt;
    }

    // Parse exaggeration (optional, default: 1.0)
    float exaggeration = 1.0f;
    std::optional<Convertible> exaggerationValue = objectMember(value, "exaggeration");
    if (exaggerationValue) {
        std::optional<double> converted = toDouble(*exaggerationValue);
        if (!converted) {
            error.message = "terrain exaggeration must be a number";
            return std::nullopt;
        }
        // The spec's minimum is 0. A negative or non-finite value is invalid, as in maplibre-gl-js.
        if (!std::isfinite(*converted) || *converted < 0.0 || *converted > std::numeric_limits<float>::max()) {
            error.message = "terrain exaggeration must be a number of 0 or more";
            return std::nullopt;
        }
        exaggeration = static_cast<float>(*converted);
    }

    return Terrain(*source, exaggeration);
}

} // namespace conversion
} // namespace style
} // namespace mln
