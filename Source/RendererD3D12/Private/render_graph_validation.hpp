#pragma once

#include "render_graph.hpp"

#include <array>
#include <span>
#include <utility>
#include <variant>
#include <vector>

namespace hs::render_graph
{
struct ResourceUse
{
    ResourceVersion predecessor;
    ResourceVersion successor;
    Access access{};
    bool writes{};
    bool reads{};
    std::variant<std::monostate, BufferRange, TextureSubresourceRange> range;
};

struct ResourceInfo
{
    ResourceKind kind{};
    bool initialized{};
    std::uint64_t buffer_size{};
    std::uint32_t mip_count{1};
    std::uint32_t array_count{1};
    std::uint32_t plane_count{1};
    bool final_set{};
    ResourceVersion final_version{};
    std::uint64_t allocation_size{};
    std::uint64_t allocation_alignment{};
    std::uint32_t heap_class{};
    std::string_view name;
};

struct PassInfo
{
    std::uint32_t id{};
    QueueHint queue{};
    bool has_execute{};
    std::span<const ResourceUse> uses;
};

struct QueueDependency
{
    std::uint32_t producer{};
    std::uint32_t consumer{};
};

struct CompiledSchedule
{
    std::vector<std::uint32_t> execution_order;
    std::array<std::vector<std::uint32_t>, 3> queue_orders;
    std::vector<QueueDependency> cross_queue_dependencies;
    std::vector<std::pair<std::uint32_t, std::uint32_t>> explicit_ordering;
    std::vector<std::vector<std::uint32_t>> predecessors;

    void Clear() noexcept
    {
        execution_order.clear();
        for (auto &order : queue_orders) order.clear();
        cross_queue_dependencies.clear();
        explicit_ordering.clear();
        predecessors.clear();
    }
};

struct AliasGroup
{
    std::vector<std::uint32_t> resources;
    std::uint64_t size{};
    std::uint64_t alignment{};
    std::uint32_t heap_class{};
};

struct AliasPlan
{
    static constexpr std::uint32_t kExcluded = UINT32_MAX;

    std::vector<AliasGroup> groups;
    std::vector<std::uint32_t> resource_groups;
    std::uint64_t transient_bytes_without_aliasing{};
    std::uint64_t transient_backing_bytes{};
    std::uint32_t alias_activation_count{};

    void Clear() noexcept
    {
        groups.clear();
        resource_groups.clear();
        transient_bytes_without_aliasing = 0;
        transient_backing_bytes = 0;
        alias_activation_count = 0;
    }
};

[[nodiscard]] Result Compile(std::span<const ResourceInfo> resources,
                             std::span<const PassInfo> passes,
                             CompiledSchedule &schedule,
                             std::span<const std::pair<std::uint32_t, std::uint32_t>> ordering = {});

[[nodiscard]] Result PlanTransientAliases(std::span<const ResourceInfo> resources,
                                           std::span<const PassInfo> passes,
                                           const CompiledSchedule &schedule,
                                           AliasPlan &plan);
}
