#include <mln/style/conversion/sky.hpp>
#include <mln/style/conversion_impl.hpp>

namespace mln {
namespace style {
namespace conversion {

std::optional<Sky> Converter<Sky>::operator()(const Convertible& value, Error& error) const {
    if (!isObject(value)) {
        error.message = "sky must be an object";
        return std::nullopt;
    }

    // Only the spec's keys are read, as for the root light: a key the sky does not know is left out
    Sky sky;
    for (const char* name : {"sky-color",
                             "horizon-color",
                             "fog-color",
                             "fog-ground-blend",
                             "horizon-fog-blend",
                             "sky-horizon-blend",
                             "atmosphere-blend"}) {
        for (const std::string& key : {std::string(name), std::string(name) + "-transition"}) {
            const std::optional<Convertible> member = objectMember(value, key.c_str());
            if (!member) {
                continue;
            }
            const std::optional<Error> memberError = sky.setProperty(key, *member);
            if (memberError) {
                error = *memberError;
                return std::nullopt;
            }
        }
    }

    return {std::move(sky)};
}

} // namespace conversion
} // namespace style
} // namespace mln
