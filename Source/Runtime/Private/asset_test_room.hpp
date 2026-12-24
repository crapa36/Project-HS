#pragma once

#if defined(HS_DEVELOPMENT_TOOLS)
#include <hs/render_data/material_schema.hpp>
#include <hs/render_data/render_snapshot_values.hpp>
#include <hs/presentation/projector.hpp>
#include <hs/renderer/renderer.hpp>
#include "vfx_typed_frame_adapter.hpp"
#include "vfx_payloads.hpp"
#include <algorithm>
#include <cmath>
#include <format>
#include <limits>
#include <string>
#include <vector>

namespace hs::runtime_detail
{
struct AssetTestRoom
{
    enum class Group : std::uint8_t { Animation, Model, Vfx };
    struct Entry
    {
        RenderMesh mesh{};
        std::uint32_t variant{};
        CharacterAnimationClip clip{};
        AssetId named_clip{};
        std::string name;
        float duration{1};
        std::uint64_t effect_id{};
        std::uint32_t effect_handle{};
        VfxPayloadKind payload_kind{};
        std::optional<PersistentVfxKind> owner_kind;
        Float3 scale{1, 1, 1};
        Float3 position{};
        float yaw{};
        std::uint32_t color{0xffffffffu};
        Group group{Group::Animation};
        float capture_distance{8};
        bool fixed_pose{};
        bool screen_effect{};
        float projectile_radius{.2f};
        bool bow_height{};
    };
    static constexpr std::uint64_t kPlayerRenderId = 1ull << 60;
    static constexpr float kBowHeight = 1.05f;
    static constexpr float kIsolatedProjectileSpeed = 6.0f;
    std::vector<Entry> entries;
    std::vector<RenderInstance> floors;
    std::vector<RenderInstance> instances;
    std::vector<AnimationPoseRef> poses;
    std::vector<RenderInstance> previous_instances;
    std::vector<AnimationPoseRef> previous_poses;
    std::vector<PersistentVfxVisual> persistent, previous_persistent;
    std::vector<CapturedRenderInstance> captures;
    std::vector<std::uint64_t> last_event_cycles;
    std::vector<std::uint64_t> prepared_cycles;
    std::vector<Tick> station_starts;
    std::optional<std::size_t> active_screen_station;

    explicit AssetTestRoom(const std::vector<RendererCharacterAnimationClip> &clips,
        const std::vector<RendererLegacyCharacterAnimationClip> &legacy_clips, const VfxImage &vfx);

    Result PrepareGround(MeadowGroundQuery &ground) const
    {
        auto terrain = floors;
        for (const auto &entry : entries)
            if (entry.mesh == RenderMesh::MeadowSurface && entry.variant == 0)
            {
                RenderInstance instance{};
                instance.mesh = entry.mesh; instance.environment_variant = entry.variant;
                instance.position = entry.position; instance.scale = entry.scale; instance.yaw = entry.yaw;
                terrain.push_back(instance);
            }
        return ground.Prepare(terrain);
    }

    static std::uint64_t Cycle(double time, float duration) noexcept
    { return static_cast<std::uint64_t>(std::max(0.0, time) / std::max(1.0, double(duration))); }
    static Sequence EventSequence(std::size_t index, std::uint64_t cycle) noexcept
    { return 0x7000000000000000ull | ((std::uint64_t(index + 1) & 0xfffffull) << 32) | (cycle & 0xffffffffull); }
    static std::uint64_t OwnerId(std::size_t index, std::uint64_t cycle) noexcept
    { return 0x6000000000000000ull | ((std::uint64_t(index + 1) & 0xfffffull) << 32) | ((cycle + 1) & 0xffffffffull); }

    [[nodiscard]] std::optional<std::size_t> FindEffect(AssetId effect) const noexcept
    {
        const auto found = std::ranges::find(entries, effect.value, &Entry::effect_id);
        return found == entries.end() ? std::nullopt : std::optional{static_cast<std::size_t>(found - entries.begin())};
    }

