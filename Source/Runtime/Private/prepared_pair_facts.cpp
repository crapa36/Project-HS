#include "prepared_pair_facts.hpp"
#include <algorithm>
#include <functional>

namespace hs::runtime_detail
{
std::size_t PreparedPairFacts::VisualHash::operator()(const VisualKey &key) const noexcept
{
    return std::hash<std::uint64_t>{}(key.stable_id ^
        (static_cast<std::uint64_t>(key.kind) << 56));
}

std::size_t PreparedPairFacts::CaptureHash::operator()(const CaptureKey &key) const noexcept
{
    auto hash = std::hash<std::uint64_t>{}(key.session_id);
    const auto mix = [&](std::uint64_t value) {
        hash ^= std::hash<std::uint64_t>{}(value) + 0x9e3779b97f4a7c15ull +
            (hash << 6) + (hash >> 2);
    };
    mix(key.sequence); mix(key.tick); mix(key.entity_id);
    return hash;
}

bool PreparedPairFacts::Prepare(Key key,
    std::span<const PersistentVfxVisual> previous,
    std::span<const PersistentVfxVisual> current,
    std::span<const RenderInstance> instances,
    std::span<const CapturedRenderInstance> captures)
{
    key.previous_count = previous.size();
    key.current_count = current.size();
    key.instance_count = instances.size();
    key.capture_count = captures.size();
    const bool identified = key.current_publication != 0 &&
        (previous.empty() || key.previous_publication != 0);
    if (prepared_ && identified && key_ == key) return false;
    const bool slide = prepared_ && identified && !previous.empty() &&
        previous.size() == current_keys_.size() &&
        std::equal(previous.begin(), previous.end(), current_keys_.begin(),
            [](const PersistentVfxVisual &row, const VisualKey &key) noexcept {
                return row.stable_id == key.stable_id && row.kind == key.kind;
            });
    prepared_ = false;
    if (slide) previous_.swap(current_);
    else
    {
        previous_.clear();
        previous_.reserve(previous.size());
        for (std::size_t i = 0; i < previous.size(); ++i)
            previous_.try_emplace({previous[i].stable_id, previous[i].kind}, i);
    }
    current_.clear(); current_keys_.clear(); instances_.clear(); captures_.clear();
    current_.reserve(current.size());
    current_keys_.reserve(current.size());
    instances_.reserve(instances.size()); captures_.reserve(captures.size());
    for (std::size_t i = 0; i < current.size(); ++i)
    {
        current_keys_.push_back({current[i].stable_id, current[i].kind});
        current_.try_emplace(current_keys_.back(), i);
    }
    for (std::size_t i = 0; i < instances.size(); ++i)
        instances_.try_emplace(instances[i].stable_id, i);
    for (std::size_t i = 0; i < captures.size(); ++i)
        captures_.try_emplace({captures[i].session_id, captures[i].sequence,
                               captures[i].tick, captures[i].source_entity_id}, i);
    key_ = key;
    prepared_ = true;
    return true;
}

const PersistentVfxVisual *PreparedPairFacts::Previous(
    std::uint64_t stable_id, PersistentVfxKind kind,
    std::span<const PersistentVfxVisual> rows) const noexcept
{
    const auto found = previous_.find({stable_id, kind});
    return found != previous_.end() && found->second < rows.size() ? &rows[found->second] : nullptr;
}

const PersistentVfxVisual *PreparedPairFacts::Current(
    std::uint64_t stable_id, PersistentVfxKind kind,
    std::span<const PersistentVfxVisual> rows) const noexcept
{
    const auto found = current_.find({stable_id, kind});
    return found != current_.end() && found->second < rows.size() ? &rows[found->second] : nullptr;
}

const RenderInstance *PreparedPairFacts::Instance(
    std::uint64_t stable_id, std::span<const RenderInstance> rows) const noexcept
{
    const auto found = instances_.find(stable_id);
    return found != instances_.end() && found->second < rows.size() ? &rows[found->second] : nullptr;
}

const CapturedRenderInstance *PreparedPairFacts::Capture(
    std::uint64_t session_id, Sequence sequence, Tick tick, std::uint64_t entity_id,
    std::span<const CapturedRenderInstance> rows) const noexcept
{
    const auto found = captures_.find({session_id, sequence, tick, entity_id});
    return found != captures_.end() && found->second < rows.size() ? &rows[found->second] : nullptr;
}
}
