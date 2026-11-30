#pragma once

#include <hs/core/presentation_event.hpp>
#include <hs/render_data/render_snapshot_values.hpp>
#include <hs/render_data/render_package.hpp>
#include <hs/render_data/render_instance_lookup.hpp>
#include <hs/render_data/vfx_frame_input.hpp>
#include <hs/runtime/vfx_image.hpp>

#include <array>
#include <cstdint>
#include <cstddef>
#include <optional>
#include <span>
#include <memory_resource>
#include <unordered_map>
#include <vector>

namespace hs { class VfxCatalog; }

namespace hs::runtime_detail
{
#if defined(HS_DEVELOPMENT_TOOLS)
// Uses the same immutable identity-to-owner binding as normal presentation.
[[nodiscard]] std::optional<PersistentVfxKind> TestRoomPersistentKind(std::uint64_t effect_id,
    const VfxEffectRecord &effect) noexcept;
#endif

struct VfxTypedFrameInputs
{
    std::vector<VfxEventInput> events;
    std::vector<VfxPersistentInput> persistent;
    std::size_t unsupported_input_count{};
};

// Indexes ordered row identities of the retained publication pair, never its addresses.
// Duplicate identities retain the first source-order match; unidentified inputs rebuild.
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

    // Returns whether the publication indexes were rebuilt; unknown identities always rebuild.
    bool Prepare(Key key, std::span<const PersistentVfxVisual> previous,
                 std::span<const PersistentVfxVisual> current,
                 std::span<const RenderInstance> instances,
                 std::span<const CapturedRenderInstance> captures);
    [[nodiscard]] const PersistentVfxVisual *Previous(
        std::uint64_t stable_id, PersistentVfxKind kind, std::span<const PersistentVfxVisual> rows) const noexcept;
    [[nodiscard]] const PersistentVfxVisual *Current(
        std::uint64_t stable_id, PersistentVfxKind kind,
        std::span<const PersistentVfxVisual> rows) const noexcept;
    [[nodiscard]] std::span<const std::size_t> CurrentAliases() const noexcept { return current_aliases_; }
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
    // Every publication clears and refills these maps; a pool keeps their
    // nodes across publications instead of one malloc/free per row.
    // Declared before the maps so it outlives them.
    std::pmr::unsynchronized_pool_resource node_pool_;
    std::pmr::unordered_map<VisualKey, std::size_t, VisualHash> previous_{&node_pool_};
    std::pmr::unordered_map<VisualKey, std::size_t, VisualHash> current_{&node_pool_};
    std::vector<std::size_t> current_aliases_;
    std::vector<VisualKey> current_keys_;
    std::pmr::unordered_map<std::uint64_t, std::size_t> instances_{&node_pool_};
    std::pmr::unordered_map<CaptureKey, std::size_t, CaptureHash> captures_{&node_pool_};
};

// Convert the presentation contracts into typed v4 renderer inputs. The
// function owns no state and does not create a lifetime or geometry value when
// the source contract does not provide one.
void BuildVfxTypedFrameInputs(
    const VfxCatalog &catalog,
    std::span<const PresentationEvent> events,
    std::span<const PersistentVfxVisual> current,
    std::span<const PersistentVfxVisual> previous,
    Tick current_tick, double display_tick,
    VfxTypedFrameInputs &result,
    const PreparedPairFacts &pair_facts,
    float interpolation = 1.0f, VfxQuality quality = VfxQuality::High);


struct SnapshotParticleScratch
{
    struct StatusEpisodes
    {
        std::uint64_t entity_render_id{};
        std::array<const PersistentVfxVisual *, 4> rows{};
        std::uint32_t covered{};
    };
    RenderInstanceLookup previous, current;
    std::vector<std::uint8_t> ground_routes;
    // Reused every world step: sorted ids and per-entity status rows instead
    // of per-call node containers.
    std::vector<std::uint64_t> ribbon_head_ids, ribbon_projectile_ids;
    std::vector<StatusEpisodes> status_episodes;
};

// Expand snapshot births once for the native batch, after decoded births.
void AppendPersistentSnapshotParticleBirths(
    const RenderSnapshotPair &snapshots, const RenderVfxFrameInput &typed,
    Tick stateful_target, Tick last_accepted_target, bool reset,
    float interpolation, const RendererVfxSpriteBindings &sprite_bindings,
    bool preview, const PreparedPairFacts &pair_facts,
    SnapshotParticleScratch &scratch, std::vector<ParticleSpawnCommand> &output);

// Retain only the captured endpoints of a successful second retreat. The
// movement is instantaneous in gameplay; fixed authored seconds own the fade.
// Clear on session reset.
class VfxUpgradeMovementState
{
  public:
    void Append(
        const VfxCatalog &catalog,
        std::span<const PresentationEvent> dispatched_events,
        Tick current_tick, double display_tick, std::vector<VfxPersistentInput> &output,
        VfxQuality quality = VfxQuality::High);
    void Clear() noexcept { owners_.clear(); }

  private:
    struct Owner
    {
        VfxPersistentInput input;
        Tick started{};
        float seconds{};
    };
    std::vector<Owner> owners_;
};

// Refresh one retained warning event from its authoritative persistent owner.
// False means its owner/recipe/age contract is no longer retainable.
[[nodiscard]] bool RefreshVfxGroundEventOwner(
    VfxEventInput &event, std::span<const PersistentVfxVisual> owners,
    Tick current_tick, double display_tick, const PreparedPairFacts &pair_facts,
    std::span<const PersistentVfxVisual> previous = {}, float interpolation = 1.0f);




} // namespace hs::runtime_detail