    void RestartCycles()
    {
        std::ranges::fill(last_event_cycles, std::numeric_limits<std::uint64_t>::max());
        prepared_cycles = last_event_cycles;
    }

    static bool MovingPayload(VfxPayloadKind kind) noexcept
    { return kind == VfxPayloadKind::Projectile; }

    static bool CharacterPayload(const Entry &entry) noexcept
    {
        return entry.mesh != RenderMesh::Archer || entry.payload_kind == VfxPayloadKind::Entity ||
            entry.payload_kind == VfxPayloadKind::Context;
    }

    static std::uint64_t ActorId(const Entry &entry, std::size_t index, bool isolated) noexcept
    {
        if (isolated && entry.mesh == RenderMesh::Archer) return kPlayerRenderId;
        return entry.group == Group::Vfx ? (2ull << 60) | (0x100000000ull + index + 1) : 0x5400000000000000ull | (index + 1);
    }

    static Float3 ProjectilePosition(const Entry &entry, double time, bool isolated) noexcept
    {
        const auto flight = static_cast<float>(std::fmod(std::max(0.0, time), 2.0));
        const float offset = isolated ? (flight - .5f * std::min(entry.duration, 2.0f)) * kIsolatedProjectileSpeed : flight;
        return {entry.position.x, entry.position.y + kBowHeight, entry.position.z + offset};
    }

    void Prepare(double room_time, Tick current_tick, RenderSnapshotPair &pair, std::optional<std::size_t> isolated_station)
    {
        previous_instances.swap(instances); previous_poses.swap(poses);
        previous_persistent.swap(persistent); instances.clear(); poses.clear(); persistent.clear(); captures.clear();
        for (std::size_t i = 0; !isolated_station && i < pair.current.instances.size(); ++i)
            if (pair.current.instances[i].mesh == RenderMesh::Archer)
            {
                instances.push_back(pair.current.instances[i]);
                for (const auto &source : pair.current.poses)
                    if (source.instance_index == i) { auto pose = source; pose.instance_index = 0; poses.push_back(pose); }
                break;
            }
        instances.insert(instances.end(), floors.begin(), floors.end());
        for (std::size_t index = 0; index < entries.size(); ++index)
        {
            if (isolated_station && *isolated_station != index) continue;
            const auto &entry = entries[index];
            RenderInstance actor{}; actor.mesh = entry.mesh; actor.environment_variant = entry.variant;
            actor.position = entry.position; actor.scale = entry.scale; actor.yaw = entry.yaw; actor.color_rgba = entry.color;
            actor.environment_seed = 41703;
            actor.stable_id = ActorId(entry, index, isolated_station.has_value());
            actor.animation_clip_id = entry.named_clip;
            actor.animation_time_seconds = entry.fixed_pose ? 0.0 : std::fmod(std::max(0.0, room_time), double(entry.duration));
            PopulateRenderInstanceRevisions(actor);
            const auto instance_index = instances.size();
            const bool visible = !isolated_station || CharacterPayload(entry);
            if (visible) instances.push_back(actor);
            AnimationPoseRef pose{}; bool has_pose = false;
            if (visible && !entry.named_clip.value && (actor.mesh == RenderMesh::Archer ||
                (actor.mesh >= RenderMesh::MonsterMelee && actor.mesh <= RenderMesh::BossFinal)))
            {
                pose.instance_index = static_cast<std::uint32_t>(instance_index); pose.clip = entry.clip;
                pose.normalized_time = entry.fixed_pose ? 0.0f : static_cast<float>(std::fmod(std::max(0.0, room_time), double(entry.duration)) / entry.duration);
                pose.revision = DeriveAnimationPoseRevision(pose); poses.push_back(pose); has_pose = true;
            }
            if (!entry.effect_id || !current_tick || room_time < 0) continue;
            const auto cycle = Cycle(room_time, entry.duration);
            if (prepared_cycles[index] != cycle)
            { prepared_cycles[index] = cycle; station_starts[index] = current_tick; }
            const auto start = station_starts[index];
            const auto owner_id = OwnerId(index, cycle);
            if (entry.payload_kind == VfxPayloadKind::Link)
            {
                RenderInstance target{}; target.mesh = RenderMesh::GroundDetail; target.environment_variant = 9;
                target.position = {entry.position.x + 3, entry.position.y, entry.position.z};
                target.stable_id = actor.stable_id ^ 0x10000000ull;
                PopulateRenderInstanceRevisions(target); instances.push_back(target);
            }
            if (MovingPayload(entry.payload_kind) && !isolated_station)
            {
                RenderInstance projectile{}; projectile.mesh = RenderMesh::EnemyProjectile;
                projectile.position = ProjectilePosition(entry, room_time, false);
                projectile.scale = {.2f, .2f, .2f}; projectile.stable_id = 0x5500000000000000ull | (index + 1);
                PopulateRenderInstanceRevisions(projectile); instances.push_back(projectile);
            }
            PersistentVfxVisual visual{};
            visual.kind = entry.owner_kind.value_or(static_cast<PersistentVfxKind>(0xff));
            visual.stable_id = owner_id; visual.entity_render_id = actor.stable_id;
            visual.status_episode_generation = start; visual.active_tick = start;
            visual.expires = start + std::max<Tick>(1, static_cast<Tick>(std::ceil(std::max(1.0f, entry.duration) * 60.0f)));
            visual.effect_asset = AssetId{entry.effect_id}; visual.position = actor.position; visual.radius = 2; visual.length = 3;
            visual.ring_inner_radius = 1; visual.ring_outer_radius = 2; visual.gap_count = 1;
            visual.gap_half_angle_degrees = 20; visual.cone_half_angle_degrees = 30;
            persistent.push_back(visual);
            if (entry.mesh == RenderMesh::BossFinal && has_pose)
                captures.push_back({pair.current.header.session_id, actor.stable_id & ((1ull << 60) - 1),
                    EventSequence(index, cycle), start, actor, pose});
        }
        pair.current.instances = instances; pair.current.poses = poses;
        pair.current.persistent_vfx = persistent; pair.current.captured_instances = captures;
        if (pair.has_previous)
        {
            pair.previous.instances = previous_instances.empty() ? std::span<const RenderInstance>(instances) : std::span<const RenderInstance>(previous_instances);
            pair.previous.poses = previous_instances.empty() ? std::span<const AnimationPoseRef>(poses) : std::span<const AnimationPoseRef>(previous_poses);
            pair.previous.persistent_vfx = previous_instances.empty() ? std::span<const PersistentVfxVisual>(persistent) : std::span<const PersistentVfxVisual>(previous_persistent);
        }
    }

