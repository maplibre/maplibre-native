#include <mln/map/rendered_feature_properties.hpp>

#include <mln/tile/geometry_tile_data.hpp>

#include <utility>

namespace mln {

RenderedFeatureProperties RenderedFeatureProperties::all() {
    return {Mode::All, nullptr};
}

RenderedFeatureProperties RenderedFeatureProperties::none() {
    return {Mode::None, nullptr};
}

bool RenderedFeatureProperties::captures(std::string_view name) const {
    switch (mode) {
        case Mode::All:
            return true;
        case Mode::None:
            return false;
        case Mode::Named:
            return names && names->contains(std::string(name));
    }
    return false;
}

std::shared_ptr<const PropertyMap> RenderedFeatureProperties::capture(const GeometryTileFeature& feature) const {
    if (mode == Mode::None) {
        return nullptr;
    }
    if (mode == Mode::All) {
        return std::make_shared<const PropertyMap>(feature.getProperties());
    }

    auto selected = std::make_shared<PropertyMap>();
    for (const auto& name : *names) {
        if (auto value = feature.getValue(name)) {
            selected->emplace(name, std::move(*value));
        }
    }
    return selected->empty() ? nullptr : selected;
}

} // namespace mln
