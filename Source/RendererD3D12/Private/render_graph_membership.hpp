#pragma once

#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>
#include <vector>

namespace hs::render_graph
{
struct ResourceAlias
{
    const void *native{};
    std::uint32_t index{}, group{};
};

inline void CanonicalizeResourceAliases(std::span<ResourceAlias> aliases)
{
    std::sort(aliases.begin(), aliases.end(), [](const ResourceAlias &a, const ResourceAlias &b) {
        if (a.native != b.native) return std::less<const void *>{}(a.native, b.native);
        return a.index < b.index;
    });
    const void *previous{};
    std::uint32_t group{};
    for (auto &alias : aliases)
    {
        if (!alias.native) { alias.group = 0; continue; }
        if (alias.native != previous)
        {
            previous = alias.native;
            group = alias.index + 1;
        }
        alias.group = group;
    }
}

inline bool AppendUniqueBatchResource(std::vector<std::uint32_t> &ordered,
    std::vector<std::uint64_t> &membership, std::uint32_t resource,
    [[maybe_unused]] std::size_t resource_count)
{
    const auto word_index = static_cast<std::size_t>(resource / 64u);
    assert(resource < resource_count && word_index < membership.size());
    const auto mask = std::uint64_t{1} << (resource % 64u);
    auto &word = membership[word_index];
    if ((word & mask) != 0) return false;
    ordered.push_back(resource);
    word |= mask;
    return true;
}

}