    void AppendInputs(const VfxImage &image, double time, Tick tick, VfxTypedFrameInputs &inputs,
        Float3 observer, std::optional<std::size_t> capture_station)
    {
        active_screen_station.reset();
        if (!tick || time < 0) return;
        for (std::size_t index = 0; index < entries.size(); ++index)
        {
            if (capture_station && *capture_station != index) continue;
            const auto &entry = entries[index];
            const auto *effect = image.Effect(entry.effect_handle);
            if (!effect) continue;
            if (entry.screen_effect)
            {
                const double dx = double(observer.x) - entry.position.x;
                const double dy = double(observer.y) - entry.position.y;
                const double dz = double(observer.z) - entry.position.z;
                if (!capture_station && dx * dx + dy * dy + dz * dz > 16.0) continue;
                active_screen_station = index;
            }
            const auto cycle = Cycle(time, entry.duration);
            const auto start = station_starts[index];
            const double elapsed = tick >= start ? double(tick - start) : 0.0;
            const float seconds = static_cast<float>(elapsed) / 60.0f;
            const bool is_event = effect->input_mode == VfxInputMode::Event;
            if (!is_event && seconds >= entry.duration) continue;
            const float age = std::clamp(seconds / entry.duration, 0.0f, 1.0f);
            const auto actor_id = ActorId(entry, index, capture_station.has_value());
            const auto place = MovingPayload(entry.payload_kind) ? ProjectilePosition(entry, time, capture_station.has_value()) : entry.position;
            const auto append_state = [&](VfxEffectHandle handle, VfxPayload payload) {
                VfxPersistentInput state;
                state.effect_handle = handle;
                state.stable_id = OwnerId(index, cycle);
                state.status_episode_generation = start;
                state.stable_seed = Seed(entry, index);
                state.source_visual_kind = entry.owner_kind.value_or(PersistentVfxKind::ProjectileHead);
                state.elapsed_seconds = seconds;
                state.elapsed_ticks = elapsed;
                state.normalized_age = age;
                state.source_duration_seconds = entry.duration;
                state.current_transform = state.previous_transform = Transform(place, 0.0f);
                state.payload = std::move(payload);
                inputs.persistent.push_back(std::move(state));
            };
            if (!is_event)
            {
                append_state(effect->handle, ExhibitPayload(entry, actor_id, age, capture_station.has_value()));
                continue;
            }
            const bool status_tick = entry.owner_kind == PersistentVfxKind::EnemyBleedStatus || entry.owner_kind == PersistentVfxKind::EnemyBurnStatus;
            if (status_tick)
                if (const auto *status = image.FindEffect(MakeAssetId(entry.owner_kind == PersistentVfxKind::EnemyBleedStatus
                        ? "persistent.status.bleed" : "persistent.status.burn").value))
                    append_state(status->handle, VfxEntityPayload{1, actor_id});
            if (last_event_cycles[index] == cycle) continue;
            last_event_cycles[index] = cycle;
            VfxEventInput event;
            event.effect_handle = effect->handle;
            event.event_tick = start;
            event.sequence = EventSequence(index, cycle);
            event.status_episode_generation = start;
            event.stable_seed = Seed(entry, index);
            event.payload = ExhibitPayload(entry, actor_id, age, capture_station.has_value());
            if (entry.owner_kind && !status_tick)
                event.owner = {OwnerId(index, cycle), *entry.owner_kind, start,
                    start + std::max<Tick>(1, static_cast<Tick>(std::ceil(entry.duration * 60.0f)))};
            const bool in_hand = !MovingPayload(entry.payload_kind) && (entry.bow_height || entry.payload_kind == VfxPayloadKind::Entity);
            event.world_transform = Transform({place.x, place.y + (in_hand ? kBowHeight : 0.0f), place.z}, 0.0f);
            inputs.events.push_back(std::move(event));
        }
    }

