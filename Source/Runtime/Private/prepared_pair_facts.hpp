#pragma once
#include <hs/render_data/render_snapshot_values.hpp>
#include <cstddef>
#include <cstdint>
#include <memory_resource>
#include <span>
#include <unordered_map>
#include <vector>

namespace hs::runtime_detail
{
// Finds the rows of the two snapshots being shown by identity.
class PreparedPairFacts
{
  public:
    struct Key
    {
        std::uint64_t session_id{};
        Sequence previous_publication{}, current_publication{};
        std::size_t previous_count{}, current_count{}, instance_count{}, capture_count{};
        bool operator==(const Key &) const = default;
    };

    bool Prepare(Key key, std::span<const PersistentVfxVisual> previous,
                 std::span<const PersistentVfxVisual> current,
                 std::span<const RenderInstance> instances,
                 std::span<const CapturedRenderInstance> captures);
    [[nodiscard]] const PersistentVfxVisual *Previous(
        std::uint64_t stable_id, PersistentVfxKind kind, std::span<const PersistentVfxVisual> rows) const noexcept;
    [[nodiscard]] const PersistentVfxVisual *Current(
        std::uint64_t stable_id, PersistentVfxKind kind,
        std::span<const PersistentVfxVisual> rows) const noexcept;
    [[nodiscard]] const RenderInstance *Instance(
        std::uint64_t stable_id, std::span<const RenderInstance> rows) const noexcept;
    [[nodiscard]] const CapturedRenderInstance *Capture(
        std::uint64_t session_id, Sequence sequence, Tick tick, std::uint64_t entity_id,
        std::span<const CapturedRenderInstance> rows) const noexcept;

  private:
    struct VisualKey
    {
        std::uint64_t stable_id{};
        PersistentVfxKind kind{};
        bool operator==(const VisualKey &) const = default;
    };
    struct VisualHash
    {
        std::size_t operator()(const VisualKey &key) const noexcept;
    };
    struct CaptureKey
    {
        std::uint64_t session_id{};
        Sequence sequence{};
        Tick tick{};
        std::uint64_t entity_id{};
        bool operator==(const CaptureKey &) const = default;
    };
    struct CaptureHash
    {
        std::size_t operator()(const CaptureKey &key) const noexcept;
    };
    Key key_{};
    bool prepared_{};
    std::pmr::unsynchronized_pool_resource node_pool_;
    std::pmr::unordered_map<VisualKey, std::size_t, VisualHash> previous_{&node_pool_};
    std::pmr::unordered_map<VisualKey, std::size_t, VisualHash> current_{&node_pool_};
    std::vector<VisualKey> current_keys_;
    std::pmr::unordered_map<std::uint64_t, std::size_t> instances_{&node_pool_};
    std::pmr::unordered_map<CaptureKey, std::size_t, CaptureHash> captures_{&node_pool_};
};
}
