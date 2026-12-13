#pragma once

#include <mln/util/containers.hpp>
#include <mln/util/feature.hpp>

#include <concepts>
#include <initializer_list>
#include <memory>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace mln {

class GeometryTileFeature;

/**
 * Which source properties to copy when rendered feature retention is enabled.
 * The default copies every property.
 */
class RenderedFeatureProperties {
public:
    /// Copy every source property.
    static RenderedFeatureProperties all();
    /// Copy no source properties. Feature ids and bounds are still retained.
    static RenderedFeatureProperties none();

    /// Copy only the named source properties. Names that a feature does not have are omitted.
    /// `names` is any iterable range of values that can construct a string.
    template <std::ranges::input_range Range>
        requires std::constructible_from<std::string, std::ranges::range_reference_t<Range>>
    static RenderedFeatureProperties named(Range&& names) {
        return fromNames(std::forward<Range>(names));
    }

    /// Brace-initializer form of @ref named, such as `named({"name", "class"})`.
    template <typename Name>
        requires std::constructible_from<std::string, const Name&>
    static RenderedFeatureProperties named(std::initializer_list<Name> names) {
        return fromNames(names);
    }

    bool capturesAll() const { return mode == Mode::All; }
    bool capturesNone() const { return mode == Mode::None; }
    bool captures(std::string_view name) const;

    /// Names retained when a subset is selected. Empty when every property or no properties are retained.
    std::vector<std::string> selectedNames() const;

    /// Properties to retain for one feature. Empty when capture is disabled or nothing matched.
    std::shared_ptr<const PropertyMap> capture(const GeometryTileFeature&) const;

private:
    enum class Mode {
        All,
        None,
        Named
    };

    using NameSet = unordered_set<std::string>;

    RenderedFeatureProperties(Mode mode_, std::shared_ptr<const NameSet> names_)
        : mode(mode_),
          names(std::move(names_)) {}

    template <typename Range>
    static RenderedFeatureProperties fromNames(Range&& names) {
        auto selected = std::make_shared<NameSet>();
        for (auto&& name : names) {
            selected->emplace(std::string(std::forward<decltype(name)>(name)));
        }
        if (selected->empty()) {
            return none();
        }
        return {Mode::Named, std::move(selected)};
    }

    Mode mode = Mode::All;
    std::shared_ptr<const NameSet> names;
};

} // namespace mln