    static std::uint32_t Seed(const Entry &entry, std::size_t index) noexcept
    { return static_cast<std::uint32_t>(entry.effect_id ^ (entry.effect_id >> 32) ^ index); }

    static VfxPayload ExhibitPayload(const Entry &entry, std::uint64_t actor_id, float age, bool isolated) noexcept
    {
        constexpr Float3 forward{0, 0, 1};
        const auto &point = entry.position;
        const Float3 target{point.x + 3, point.y, point.z};
        switch (entry.payload_kind)
        {
        case VfxPayloadKind::Point: return VfxPointPayload{forward, 1};
        case VfxPayloadKind::Context:
            return VfxContextPayload{entry.mesh == RenderMesh::Archer ? kPlayerRenderId : actor_id & (kPlayerRenderId - 1), forward,
                entry.screen_effect ? .2f : age, 6};
        case VfxPayloadKind::Projectile: return VfxProjectilePayload{{0, 0, isolated ? kIsolatedProjectileSpeed : 1.0f}, entry.projectile_radius};
        case VfxPayloadKind::Circle: return VfxCirclePayload{point, 2};
        case VfxPayloadKind::Cone: return VfxConePayload{point, forward, 4, 30};
        case VfxPayloadKind::Line: return VfxLinePayload{point, target, 1};
        case VfxPayloadKind::RingGaps: return VfxRingGapsPayload{point, 1, 2, 20, {.count = 1}};
        case VfxPayloadKind::SafeSector: return VfxSafeSectorPayload{point, forward, 1, 2, 20};
        case VfxPayloadKind::Entity: return VfxEntityPayload{1, actor_id};
        case VfxPayloadKind::Link: return VfxLinkPayload{point, target};
        }
        return {};
    }
};
}
#endif
