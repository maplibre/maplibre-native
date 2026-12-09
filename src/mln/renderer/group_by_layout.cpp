#include <mln/renderer/group_by_layout.hpp>
#include <mln/util/hash.hpp>
#include <mln/util/instrumentation.hpp>
#include <mln/style/filter.hpp>

#include <mln/style/conversion/stringify.hpp>
#include <mln/util/rapidjson.hpp>

#include <rapidjson/writer.h>
#include <rapidjson/stringbuffer.h>

#include <algorithm>
#include <cstdint>
#include <cstring>

namespace mln {

bool LayoutGroupKey::operator==(const LayoutGroupKey& other) const {
    // Fast path: compare pointers and scalars first
    if (typeInfo != other.typeInfo) return false;
    if (minZoom != other.minZoom) return false;
    if (maxZoom != other.maxZoom) return false;
    if (visibility != other.visibility) return false;

    // Compare source strings
    if (source != other.source) return false;
    if (sourceLayer != other.sourceLayer) return false;

    // Filter comparison: the same expression object, or at least the same content hash. A hash
    // match is not proof of equality, but every layer type that reads a filter compares it in
    // hasLayoutDifference below, so comparing the expressions here too would walk both trees twice
    // for every layer that joins a group.
    if (filterExpression != other.filterExpression) {
        if (!filterExpression || !other.filterExpression || filterHash != other.filterHash) return false;
    }

    return !impl->hasLayoutDifference(*other.impl);
}

namespace {

LayoutGroupKey createGroupKey(const style::Layer::Impl& impl) {
    LayoutGroupKey key;
    key.typeInfo = impl.getTypeInfo();
    key.source = impl.source;
    key.sourceLayer = impl.sourceLayer;
    key.minZoom = impl.minZoom;
    key.maxZoom = impl.maxZoom;
    key.visibility = impl.visibility;
    key.filterExpression = impl.filter.expression ? impl.filter.expression->get() : nullptr;
    key.filterHash = impl.filter.hash();
    key.impl = &impl;
    return key;
}

} // anonymous namespace

GroupMap groupLayers(const std::vector<Immutable<style::LayerProperties>>& layers) {
    MLN_TRACE_FUNC();

    GroupMap groupMap;
    groupMap.reserve(layers.size());

    for (auto layer : layers) {
        groupMap[createGroupKey(*layer->baseImpl)].push_back(std::move(layer));
    }
    return groupMap;
}

} // namespace mln

namespace {

// A cheap hash for source and source layer names: their length and their first and last eight
// bytes. Equal names hash equal, and names that only differ in the middle share a slot, which
// operator== tells apart. Running a full string hash over both names of every layer was the
// largest cost of grouping a real style.
std::size_t hashName(std::string_view name) noexcept {
    std::uint64_t head = 0;
    std::uint64_t tail = 0;
    if (name.size() >= sizeof(head)) {
        std::memcpy(&head, name.data(), sizeof(head));
        std::memcpy(&tail, name.data() + name.size() - sizeof(tail), sizeof(tail));
    } else {
        for (const char c : name) head = head * 131 + static_cast<unsigned char>(c);
        tail = head;
    }
    std::size_t seed = name.size();
    mln::util::hash_combine(seed, head);
    mln::util::hash_combine(seed, tail);
    return seed;
}

// std::hash<float> runs a byte hash over the value. 0.0 and -0.0 compare equal, so they hash alike.
std::size_t hashZoom(float zoom) noexcept {
    std::uint32_t bits = 0;
    if (zoom != 0.0f) std::memcpy(&bits, &zoom, sizeof(bits));
    return bits;
}

} // namespace

// std::hash specialization (outside namespace)
std::size_t std::hash<mln::LayoutGroupKey>::operator()(const mln::LayoutGroupKey& key) const noexcept {
    using mln::util::hash_combine;

    std::size_t seed = 0;

    // Hash stable pointers, scalars and the filter's content hash (NOT layout)
    hash_combine(seed, reinterpret_cast<std::size_t>(key.typeInfo));
    hash_combine(seed, hashName(key.source));
    hash_combine(seed, hashName(key.sourceLayer));
    hash_combine(seed, hashZoom(key.minZoom));
    hash_combine(seed, hashZoom(key.maxZoom));
    hash_combine(seed, static_cast<bool>(key.visibility));
    // The filter's address differs between layers with equal filters, since every layer parses its
    // own; its content hash does not.
    hash_combine(seed, key.filterHash);

    // Note: We intentionally DON'T hash the layout here
    // This means keys with same source/zoom/type/filter but different layouts
    // will hash to the same bucket, then operator== distinguishes them

    return seed;
}
