#pragma once

#include <mln/util/chrono.hpp>
#include <mln/util/feature.hpp>
#include <mln/style/transition_options.hpp>

#include <memory>
#include <set>
#include <string>
#include <vector>

namespace mln {

class TransitionParameters {
public:
    TimePoint now;
    style::TransitionOptions transition;
};

/// A change of the style's global state.
class GlobalStateChange {
public:
    /// The state before the change.
    std::shared_ptr<const GlobalStateMap> priorState;

    /// The keys whose values differ between the prior and the current state.
    std::shared_ptr<const std::set<std::string>> changedKeys;
};

} // namespace mln
