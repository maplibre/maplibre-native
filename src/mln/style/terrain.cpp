#include <mln/style/terrain.hpp>
#include <mln/style/terrain_impl.hpp>
#include <mln/style/terrain_observer.hpp>
#include <mln/util/logging.hpp>
#include <cmath>
#include <utility>

namespace mln {
namespace style {

namespace {
TerrainObserver nullObserver;

// The spec's minimum is 0. A negative or non-finite value draws a blank map, so it is not taken.
bool isValidExaggeration(float exaggeration) {
    if (std::isfinite(exaggeration) && exaggeration >= 0.0f) {
        return true;
    }
    Log::Warning(Event::Style, "terrain exaggeration must be a number of 0 or more");
    return false;
}
} // namespace

Terrain::Terrain(Immutable<Terrain::Impl> impl_)
    : impl(std::move(impl_)),
      observer(&nullObserver) {}

Terrain::Terrain()
    : Terrain(makeMutable<Impl>()) {}

Terrain::Terrain(const std::string& sourceID, float exaggeration)
    : Terrain(makeMutable<Impl>(sourceID, isValidExaggeration(exaggeration) ? exaggeration : 0.0f)) {}

Terrain::~Terrain() = default;

void Terrain::setObserver(TerrainObserver* observer_) {
    observer = observer_ ? observer_ : &nullObserver;
}

Mutable<Terrain::Impl> Terrain::mutableImpl() const {
    return makeMutable<Impl>(*impl);
}

std::string Terrain::getSource() const {
    return impl->sourceID;
}

void Terrain::setSource(const std::string& sourceID) {
    auto impl_ = mutableImpl();
    impl_->sourceID = sourceID;
    impl = std::move(impl_);
    observer->onTerrainChanged(*this);
}

float Terrain::getExaggeration() const {
    return impl->exaggeration;
}

void Terrain::setExaggeration(float exaggeration) {
    if (!isValidExaggeration(exaggeration)) {
        return;
    }
    auto impl_ = mutableImpl();
    impl_->exaggeration = exaggeration;
    impl = std::move(impl_);
    observer->onTerrainChanged(*this);
}

} // namespace style
} // namespace mln
