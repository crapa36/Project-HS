#pragma once

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace hs::render_graph
{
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
