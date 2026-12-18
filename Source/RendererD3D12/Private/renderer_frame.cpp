#include "renderer_impl.hpp"
#if defined(HS_DEVELOPMENT_TOOLS)
#include <imgui.h>
#include <imgui_impl_dx12.h>
#include <imgui_impl_win32.h>
#endif
#include <hs/render_data/render_package.hpp>
#include "renderer_reconstruction.hpp"
#include <hs/render_data/static_shadow.hpp>
#include <hs/render_data/terrain_source_constants.hpp>
#include "renderer_quality.hpp"
#include "renderer_instance_order.hpp"
#include "renderer_monster_lod.hpp"
#include "renderer_grass_benders.hpp"
#include "visibility_encoding.hpp"
#include "renderer_caster_storage.hpp"
#include "vfx_ribbon_resources.hpp"
#include <DirectXPackedVector.h>
#include "renderer_post_subgraphs.hpp"
#include "renderer_archer_palette.hpp"
#include "renderer_entity_surface.hpp"
#include "translucency_coverage.hpp"
#include "renderer_vfx_mesh_batch.hpp"
#include "renderer_vfx_upload.hpp"
#include "renderer_streaming_demand.hpp"
#include "renderer_view_bindings.hpp"
#include <array>
#include <bit>
#include <cassert>
#include <charconv>
#include <cfloat>
#include <cstddef>
#include <exception>
#include <limits>
#include <iterator>
#include <memory_resource>
#include <stdexcept>
#include <string>
#include <tuple>

#include <numbers>
#include <optional>
#include <ranges>
#include <utility>
#include <unordered_map>
#include <unordered_set>

namespace hs
{
struct D3D12Renderer::CanonicalFrame
{
    RenderPackage input;
    std::span<const RenderViewSample> views;
    PreparedVfxHeroVolumes hero_volumes;
    float interpolation{1.0f};
    bool advance_native_world{};
    double native_display_tick{};
};

struct StaticShadowCasterBatch
{
    static constexpr std::size_t kGeometryCount = kEnvironmentMaterialNames.size() + 1;
    struct Binding
    {
        const GeometryPageGpu *page{};
        ID3D12PipelineState *pipeline{};
        UINT material{};
        VirtualShadowFrontend frontend{};
        std::uint64_t key{};
        std::uint32_t source_material{UINT32_MAX};
    };
    std::shared_ptr<const StaticRenderScene> source;
    std::uint32_t generation{};
    float density{}, wind_radius{};
    std::uint64_t revision{};
    std::array<std::uint64_t, kGeometryCount> geometry{};
    std::array<std::uint32_t, kGeometryCount> passes{};
    std::array<std::array<float, 4>, kGeometryCount> caster_spheres{};
    std::array<std::array<float, 6>, kGeometryCount> receiver_bounds{};
    std::shared_ptr<const render_data::AdmittedSceneHlod> receiver_hlod_scene;
    std::vector<VirtualShadowCaster> records;
    std::vector<ShadowSwayCaster> sway_casters;
    std::vector<ShadowCasterKey> keys;
    std::vector<Binding> bindings;
    std::bitset<kAuthoredMaterialNames.size()> opacity_materials;
    std::vector<VirtualShadowReceiver> receivers;
    std::vector<ShadowSurfaceReceiver> surface_receivers;
    std::optional<ShadowSurfaceReceiver> surface_aggregate;
    bool settled{}, mesh_shader{};
};

// Dynamic texture-owner ordinals must not overlap the fixed feature pass IDs.
constexpr std::uint32_t kTextureStreamingFirstPass = 0x10000u;
constexpr std::uint32_t kGeometryStreamUploadPassId = 0x47454F50u;

namespace
{
bool UsesTerrainSection(RenderMesh mesh)
{
    return mesh == RenderMesh::Ground || mesh == RenderMesh::DirtPatch || mesh == RenderMesh::MeadowSurface;
}

float PackSurfaceSlope(Float2 slope) noexcept
{
    if (slope.x == 0.0f && slope.y == 0.0f) return 0.0f;
    const auto pack_axis = [](float v) noexcept -> std::uint32_t {
        const float clamped = std::clamp(v, -2.0f, 2.0f);
        return static_cast<std::uint32_t>(
            std::clamp(static_cast<int>(std::lround(clamped * 8000.0f)) + 16000, 0, 32000));
    };
    return std::bit_cast<float>(pack_axis(slope.x) | (pack_axis(slope.y) << 16u));
}

float ComputeMonsterVerticalOffset(const MonsterAsset &asset, CharacterAnimationClip clip,
                                   float normalized_time, float scale_y) noexcept
{
    float offset = asset.ground_offset * scale_y;
    const auto clip_index = static_cast<std::size_t>(clip);
    if (!asset.interval_lookup_valid || clip_index >= asset.clip_meta.size() ||
        !std::isfinite(normalized_time) || !std::isfinite(scale_y) || scale_y <= 0.0f)
        return offset;
    const auto meta = asset.clip_meta[clip_index];
    if (meta.y == 0u) return offset;
    const float frame_pos = std::clamp(normalized_time, 0.0f, 1.0f) * static_cast<float>(meta.y - 1u);
    const auto f0 = std::min(static_cast<std::uint32_t>(std::floor(frame_pos)), meta.y - 1u);
    const auto f1 = std::min(f0 + 1u, meta.y - 1u);
    const float frac = frame_pos - static_cast<float>(f0);
    const auto *b0 = asset.IntervalBound(0, clip, f0);
    const auto *b1 = asset.IntervalBound(0, clip, f1);
    if (b0 && b1)
    {
        const float interp_min_y = b0->minimum[1] + (b1->minimum[1] - b0->minimum[1]) * frac;
        const float sink = -(interp_min_y + asset.ground_offset);
        if (sink > 0.0f) offset += sink * scale_y;
    }
    return offset;
}

std::uint64_t ResourceWidth(const AllocationResource &owner) noexcept
{
    if (const auto *contract = owner.NativeContract()) return contract->description.Width;
    return owner.resource ? owner.resource->GetDesc().Width : 0;
}

std::optional<PassBuilder> FramePass(RenderGraphBuilder &graph, bool restore,
    std::uint32_t &ordinal, std::uint32_t id, std::string_view name, QueueHint queue)
{
    if (restore) return graph.BindPass(ordinal, id);
    ordinal = graph.PassCount();
    return graph.AddPass(id, name, queue);
}

Result BuildFinalGraph(RenderGraphBuilder &graph, ResourceVersion back_buffer,
                       bool output_dependency_interval, bool output_ready, bool presentation,
                       FinalGraphLayout &layout, bool restore)
{
    assert(!presentation || output_ready);
    if (restore)
    {
        if (layout.output_dependency_interval != output_dependency_interval || layout.output_ready != output_ready ||
            layout.presentation != presentation ||
            layout.back_buffer != back_buffer)
            return Result::Failure(ErrorCode::InvalidState, "hs_renderer_d3d12",
                "Final pass does not match the retained graph plan.");
    }
    else
    {
        layout.output_dependency_interval = output_dependency_interval;
        layout.output_ready = output_ready;
        layout.presentation = presentation;
        layout.back_buffer = back_buffer;
    }
    for (std::uint32_t index = 0; index < (output_dependency_interval ? 2u : output_ready ? 1u : 0u); ++index)
    {
        const auto id = output_dependency_interval ? 37u + index : 38u;
        const auto name = output_dependency_interval
            ? index ? "OutputDependencyIntervalEnd" : "OutputDependencyIntervalBegin"
            : "SourceRenderOutputReady";
        auto pass = FramePass(graph, restore, layout.pass_indices[index], id, name, QueueHint::Direct);
        if (!pass)
            return Result::Failure(ErrorCode::InvalidState, "hs_renderer_d3d12",
                "Final pass binding is missing from the retained graph plan.");
        if (!restore && id == 38u) pass->Read(back_buffer, Access::Present);
        pass->SetExecute([](RenderPassContext &) {});
    }
    if (restore) return Result::Success();
    if (output_dependency_interval)
    {
        for (std::uint32_t pass = 0; pass < graph.PassCount(); ++pass)
        {
            const auto id = graph.DeclaredPassId(pass);
            if (id == 37 || id == 38) continue;
            graph.AddOrderingDependency(37, id);
        }
        graph.AddOrderingDependency(37, 38);
        // This joins output ancestors through the back-buffer Present read;
        // unrelated Copy work is deliberately not an end dependency.
        if (presentation) graph.AddOrderingDependency(904, 38);
    }
    else if (output_ready)
    {
        // Tagging reads only guide producers; unrelated streaming/readback stays separate.
        if (presentation) graph.AddOrderingDependency(904, 38);
    }
    return Result::Success();
}
}


namespace
{
Result FrameViewFailure(std::string_view message)
{
    return Result::Failure(ErrorCode::InvalidArgument, "hs_render_view", std::string(message));
}

// Every reading is zero while the timing stream is off.
struct CpuStageClock
{
    using time_point = std::chrono::steady_clock::time_point;
    bool enabled{};
    time_point stage_start{Now()};

    [[nodiscard]] time_point Now() const
    {
        return enabled ? std::chrono::steady_clock::now() : time_point{};
    }
    [[nodiscard]] std::uint64_t Since(time_point begin) const
    {
        if (!enabled) return 0;
        return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now() - begin).count());
    }
    // Microseconds since start; start moves to now.
    std::uint64_t Lap(time_point &start) const
    {
        if (!enabled) return 0;
        const auto end = std::chrono::steady_clock::now();
        const auto elapsed = std::chrono::duration_cast<std::chrono::microseconds>(end - start).count();
        start = end;
        return static_cast<std::uint64_t>(elapsed);
    }
    std::uint64_t Stage() { return Lap(stage_start); }
};

// Kernel plus user time of the calling thread in 100 ns units; GetLastError is preserved.
bool CurrentThreadCpuTicks(std::uint64_t &ticks) noexcept
{
    FILETIME created{}, exited{}, kernel{}, user{};
    const auto previous_error = GetLastError();
    const bool available = GetThreadTimes(GetCurrentThread(), &created, &exited, &kernel, &user) != FALSE;
    SetLastError(previous_error);
    if (!available) return false;
    ticks = (static_cast<std::uint64_t>(kernel.dwHighDateTime) << 32 | kernel.dwLowDateTime) +
            (static_cast<std::uint64_t>(user.dwHighDateTime) << 32 | user.dwLowDateTime);
    return true;
}

struct ViewJitterInputs
{
    // Null unless SR reconstruction is active for this view.
    ReconstructionProvider *provider{};
    ViewExtent render_active{};
    std::uint64_t frame_number{};
    std::uint32_t width{}, render_width{}, render_height{};
    bool temporal{};
};

// Clip-space jitter. The phase advances only after a successful render of the
// view, and history resets keep the same phase convention.
Result SelectViewJitter(const ViewJitterInputs &inputs, DirectX::XMFLOAT2 &jitter)
{
    const auto halton = [](std::uint64_t index, std::uint32_t base) noexcept {
        float value = 0.0f;
        float scale = 1.0f / static_cast<float>(base);
        while (index != 0)
        {
            value += static_cast<float>(index % base) * scale;
            index /= base;
            scale /= static_cast<float>(base);
        }
        return value;
    };
    std::uint64_t sequence_length = kNativeJitterPhaseCount;
    if (inputs.provider && inputs.provider->ProviderId() == "xess")
    {
        // Pinned XeSS-SR guide: at least 8 * (targetWidth / inputWidth)^2
        // samples, derived from the actual active extent rather than a preset.
        const auto scale = static_cast<double>(inputs.width) / inputs.render_width;
        sequence_length = static_cast<std::uint64_t>(std::max(8.0, std::ceil(8.0 * scale * scale)));
    }
    const auto index = 1u + inputs.frame_number % sequence_length;
    jitter = {inputs.temporal ? (halton(index, 2) - 0.5f) * 2.0f / static_cast<float>(inputs.render_width) : 0.0f,
              inputs.temporal ? (0.5f - halton(index, 3)) * 2.0f / static_cast<float>(inputs.render_height) : 0.0f};
    if (!inputs.provider) return Result::Success();
    std::optional<DirectX::XMFLOAT2> native_jitter;
    if (auto queried = inputs.provider->NativeJitter(inputs.render_active, inputs.frame_number, native_jitter);
        !queried) return queried;
    if (native_jitter)
        jitter = {native_jitter->x * 2.0f / inputs.render_width, -native_jitter->y * 2.0f / inputs.render_height};
    return Result::Success();
}

struct SdkCameraInputs
{
    DirectX::XMMATRIX view, projection;
    const SdkCamera &previous;
    DirectX::XMFLOAT4X4 current_unjittered_view_projection{}, previous_unjittered_view_projection{};
    DirectX::XMFLOAT3 position{};
    DirectX::XMFLOAT2 jitter_pixels{};
    float near_plane{}, far_plane{}, vertical_fov_radians{}, delta_seconds{};
    bool reset_history{};
};

SdkCamera MakeSdkCamera(const SdkCameraInputs &inputs)
{
    SdkCamera camera;
    DirectX::XMStoreFloat4x4(&camera.view, inputs.view);
    DirectX::XMStoreFloat4x4(&camera.projection, inputs.projection);
    DirectX::XMStoreFloat4x4(&camera.inverse_view, DirectX::XMMatrixInverse(nullptr, inputs.view));
    DirectX::XMStoreFloat4x4(&camera.inverse_projection, DirectX::XMMatrixInverse(nullptr, inputs.projection));
    camera.current_unjittered_view_projection = inputs.current_unjittered_view_projection;
    camera.previous_unjittered_view_projection = inputs.previous_unjittered_view_projection;
    camera.position = inputs.position;
    camera.right = {camera.view._11, camera.view._21, camera.view._31};
    camera.up = {camera.view._12, camera.view._22, camera.view._32};
    camera.forward = {camera.view._13, camera.view._23, camera.view._33};
    camera.reset_history = inputs.reset_history;
    camera.previous_view = inputs.reset_history ? camera.view : inputs.previous.view;
    camera.previous_projection = inputs.reset_history ? camera.projection : inputs.previous.projection;
    camera.previous_position = inputs.reset_history ? camera.position : inputs.previous.position;
    camera.near_plane = inputs.near_plane; camera.far_plane = inputs.far_plane;
    camera.vertical_fov_radians = inputs.vertical_fov_radians;
    camera.delta_seconds = inputs.delta_seconds;
    camera.jitter_pixels[0] = inputs.jitter_pixels.x;
    camera.jitter_pixels[1] = inputs.jitter_pixels.y;
    camera.reversed_depth = true;
    return camera;
}

struct GrassContactInputs
{
    // The first ordered Archer, or null without one.
    const RenderInstance *player{};
    std::span<const RenderInstance> monsters;
    const std::array<DirectX::XMFLOAT4, 32> &previous_benders;
    DirectX::XMFLOAT4 previous_state{};
    bool previous_reset{};
    std::span<const WaterRipple> ripples;
    std::chrono::nanoseconds simulation_time{};
    std::optional<std::chrono::nanoseconds> contact_time;
    Float2 contact_position{};
    float player_ground_offset{};
    bool new_session{}, main_view{};
};
struct GrassContactFrame
{
    float visibility_radius{};
    // The main view stamps the contact map; a restart clears it first.
    bool advance_contact{}, contact_restart{};
};

GrassContactFrame WriteGrassContactConstants(const GrassContactInputs &inputs, FrameConstants &constants)
{
    const auto grass_benders = SelectGrassBenders(inputs.player, inputs.monsters);
    const std::uint32_t actor_count = grass_benders.count;
    for (std::size_t index = 0; index < actor_count; ++index)
    {
        const auto &actor = *grass_benders.instances[index];
        // Grass around a monster lies down a little beyond its body, so it never grows through the rim.
        const auto radius = (index == 0u ? 0.5f : 0.65f) * std::max(std::abs(actor.scale.x), std::abs(actor.scale.z));
        const float torso_factor = index == 0u ? 0.95f
            : (actor.mesh <= RenderMesh::MonsterSuicide ? 0.45f : 0.85f);
        const float torso_y = actor.position.y + torso_factor * std::max(std::abs(actor.scale.y), 0.5f);
        constants.grass_benders[index] = {actor.position.x, torso_y, actor.position.z, std::max(radius, 0.1f)};
    }
    constants.grass_bender_count = {actor_count, 0, 0, 0};
    constants.previous_grass_benders = inputs.previous_benders;
    constants.previous_grass_state = inputs.previous_state;
    if (inputs.previous_reset) constants.previous_grass_state.z = 0.0f;
    const auto current_grass_grid = BuildGrassBenderGrid(std::span{constants.grass_benders}.first(actor_count));
    const auto previous_grass_count = constants.previous_grass_state.z > 0.5f
        ? std::min(32u, static_cast<std::uint32_t>(constants.previous_grass_state.y)) : 0u;
    const auto previous_grass_grid = BuildGrassBenderGrid(
        std::span{constants.previous_grass_benders}.first(previous_grass_count));
    const auto store_grass_grid = [](const GrassBenderGrid &grid,
        DirectX::XMFLOAT4 &descriptor, std::array<DirectX::XMUINT4, 16> &masks) {
        descriptor = {grid.world_to_cell.x, grid.world_to_cell.y, grid.world_to_cell.z, grid.world_to_cell.w};
        for (std::size_t i = 0; i != masks.size(); ++i)
            masks[i] = {grid.masks[i][0], grid.masks[i][1], grid.masks[i][2], grid.masks[i][3]};
    };
    store_grass_grid(current_grass_grid, constants.grass_bender_grid, constants.grass_bender_masks);
    store_grass_grid(previous_grass_grid, constants.previous_grass_bender_grid, constants.previous_grass_bender_masks);
    const auto ripples = CollectRipples(inputs.ripples, inputs.simulation_time);
    std::ranges::transform(ripples.ripples, constants.ripples.begin(),
        [](const Float4 &ripple) { return DirectX::XMFLOAT4{ripple.x, ripple.y, ripple.z, ripple.w}; });
    store_grass_grid(ripples.grid, constants.ripple_grid, constants.ripple_masks);
    GrassContactFrame frame{
        .contact_restart = inputs.new_session || !inputs.contact_time || inputs.simulation_time < *inputs.contact_time};
    frame.advance_contact = inputs.player && inputs.main_view;
    constants.contact_window = {0, 0, 0, static_cast<std::int32_t>(ripples.count)};
    if (inputs.player && (inputs.main_view || !frame.contact_restart))
    {
        const auto &player = *inputs.player;
        const float step = frame.contact_restart ? 0.0f : std::min(.1f,
            std::chrono::duration<float>(inputs.simulation_time - *inputs.contact_time).count());
        Float2 travel{};
        if (step > 0.0f)
        {
            travel = {player.position.x - inputs.contact_position.x, player.position.z - inputs.contact_position.y};
            const float distance = std::hypot(travel.x, travel.y);
            // Grass follows a walking body fully, a shifting one only a little.
            const float follow = distance > 1e-5f ? std::min(1.0f, distance / step / 1.5f) / distance : 0.0f;
            travel = {travel.x * follow, travel.y * follow};
        }
        constexpr float kGrassCellMetres = .1f;
        constants.contact_body = {player.position.x, player.position.y, player.position.z, player.yaw};
        constants.contact_scale = {player.scale.x, player.scale.y, player.scale.z, inputs.player_ground_offset};
        constants.contact_step = {travel.x, travel.y,
            std::chrono::duration<float>(inputs.simulation_time).count(), step};
        constants.contact_window.x = static_cast<std::int32_t>(std::floor(player.position.x / kGrassCellMetres));
        constants.contact_window.y = static_cast<std::int32_t>(std::floor(player.position.z / kGrassCellMetres));
        constants.contact_window.z = 1;
    }
    // HsDeformGrass lays the tallest blade, .88 m, flat on the ground.
    const float grass_horizontal_radius = 0.095f * std::sqrt(1.0f + 0.7f * 0.7f) + (actor_count ? 0.84f : 0.0f);
    frame.visibility_radius = std::hypot(grass_horizontal_radius, 0.25f);
    return frame;
}

// Light-space windows of every view's cascades, or none when a view's cascade
// facts cannot be prepared.
std::vector<MonsterLodShadowWindow> CollectCsmLodWindows(std::span<const RenderViewSample> views,
    DirectX::XMFLOAT3 sun_direction, float distance, std::uint32_t resolution)
{
    std::vector<MonsterLodShadowWindow> windows;
    for (const auto &view : views)
    {
        const DirectX::XMFLOAT3 center{view.camera.target.x, view.camera.target.y, view.camera.target.z};
        CascadedShadowViewFacts facts;
        if (!PrepareCascadedShadowViewFacts(sun_direction, center, distance, resolution, facts)) return {};
        for (std::size_t level = 0; level < 3; ++level)
        {
            const auto &m = facts.light_view; const auto &b = facts.bounds[level];
            const double guard = 2.0 * facts.texels[level];
            windows.push_back({{m._11, m._21, m._31}, {m._12, m._22, m._32},
                double(b.x) - m._41 - guard, double(b.y) - m._42 - guard,
                double(b.z) - m._41 + guard, double(b.w) - m._42 + guard, facts.texels[level]});
        }
    }
    return windows;
}

// Clipmap windows of every view that owns virtual shadow storage, or none when
// a view's clipmap facts cannot be prepared.
template<class VirtualShadowsForView>
std::vector<MonsterLodShadowWindow> CollectVsmLodWindows(std::span<const RenderViewSample> views,
    DirectX::XMFLOAT3 sun_direction, float shadow_distance, VirtualShadowsForView virtual_shadows_for)
{
    std::vector<MonsterLodShadowWindow> windows;
    for (const auto &view : views)
    {
        const VirtualShadowSystem &shadows = virtual_shadows_for(view.id);
        if (!shadows.AllocatedBytes()) continue;
        const DirectX::XMFLOAT3 eye{view.camera.position.x, view.camera.position.y, view.camera.position.z};
        VirtualShadowViewFacts facts;
        if (!PrepareVirtualShadowViewFacts(sun_direction, eye,
                VirtualShadowClipmapExtents(shadow_distance, view.far_plane), shadows.ActiveVirtualSide(), facts))
            return {};
        for (std::size_t level = 0; level < kVirtualShadowLevels; ++level)
        {
            const auto &window = facts.windows[level]; const auto &clip = facts.clipmaps[level];
            const double guard = double(kVirtualShadowGuard) * clip.y;
            windows.push_back({{facts.right.x, facts.right.y, facts.right.z}, {facts.up.x, facts.up.y, facts.up.z},
                double(window.x) * clip.x - guard, double(window.y) * clip.x - guard,
                double(window.x + window.z) * clip.x + guard, double(window.y + window.z) * clip.x + guard, clip.y});
        }
    }
    return windows;
}

bool IsMonsterMesh(RenderMesh mesh) noexcept
{
    return mesh >= RenderMesh::MonsterMelee && mesh <= RenderMesh::BossFinal;
}

struct MonsterProjectionInputs
{
    std::span<const RenderInstance> instances;
    // Poses by original snapshot ordinal, reached through each instance's ordinal.
    std::span<const AnimationPoseRef *const> poses_by_source;
    std::span<const std::uint32_t> original_source_ordinals;
    std::span<const MonsterAsset> assets;
    const MonsterLodPreparedConsumers &consumers;
};

// Projections of monsters whose certified clip bounds enclose the sampled pose.
// Blended, named-clip and uncertified monsters keep LOD 0 and get no entry.
void CollectMonsterProjections(const MonsterProjectionInputs &inputs, std::vector<MonsterProjection> &projections)
{
    projections.clear();
    for (std::size_t source_index = 0; source_index < inputs.instances.size(); ++source_index)
    {
        const auto &source = inputs.instances[source_index];
        if (!IsMonsterMesh(source.mesh)) continue;
        const auto &asset = inputs.assets[static_cast<std::size_t>(source.mesh) -
            static_cast<std::size_t>(RenderMesh::MonsterMelee)];
        if (asset.geometry_lods.size() < 2 || asset.geometry_lods.size() > 3 ||
            !asset.interval_lookup_valid ||
            asset.deformation_flags != render_data::kMonsterBoundsPositionEnclosure) continue;
        const auto *pose = inputs.poses_by_source[inputs.original_source_ordinals[source_index]];
        if (source.animation_clip_id.value != 0 ||
            (pose && (pose->secondary_weight != 0.0f || pose->upper_body_weight != 0.0f)))
            continue;
        const auto clip = pose ? pose->clip : CharacterAnimationClip::Idle;
        const float time = pose ? pose->normalized_time : 0.0f;
        const auto clip_index = static_cast<std::size_t>(clip);
        if (clip_index >= asset.clip_meta.size() || !std::isfinite(time) ||
            !std::isfinite(source.scale.x) || !std::isfinite(source.scale.y) ||
            !std::isfinite(source.scale.z)) continue;
        const auto meta = asset.clip_meta[clip_index];
        if (meta.y == 0 || meta.w != asset.bone_count || asset.bone_count == 0 ||
            meta.x % asset.bone_count != 0) continue;
        const auto frame_position = std::clamp(time, 0.0f, 1.0f) * float(meta.y - 1u);
        const auto frame_index = std::min(static_cast<std::uint32_t>(std::floor(frame_position)), meta.y - 1u);
        const auto &extent = asset.interval_maximum_extent;
        const bool bounds_qualified = asset.IntervalBound(0, clip, frame_index) != nullptr;
        // All certified clip rows enclose the current and last submitted poses.
        const double world_scale = std::max({std::abs(double(source.scale.x)),
            std::abs(double(source.scale.y)), std::abs(double(source.scale.z))});
        const double radius = std::hypot(extent[0] * std::abs(double(source.scale.x)),
            extent[1] * std::abs(double(source.scale.y)),
            extent[2] * std::abs(double(source.scale.z))) * 1.0011 + 0.001;
        const MonsterLodWorldSphere sphere{{source.position.x,
            source.position.y + ComputeMonsterVerticalOffset(asset, clip, time, source.scale.y),
            source.position.z}, radius, bounds_qualified};
        auto projection = PrepareMonsterLodProjection(sphere, inputs.consumers);
        if (!std::isfinite(world_scale) || world_scale <= 0) projection.valid = false;
        projections.push_back({projection, world_scale, source_index});
    }
}

struct MonsterLodSelectionInputs
{
    std::span<const MonsterProjection> projections;
    std::span<const RenderInstance> instances;
    std::span<const std::uint32_t> original_source_ordinals;
    std::span<const MonsterAsset> assets;
    const std::array<std::array<GeometryPageGpu, 2>, 6> &reduced_geometry;
    const ResidencyManager &residency;
    // Skin ranges of the last submitted canonical frame; null before the first.
    const SkinVertexRanges *previous_skin{};
};

// Writes the LOD of each projected monster. Only reduced pages resident now
// are eligible; a coarser LOD than last frame's needs 25% more headroom.
void SelectMonsterLods(const MonsterLodSelectionInputs &inputs, std::span<std::uint16_t> selected_lods)
{
    std::array<std::uint32_t, 6> resident_masks{};
    for (std::size_t family = 0; family < resident_masks.size(); ++family)
    {
        const auto &asset = inputs.assets[family];
        auto &mask = resident_masks[family];
        mask = 1u;
        for (std::size_t lod = 1; lod < asset.geometry_lods.size() && lod <= 2; ++lod)
        {
            const auto &page = inputs.reduced_geometry[family][lod - 1u];
            const auto &expected = asset.geometry_lods[lod];
            if (page.page_slot == kMonsterReducedGeometryPage + family * 2u + lod - 1u &&
                page.storage.resource && page.residency && inputs.residency.Contains(page.residency) &&
                page.generation != 0 && page.metadata.lod == lod &&
                page.metadata.error_method_abi == expected.error_method_abi &&
                page.vertex_count == expected.vertex_count && page.index_count == expected.index_count &&
                page.source_asset.value != 0)
                mask |= 1u << lod;
        }
    }
    for (const auto &prepared : inputs.projections)
    {
        const auto source_index = prepared.source_index;
        const auto &source = inputs.instances[source_index];
        const auto family = static_cast<std::size_t>(source.mesh) -
            static_cast<std::size_t>(RenderMesh::MonsterMelee);
        const auto &asset = inputs.assets[family];
        auto projection = prepared.projection;
        const double world_scale = prepared.world_scale;
        auto selected = SelectMonsterLod(asset.geometry_lods, resident_masks[family],
            static_cast<float>(world_scale), projection);
        const auto key = MakeRenderSceneInstanceKey(source.stable_id, inputs.original_source_ordinals[source_index]);
        if (selected && inputs.previous_skin)
        {
            std::uint16_t previous_lod{};
            if (const auto *previous = inputs.previous_skin->Find(key))
                for (std::uint16_t lod = 1; lod < asset.geometry_lods.size(); ++lod)
                {
                    const auto &page = inputs.reduced_geometry[family][lod - 1u];
                    if (previous->geometry_identity == ((std::uint64_t(page.generation) << 32u) | page.page_slot))
                        previous_lod = lod;
                }
            if (selected > previous_lod)
            {
                projection.maximum_normalized_projection *= 1.25;
                selected = SelectMonsterLod(asset.geometry_lods, resident_masks[family],
                    static_cast<float>(world_scale), projection);
            }
        }
        selected_lods[source_index] = selected;
    }
}

#if defined(HS_DEVELOPMENT_TOOLS)
void CalibrateQueueClocks(const RenderGraphQueueExecutor &executor, bool enabled,
    std::span<FrameContext::ClockAnchor> clocks)
{
    std::ranges::fill(clocks, FrameContext::ClockAnchor{});
    LARGE_INTEGER frequency{};
    if (!enabled || !QueryPerformanceFrequency(&frequency) || frequency.QuadPart <= 0) return;
    for (std::size_t index = 0; index < clocks.size(); ++index)
    {
        const auto hint = static_cast<QueueHint>(index);
        auto *native = executor.NativeQueue(hint);
        auto &clock = clocks[index];
        clock.gpu_frequency = executor.TimestampFrequency(hint);
        clock.cpu_frequency = static_cast<std::uint64_t>(frequency.QuadPart);
        clock.valid = native && clock.gpu_frequency && SUCCEEDED(native->GetClockCalibration(&clock.gpu, &clock.cpu));
    }
}
#endif

// Critical timing keeps only the output interval endpoints, pass ids 37 and 38,
// and records their execution slots in endpoint_positions.
Result CollectTimestampPasses(const RenderGraphBuilder &graph, const RenderGraphQueueExecutor &executor,
    bool endpoints_only, std::vector<GpuPassTiming> &passes,
    std::optional<std::array<std::uint32_t, 2>> &endpoint_positions)
{
    if (endpoints_only) endpoint_positions.emplace();
    for (std::uint32_t slot = 0; slot < graph.PassCount(); ++slot)
    {
        const auto pass_id = graph.CompiledPassId(slot);
        std::string_view name;
        if (endpoints_only)
        {
            if (pass_id != 37 && pass_id != 38) continue;
            // The graph orders the begin pass before the end pass.
            const auto pair = passes.size();
            if (pair >= 2 || pass_id != 37u + pair)
                return Result::Failure(ErrorCode::InvalidState, "hs_renderer_d3d12",
                                       "Critical timing endpoints are duplicated or out of order.");
            (*endpoint_positions)[pair] = slot;
        }
        else
        {
            name = graph.CompiledPassName(slot);
            if (name.empty())
                return Result::Failure(ErrorCode::InvalidState, "hs_renderer_d3d12",
                                       "RenderGraph compiled an unnamed diagnostic pass.");
        }
        const auto queue = graph.CompiledPassQueue(slot);
        passes.push_back({pass_id, std::string(name), static_cast<RenderQueue>(queue), 0,
            executor.TimestampFrequency(queue) != 0});
    }
    if (endpoints_only && passes.size() != 2)
        return Result::Failure(ErrorCode::InvalidState, "hs_renderer_d3d12",
                               "Critical timing endpoints are missing from the compiled graph.");
    return Result::Success();
}

struct DevToolsDebugCommand
{
    std::uint8_t command{};
    std::uint64_t value{};
    std::uint32_t secondary{};
};

#if defined(HS_DEVELOPMENT_TOOLS)
struct DevToolsPanelInputs
{
    const DevToolsFrameData &devtools;
    // Pass names are the previous frame's compiled plan; this frame is not built yet.
    const RenderGraphBuilder &graph;
    D3D12MA::Allocator &allocator;
    DirectX::XMFLOAT4X4 label_view_projection{};
    std::uint64_t tick{}, checksum{};
    std::size_t instance_count{}, ui_model_count{};
    std::uint32_t particle_count{}, particle_capacity{};
};

// Records one ImGui frame through ImGui::Render. Returns the simulation command
// a button requested this frame.
DevToolsDebugCommand DrawDevToolsPanel(const DevToolsPanelInputs &inputs, PreviewEditValues &preview)
{
    const auto &devtools = inputs.devtools;
    DevToolsDebugCommand debug;
    ImGui_ImplDX12_NewFrame();
    ImGui_ImplWin32_NewFrame();
    ImGui::NewFrame();
    ImGui::SetNextWindowSize(ImVec2(430.0f, 720.0f), ImGuiCond_FirstUseEver);
    ImGui::Begin("Project HS DevTools");
    ImGui::Text("Tick: %llu", static_cast<unsigned long long>(inputs.tick));
    ImGui::Text("Checksum: %llu", static_cast<unsigned long long>(inputs.checksum));
    ImGui::Text("Instances: %zu", inputs.instance_count);
    ImGui::Text("UI models: %zu", inputs.ui_model_count);
    ImGui::Text("GPU particles: %u / %u", inputs.particle_count, inputs.particle_capacity);
    D3D12MA::Budget local_budget{};
    inputs.allocator.GetBudget(&local_budget, nullptr);
    ImGui::Text("Video memory: %.1f / %.1f MiB",
                static_cast<double>(local_budget.UsageBytes) / (1024.0 * 1024.0),
                static_cast<double>(local_budget.BudgetBytes) / (1024.0 * 1024.0));
    ImGui::Text("Threads: Main / Simulation / Render + %u workers",
                devtools.worker_count);
    ImGui::Text("Input / presentation / resize / debug queues: %u/%u/%u/%u",
                devtools.input_queue_depth, devtools.presentation_queue_depth,
                devtools.resize_queue_depth, devtools.debug_queue_depth);
    ImGui::Text("Dropped input / presentation events: %llu/%llu",
                static_cast<unsigned long long>(devtools.dropped_input),
                static_cast<unsigned long long>(devtools.dropped_presentation));
    if (devtools.test_room)
    {
        ImGui::SeparatorText("Test room controls");
        ImGui::TextUnformatted("Right mouse: walk | Wheel: zoom");
        ImGui::TextUnformatted("Space: freeze exhibits | R: reset view | F12: capture");
    }
    else
    {
        ImGui::SeparatorText("Character animation inspection");
        ImGui::Checkbox("Close-up preview", &preview.enabled);
        if (preview.enabled)
        {
            ImGui::SliderFloat("Camera distance", &preview.distance, 1.0f, 40.0f);
            ImGui::SliderFloat("Camera yaw", &preview.yaw, 0.0f, 360.0f);
            ImGui::SliderFloat("Camera pitch", &preview.pitch, -20.0f, 60.0f);
            ImGui::Checkbox("Override pose", &preview.pose_override);
            if (preview.pose_override)
            {
                constexpr const char *clips = "Idle\0Run\0Draw\0Recoil\0Death\0";
                ImGui::Combo("Base clip", &preview.base_clip, clips);
                ImGui::SliderFloat("Base time", &preview.base_time, 0.0f, 1.0f);
                ImGui::Combo("Blend clip", &preview.secondary_clip, clips);
                ImGui::SliderFloat("Blend time", &preview.secondary_time, 0.0f, 1.0f);
                ImGui::SliderFloat("Blend weight", &preview.secondary_weight, 0.0f, 1.0f);
                ImGui::Combo("Upper clip", &preview.upper_clip, clips);
                ImGui::SliderFloat("Upper time", &preview.upper_time, 0.0f, 1.0f);
                ImGui::SliderFloat("Upper weight", &preview.upper_weight, 0.0f, 1.0f);
            }
        }
        ImGui::SeparatorText("Simulation");
        if (ImGui::Button("Start Session")) debug.command = 1;
        if (ImGui::Button("Pause / Resume")) debug.command = 15;
        if (ImGui::Button("Grant 100 XP")) debug = {6, 100};
        if (ImGui::Button("Damage Player 10")) debug = {3, 10};
        ImGui::SameLine();
        if (ImGui::Button("Heal Player 10")) debug = {4, 10};
        if (ImGui::Button("Damage Final Boss 1000")) debug = {5, 1000};
        if (ImGui::Button("Spawn Melee")) debug = {10, 0};
        ImGui::SameLine();
        if (ImGui::Button("Spawn Ranged")) debug = {10, 1};
        ImGui::SameLine();
        if (ImGui::Button("Spawn Suicide")) debug = {10, 2};
        if (ImGui::Button("Growth 5m")) debug = {2, 18'000};
        ImGui::SameLine();
        if (ImGui::Button("Growth 10m")) debug = {2, 36'000};
        ImGui::SameLine();
        if (ImGui::Button("Growth 15m")) debug = {2, 54'000};
        if (ImGui::Button("Spawn 5m Boss")) debug = {11, 0};
        ImGui::SameLine();
        if (ImGui::Button("Spawn 10m Boss")) debug = {11, 1};
        ImGui::SameLine();
        if (ImGui::Button("Spawn Final Boss")) debug = {11, 2};

        static int skill{};
        static int upgrade{};
        static int relic{};
        static int stat{};
        ImGui::SeparatorText("Build controls");
        ImGui::Combo("Skill", &skill, kDebugSkillNames.data(),
                     static_cast<int>(kDebugSkillNames.size()));
        if (ImGui::Button("Grant Skill")) debug = {7, static_cast<std::uint64_t>(skill + 1)};
        ImGui::Combo("Upgrade", &upgrade, kDebugUpgradeNames[skill].data(),
                     static_cast<int>(kDebugUpgradeNames[skill].size()));
        if (ImGui::Button("Grant Upgrade"))
            debug = {8, static_cast<std::uint64_t>(skill + 1), static_cast<std::uint32_t>(upgrade)};
        ImGui::Combo("Relic", &relic, kDebugRelicNames.data(),
                     static_cast<int>(kDebugRelicNames.size()));
        if (ImGui::Button("Grant Relic")) debug = {9, static_cast<std::uint64_t>(relic)};
        ImGui::Combo("Stat", &stat, kDebugStatNames.data(),
                     static_cast<int>(kDebugStatNames.size()));
        if (ImGui::Button("Assign Stat")) debug = {13, static_cast<std::uint64_t>(stat)};
        ImGui::SameLine();
        if (ImGui::Button("Reroll")) debug.command = 14;
    }
    ImGui::SeparatorText("RenderGraph");
    for (std::uint32_t index = 0; index < inputs.graph.PassCount(); ++index)
    {
        const auto pass = inputs.graph.CompiledPassName(index);
        ImGui::BulletText("%.*s", static_cast<int>(pass.size()), pass.data());
    }
    ImGui::End();
    const auto display = ImGui::GetIO().DisplaySize;
    auto *const labels = ImGui::GetForegroundDrawList();
    const auto label_projection = DirectX::XMLoadFloat4x4(&inputs.label_view_projection);
    for (const auto &label : devtools.station_labels)
    {
        const auto point = DirectX::XMVectorSet(
            label.position.x, label.position.y, label.position.z, 1.0f);
        DirectX::XMFLOAT4 clip{};
        DirectX::XMStoreFloat4(&clip, DirectX::XMVector4Transform(point, label_projection));
        if (clip.w <= 0.0f || clip.z < 0.0f || clip.z > clip.w ||
            std::abs(clip.x) > clip.w || std::abs(clip.y) > clip.w)
            continue;
        const ImVec2 position{(clip.x / clip.w * 0.5f + 0.5f) * display.x,
                              (0.5f - clip.y / clip.w * 0.5f) * display.y};
        labels->AddText(position, IM_COL32_WHITE, label.text.data(),
                        label.text.data() + label.text.size());
    }
    ImGui::Render();
    return debug;
}
#endif

constexpr std::size_t kEnvironmentVisibilityBucketCount = kEnvironmentMaterialNames.size() * render_data::kEnvironmentGeometryLodCount;
struct TranslucencyDraw
{
    std::size_t bucket, begin, count;
    bool immutable;
};

bool IsWaterBucket(std::size_t bucket) noexcept
{
    return bucket < kEnvironmentVisibilityBucketCount && bucket / 3 == render_data::kMeadowWaterGeometry;
}

struct TranslucencyCoverageInputs
{
    std::span<const TranslucencyDraw> draws;
    std::span<const RenderInstance> static_instances;
    std::span<const GpuStaticDrawRef> static_refs;
    std::span<const float> environment_radii;
    std::span<const GpuInstance> dynamic_instances;
    std::size_t dynamic_instance_count{};
    std::span<const std::uint8_t> cooked_skin_bounds;
    const renderer_detail::TranslucencyCoverageProjection &projection;
    bool projection_valid{};
    const DirectX::XMMATRIX &view;
    // Explicit work capture retains its diagnostic phases even for an empty raster domain.
    bool keep_outside_contributors{};
};

struct TranslucencyCoverage
{
    std::array<std::array<bool, kGpuVisibilityBucketCount>, 2> source_visible;
    bool has_water{};
    bool has_slime{};
};

TranslucencyCoverage ResolveTranslucencyCoverage(const TranslucencyCoverageInputs &inputs)
{
    TranslucencyCoverage coverage;
    for (auto &source : coverage.source_visible) source.fill(true);
    std::size_t water_candidate_count{}, slime_candidate_count{};
    for (const auto &draw : inputs.draws)
    {
        if (draw.bucket >= kEnvironmentVisibilityBucketCount || draw.bucket % 3 == 0)
        {
            if (IsWaterBucket(draw.bucket)) water_candidate_count += draw.count;
            else slime_candidate_count += draw.count;
        }
    }
    bool water_bounds_complete = water_candidate_count != 0 && inputs.projection_valid;
    bool slime_bounds_complete = slime_candidate_count != 0 && slime_candidate_count <= 8 && inputs.projection_valid;
    bool water_all_outside = water_bounds_complete;
    bool slime_all_outside = slime_bounds_complete;
    for (const auto &draw : inputs.draws)
    {
        // Environment LODs share one source range; its first cut supplies coverage.
        if (draw.bucket < kEnvironmentVisibilityBucketCount && draw.bucket % 3 != 0) continue;
        const bool is_water = IsWaterBucket(draw.bucket);
        bool &group_bounds_complete = is_water ? water_bounds_complete : slime_bounds_complete;
        bool &group_all_outside = is_water ? water_all_outside : slime_all_outside;
        if (!group_bounds_complete) continue;
        bool source_outside = true;
        for (std::size_t index = draw.begin; index < draw.begin + draw.count; ++index)
        {
            DirectX::XMFLOAT4 sphere;
            if (draw.immutable)
            {
                if (draw.bucket >= kEnvironmentVisibilityBucketCount)
                { group_bounds_complete = false; break; }
                const auto slot = inputs.static_refs[index].instance_index;
                if (slot >= inputs.static_instances.size())
                { group_bounds_complete = false; break; }
                const auto &source = inputs.static_instances[slot];
                const auto scale = std::max({std::abs(source.scale.x), std::abs(source.scale.y), std::abs(source.scale.z)});
                sphere = {source.position.x, source.position.y, source.position.z,
                    inputs.environment_radii[draw.bucket / 3] * scale};
            }
            else
            {
                if (index >= inputs.dynamic_instance_count ||
                    (draw.bucket >= kEnvironmentVisibilityBucketCount && !inputs.cooked_skin_bounds[index]))
                { group_bounds_complete = false; break; }
                sphere = inputs.dynamic_instances[index].position;
            }
            const double position_error = 128.0 * FLT_EPSILON *
                (std::abs(double(sphere.x)) + std::abs(double(sphere.y)) +
                 std::abs(double(sphere.z)) + std::abs(double(sphere.w)) + 1.0);
            const auto eye = DirectX::XMVector3TransformCoord(
                DirectX::XMVectorSet(sphere.x, sphere.y, sphere.z, 1.0f), inputs.view);
            const auto projected = renderer_detail::ProjectTranslucencySphere(inputs.projection,
                DirectX::XMVectorGetX(eye), DirectX::XMVectorGetY(eye), DirectX::XMVectorGetZ(eye),
                double(sphere.w) + position_error + 0.01);
            using Kind = renderer_detail::TranslucencyProjectedBounds::Kind;
            if (projected.kind == Kind::Outside) continue;
            source_outside = false;
            group_all_outside = false;
            if (projected.kind == Kind::Unknown) { group_bounds_complete = false; break; }
        }
        coverage.source_visible[draw.immutable][draw.bucket] = !group_bounds_complete || !source_outside;
    }
    if (!water_bounds_complete) water_all_outside = false;
    if (!slime_bounds_complete) slime_all_outside = false;
    coverage.has_water = water_candidate_count != 0 && (!water_all_outside || inputs.keep_outside_contributors);
    coverage.has_slime = slime_candidate_count != 0 && (!slime_all_outside || inputs.keep_outside_contributors);
    return coverage;
}

struct RibbonDrawPass
{
    ID3D12PipelineState *oit_pipeline{};
    ID3D12PipelineState *additive_pipeline{};
    ID3D12CommandSignature *signature{};
    ID3D12Resource *arguments{};
    D3D12_GPU_VIRTUAL_ADDRESS outputs{};
    D3D12_GPU_VIRTUAL_ADDRESS previous{};
    D3D12_GPU_DESCRIPTOR_HANDLE skin_table{};
    // Additive ribbons precede the first OIT ribbon.
    std::uint32_t additive_count{};
    std::uint32_t total_count{};
};

void DrawRibbons(ID3D12GraphicsCommandList *list, const RibbonDrawPass &pass, bool oit)
{
    list->SetPipelineState(oit ? pass.oit_pipeline : pass.additive_pipeline);
    list->SetGraphicsRootShaderResourceView(18, pass.outputs);
    list->SetGraphicsRootDescriptorTable(19, pass.skin_table);
    list->SetGraphicsRootShaderResourceView(20, pass.previous);
    const auto first = oit ? pass.additive_count : 0u;
    const auto count = oit ? pass.total_count - first : pass.additive_count;
    if (count != 0)
        list->ExecuteIndirect(pass.signature, count, pass.arguments,
            static_cast<UINT64>(first) * kRibbonArgumentStride, nullptr, 0);
    list->SetGraphicsRoot32BitConstant(6, 0, 0);
}

struct LightingReads
{
    const LocalShadowOutputs &local_shadows;
    const LocalProbeOutputs &local_probes;
    const VirtualShadowOutputs &virtual_shadows;
    const LightingProbeOutputs &probe;
    const LightListOutputs &lights;
};

void ReadLighting(PassBuilder &pass, const LightingReads &reads)
{
    if (reads.local_shadows.resources[0])
        for (const auto version : {reads.local_shadows.metadata, reads.local_shadows.records,
                reads.local_shadows.static_bank, reads.local_shadows.dynamic_bank, reads.local_shadows.draw_records})
            pass.Read(version, Access::AllShaderRead);
    if (reads.local_probes.record_resource)
        for (const auto version : {reads.local_probes.radiance, reads.local_probes.prefiltered,
                reads.local_probes.sh, reads.local_probes.records})
            if (version.resource) pass.Read(version, Access::AllShaderRead);
    if (reads.virtual_shadows.resources[0])
        for (const auto version : {reads.virtual_shadows.metadata, reads.virtual_shadows.page_table,
                reads.virtual_shadows.static_bank, reads.virtual_shadows.dynamic_bank, reads.virtual_shadows.draw_records})
            pass.Read(version, Access::ShaderRead);
    pass.Read(reads.probe.radiance, Access::ShaderRead);
    pass.Read(reads.probe.prefiltered, Access::ShaderRead);
    pass.Read(reads.probe.irradiance, Access::ShaderRead);
    pass.Read(reads.lights.lights, Access::ShaderRead);
    pass.Read(reads.lights.grid, Access::ShaderRead);
}

// raw_hdr is the HDR input of the volumetric resolve.
void ReadVolumetrics(PassBuilder &pass, const VolumetricOutputs &volumetrics, ResourceVersion raw_hdr)
{
    if (!volumetrics.constant_resource) return;
    for (const auto version : {volumetrics.constants, volumetrics.filtered_scattering.version,
            volumetrics.column_depth.version, volumetrics.cumulative_transport.version, raw_hdr})
        pass.Read(version, Access::AllShaderRead);
}

struct DeferredLightingPass
{
    const ViewRootBindings &bindings;
    // HDR, then subsurface diffuse and environment specular.
    std::array<D3D12_CPU_DESCRIPTOR_HANDLE, 3> targets;
    std::array<ID3D12Resource *, 2> auxiliary;
    // Indexed by the present-auxiliary mask.
    const std::array<ComPtr<ID3D12PipelineState>, 4> &pipelines;
    bool clear_targets{};
    AdaptiveShadingSystem &adaptive_shading;
    const AdaptiveShadingOutputs &adaptive_outputs;
};

Result RecordDeferredLighting(RenderPassContext &context, const DeferredLightingPass &pass)
{
    auto *list = static_cast<ID3D12GraphicsCommandList *>(context.NativeCommandList());
    BindGraphics(list, pass.bindings);
    if (pass.clear_targets)
    {
        constexpr float clear[] = {0, 0, 0, 0};
        list->ClearRenderTargetView(pass.targets[0], clear, 0, nullptr);
        for (std::size_t index = 0; index < pass.auxiliary.size(); ++index)
            if (pass.auxiliary[index]) list->ClearRenderTargetView(pass.targets[index + 1], clear, 0, nullptr);
    }
    list->OMSetRenderTargets(static_cast<UINT>(pass.targets.size()), pass.targets.data(), FALSE, nullptr);
    const auto auxiliary_mask = static_cast<unsigned>(pass.auxiliary[0] != nullptr) |
        (static_cast<unsigned>(pass.auxiliary[1] != nullptr) << 1);
    list->SetPipelineState(pass.pipelines[auxiliary_mask].Get());
    list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    AdaptiveShadingRasterScope rate_scope;
    if (auto bound = pass.adaptive_shading.BeginRaster(context, pass.adaptive_outputs, rate_scope); !bound)
        return bound;
    list->DrawInstanced(3, 1, 0, 0);
    return Result::Success();
}

void DrawBloomStep(ID3D12GraphicsCommandList *list, const ViewRootBindings &bindings,
    ID3D12PipelineState *pipeline, D3D12_CPU_DESCRIPTOR_HANDLE target, std::uint32_t width, std::uint32_t height)
{
    BindGraphics(list, bindings);
    constexpr float clear[] = {0, 0, 0, 0};
    list->ClearRenderTargetView(target, clear, 0, nullptr);
    const D3D12_VIEWPORT viewport{0.0f, 0.0f, static_cast<float>(width), static_cast<float>(height), 0.0f, 1.0f};
    const D3D12_RECT scissor{0, 0, static_cast<LONG>(width), static_cast<LONG>(height)};
    list->RSSetViewports(1, &viewport);
    list->RSSetScissorRects(1, &scissor);
    DrawFullscreen(list, pipeline, target, bindings.tables.texture);
}

struct SkinCullInputs
{
    std::span<const RenderViewSample> views;
    Float3 sun_direction{};
    float shadow_distance{};
    std::uint32_t csm_resolution{};
    std::span<const MonsterLodPreparedLocalLight> local_shadow_consumers;
};

using SkinCullVec = std::array<double, 3>;

double SkinCullDot(SkinCullVec a, SkinCullVec b)
{
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

SkinCullVec SkinCullCross(SkinCullVec a, SkinCullVec b)
{
    return {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
}

struct SkinCullView
{
    SkinCullVec eye{}, target{}, forward{}, right{}, vertical{};
    double tangent_x{}, tangent_y{}, side_x{}, side_y{}, near_plane{}, far_plane{};
    bool valid{};
};

struct SkinCullViews
{
    std::vector<SkinCullView> views;
    SkinCullVec sun_right{}, sun_vertical{};
    bool views_valid{}, sun_valid{};
};

SkinCullViews PrepareSkinCullViews(const SkinCullInputs &inputs)
{
    SkinCullViews cull;
    auto &package_views = cull.views;
    cull.views_valid = true;
    package_views.reserve(inputs.views.size());
    for (const auto &consumer : inputs.views)
    {
        auto &basis = package_views.emplace_back();
        basis.near_plane = consumer.near_plane;
        basis.far_plane = consumer.far_plane;
        if (consumer.render_active.width == 0 || consumer.render_active.height == 0 ||
            !std::isfinite(consumer.near_plane) || !std::isfinite(consumer.far_plane) ||
            consumer.near_plane <= 0 || consumer.far_plane <= consumer.near_plane)
        {
            basis.valid = false;
            cull.views_valid = false;
            continue;
        }
        basis.eye = {consumer.camera.position.x, consumer.camera.position.y, consumer.camera.position.z};
        basis.target = {consumer.camera.target.x, consumer.camera.target.y, consumer.camera.target.z};
        const SkinCullVec up{consumer.camera.up.x, consumer.camera.up.y, consumer.camera.up.z};
        basis.forward = {basis.target[0] - basis.eye[0], basis.target[1] - basis.eye[1],
            basis.target[2] - basis.eye[2]};
        const double forward_length = std::sqrt(SkinCullDot(basis.forward, basis.forward));
        if (!std::isfinite(forward_length) || forward_length <= 0)
        {
            basis.valid = false;
            cull.views_valid = false;
            continue;
        }
        for (auto &value : basis.forward) value /= forward_length;
        basis.right = SkinCullCross(up, basis.forward);
        const double right_length = std::sqrt(SkinCullDot(basis.right, basis.right));
        if (!std::isfinite(right_length) || right_length <= 0)
        {
            basis.valid = false;
            cull.views_valid = false;
            continue;
        }
        for (auto &value : basis.right) value /= right_length;
        basis.vertical = SkinCullCross(basis.forward, basis.right);
        basis.tangent_y = std::tan(double(consumer.camera.vertical_fov_degrees) * std::numbers::pi / 360.0);
        basis.tangent_x = basis.tangent_y * double(consumer.render_active.width) /
            double(consumer.render_active.height);
        basis.valid = std::isfinite(basis.tangent_x) && std::isfinite(basis.tangent_y) &&
            basis.tangent_x > 0 && basis.tangent_y > 0;
        basis.side_x = std::hypot(1.0, basis.tangent_x);
        basis.side_y = std::hypot(1.0, basis.tangent_y);
        cull.views_valid &= basis.valid;
    }
    SkinCullVec sun{inputs.sun_direction.x, inputs.sun_direction.y, inputs.sun_direction.z};
    const double sun_length = std::sqrt(SkinCullDot(sun, sun));
    cull.sun_valid = std::isfinite(sun_length) && sun_length > 0;
    if (cull.sun_valid)
    {
        for (auto &value : sun) value /= sun_length;
        const SkinCullVec sun_up = std::abs(sun[1]) > 0.99 ? SkinCullVec{0, 0, 1} : SkinCullVec{0, 1, 0};
        cull.sun_right = SkinCullCross(sun_up, sun);
        const double sun_right_length = std::sqrt(SkinCullDot(cull.sun_right, cull.sun_right));
        cull.sun_valid = std::isfinite(sun_right_length) && sun_right_length > 0;
        if (cull.sun_valid)
        {
            for (auto &value : cull.sun_right) value /= sun_right_length;
            cull.sun_vertical = SkinCullCross(sun, cull.sun_right);
        }
    }
    return cull;
}

bool IntersectsSkinCullViews(const SkinCullInputs &inputs, const SkinCullViews &cull, Float3 center,
    float vertical_offset, float radius)
{
    if (!std::isfinite(center.x) || !std::isfinite(center.y) || !std::isfinite(center.z) ||
        !std::isfinite(radius) || inputs.views.empty() ||
        !std::isfinite(inputs.shadow_distance) || inputs.shadow_distance <= 0) return true;
    if (!cull.views_valid) return true;
    for (const auto &basis : cull.views)
    {
        const SkinCullVec point{center.x, double(center.y) + vertical_offset, center.z};
        const SkinCullVec delta{point[0] - basis.eye[0], point[1] - basis.eye[1], point[2] - basis.eye[2]};
        const double depth = SkinCullDot(delta, basis.forward);
        const double x = SkinCullDot(delta, basis.right), y = SkinCullDot(delta, basis.vertical);
        const double safe_radius = double(radius) + 2.0 + 0.0001 * std::sqrt(SkinCullDot(delta, delta));
        if (!std::isfinite(safe_radius)) return true;
        const bool camera_outside = depth + safe_radius < basis.near_plane ||
            depth - safe_radius > basis.far_plane ||
            std::abs(x) > depth * basis.tangent_x + safe_radius * basis.side_x ||
            std::abs(y) > depth * basis.tangent_y + safe_radius * basis.side_y;
        if (!camera_outside) return true;
        // Without virtual shadows this view still records three CSM cuts.
        // Their largest snapped square can admit offscreen casters; ignore
        // the light-space depth limit here to keep this test conservative.
        if (!cull.sun_valid) return true;
        const SkinCullVec shadow_delta{point[0] - basis.target[0], point[1] - basis.target[1],
            point[2] - basis.target[2]};
        const double half_extent = double(inputs.shadow_distance) * 0.5 + safe_radius + 2.0 +
            double(inputs.shadow_distance) / inputs.csm_resolution;
        if (!std::isfinite(half_extent) || half_extent <= 0 ||
            (std::abs(SkinCullDot(shadow_delta, cull.sun_right)) <= half_extent &&
             std::abs(SkinCullDot(shadow_delta, cull.sun_vertical)) <= half_extent))
            return true;
    }
    const SkinCullVec world_center{center.x, double(center.y) + vertical_offset, center.z};
    for (const auto &light : inputs.local_shadow_consumers)
    {
        const double distance = std::hypot(world_center[0] - light.center[0],
            world_center[1] - light.center[1], world_center[2] - light.center[2]);
        if (!std::isfinite(distance) || distance <= light.far_plane + radius + light.emitter_bound)
            return true;
    }
    return false;
}

struct DynamicSkinInputs
{
    std::span<const RenderInstance> instances;
    std::span<const std::uint32_t> ordered_source_indices;
    std::span<const std::uint32_t> original_source_ordinals;
    std::span<const std::uint16_t> ordered_lods;
    std::span<const std::uint64_t> attachment_ids;
    std::span<const AnimationPoseRef *const> poses_by_source;
    const ArcherPoseLookup &archer_pose;
    std::span<const DynamicTerrainSection> terrain_sections;
    std::size_t static_terrain_section_count{};
    std::span<const MonsterAsset, 6> monster_assets;
    std::span<const std::array<GeometryPageGpu, 2>, 6> monster_reduced_geometry;
    const GeometryPageGpu &archer_geometry;
    std::span<const float> environment_variant_radii;
    float archer_ground_offset{};
    // Null unless the previous deformation frame is a valid history source.
    const SkinVertexRanges *previous_ranges{};
    std::uint32_t previous_vertex_stride{};
    std::uint64_t previous_vertex_bytes{};
    bool history_reset{};
    bool non_view_consumer{};
    const SkinCullInputs &cull;
};

// Packs every ordered instance and reserves skin cache ranges for the skinned
// instances some view, shadow or attachment can observe.
Result PrepareDynamicSkins(const DynamicSkinInputs &inputs, SkinCache &history,
    DynamicSkinRows &rows, std::span<GpuInstance> gpu_instances, SkinVertexRanges &ranges)
{
    history.BeginFrame(inputs.history_reset);
    static_assert(sizeof(Vertex) == 76 && SkinVertexRanges::kVertexBytes == 36);
    const auto instance_count = inputs.instances.size();
    rows.offsets.assign(instance_count, 0);
    rows.previous_offsets.assign(instance_count, 0);
    rows.vertex_counts.assign(instance_count, 0);
    rows.geometry_ids.assign(instance_count, 0);
    rows.pose_flags.assign(instance_count, 0);
    rows.pose_times.assign(instance_count, 1.0f);
    rows.history.assign(instance_count, 0);
    rows.cooked_bounds.assign(instance_count, 0);
    rows.needed.assign(instance_count, 0);
    rows.canonical_inputs.resize(instance_count);
    rows.slots.assign(instance_count, std::numeric_limits<std::uint32_t>::max());
    const auto cull_views = PrepareSkinCullViews(inputs.cull);
    for (std::size_t index = 0; index < instance_count; ++index)
    {
        const auto &source = inputs.instances[index];
        const auto source_index = inputs.ordered_source_indices[index];
        const bool environment = render_data::IsEnvironmentMesh(source.mesh);
        auto position = source.position;
        auto yaw_value = source.yaw;
        auto vertical_offset = environment ? 0.0f : source.mesh == RenderMesh::Archer
                                         ? inputs.archer_ground_offset * source.scale.y
                                         : IsMonsterMesh(source.mesh)
                                             ? inputs.monster_assets[static_cast<std::size_t>(
                                                   static_cast<std::uint32_t>(source.mesh) -
                                                   static_cast<std::uint32_t>(RenderMesh::MonsterMelee))]
                                                   .ground_offset * source.scale.y
                                             : source.scale.y * 0.5f;
        const auto mesh = PackGpuInstanceMesh(source.mesh, source.environment_variant);
        float animation_time = UsesTerrainSection(source.mesh)
            ? std::bit_cast<float>(DynamicTerrainSectionIndex(inputs.terrain_sections,
                  inputs.static_terrain_section_count, source_index, source))
            : (source.mesh == RenderMesh::Grass || source.mesh == RenderMesh::GroundDetail
                          ? PackSurfaceSlope(source.surface_slope) : 0.0f);
        const AnimationPoseRef *skin_pose = nullptr;
        RenderPoseKey pose_key{};
        if (source.mesh == RenderMesh::Archer) skin_pose = &inputs.archer_pose(index);
        if (IsMonsterMesh(source.mesh))
            skin_pose = inputs.poses_by_source[inputs.original_source_ordinals[source_index]];
        float conservative_radius = 1.0f;
        if (environment)
        {
            conservative_radius =
                inputs.environment_variant_radii[render_data::EnvironmentGeometryOrdinal(
                    source.mesh, source.environment_variant)] *
                std::max({std::abs(source.scale.x), std::abs(source.scale.y),
                          std::abs(source.scale.z)});
        }
        else if (source.mesh == RenderMesh::Archer || IsMonsterMesh(source.mesh))
        {
            const auto key = MakeRenderSceneInstanceKey(
                source.stable_id, inputs.original_source_ordinals[source_index]);
            const auto skin = history.Resolve(
                key, source, skin_pose,
                source.mesh == RenderMesh::Archer ? 1.75f : 1.5f);
            pose_key = skin.current_pose;
            conservative_radius = skin.conservative_radius;
            const auto monster_family = static_cast<std::uint32_t>(source.mesh) -
                static_cast<std::uint32_t>(RenderMesh::MonsterMelee);
            const auto selected_lod = inputs.ordered_lods[index];
            const GeometryPageGpu *skin_geometry = source.mesh == RenderMesh::Archer
                ? &inputs.archer_geometry
                : selected_lod == 0 ? static_cast<const GeometryPageGpu *>(&inputs.monster_assets[monster_family])
                : &inputs.monster_reduced_geometry[monster_family][selected_lod - 1u];
            const auto vertex_count = skin_geometry->vertex_count;
            const auto geometry_identity = (std::uint64_t(skin_geometry->generation) << 32u) | skin_geometry->page_slot;
            rows.geometry_ids[index] = geometry_identity;
            if (IsMonsterMesh(source.mesh))
            {
                rows.pose_flags[index] =
                    static_cast<std::uint32_t>(skin.current_clip) << kInstanceMeshVariantShift;
                rows.pose_times[index] = skin.current_time;
                const auto &asset = inputs.monster_assets[monster_family];
                vertical_offset = ComputeMonsterVerticalOffset(
                    asset, skin.current_clip, skin.current_time, source.scale.y);
                const auto clip = static_cast<std::size_t>(skin.current_clip);
                if (asset.deformation_flags == render_data::kMonsterBoundsPositionEnclosure &&
                    source.animation_clip_id.value == 0 &&
                    (!skin_pose || (skin_pose->secondary_weight == 0.0f &&
                        skin_pose->upper_body_weight == 0.0f)) &&
                    selected_lod < asset.geometry_lods.size() &&
                    (asset.geometry_lods[selected_lod].flags & render_data::kGeometryFlagSkinned) != 0 &&
                    asset.geometry_lods[selected_lod].vertex_count == skin_geometry->vertex_count &&
                    clip < asset.clip_meta.size() &&
                    std::isfinite(skin.current_time) &&
                    std::isfinite(source.scale.x) && std::isfinite(source.scale.y) &&
                    std::isfinite(source.scale.z))
                {
                    const auto meta = asset.clip_meta[clip];
                    if (meta.y != 0)
                    {
                        const auto frame_position = std::clamp(skin.current_time, 0.0f, 1.0f) *
                            static_cast<float>(meta.y - 1u);
                        const auto frame_index = std::min(static_cast<std::uint32_t>(std::floor(frame_position)), meta.y - 1u);
                        const auto *bound = asset.IntervalBound(selected_lod, skin.current_clip, frame_index);
                        if (bound)
                        {
                            std::array<double, 3> extent{};
                            const std::array<double, 3> scale{source.scale.x, source.scale.y, source.scale.z};
                            for (std::size_t axis = 0; axis < 3; ++axis)
                            {
                                extent[axis] = std::max(std::abs(double(bound->minimum[axis])),
                                    std::abs(double(bound->maximum[axis]))) *
                                    std::abs(scale[axis]);
                            }
                            const double radius = std::hypot(extent[0], extent[1], extent[2]) * 1.0011 + 0.001;
                            if (std::isfinite(radius) && radius < FLT_MAX / 2)
                            {
                                conservative_radius = std::max(conservative_radius,
                                    std::nextafter(static_cast<float>(radius), FLT_MAX));
                                rows.cooked_bounds[index] = 1;
                            }
                        }
                    }
                }
            }
            const bool attached_skin_consumer = source.stable_id != 0 &&
                std::ranges::binary_search(inputs.attachment_ids, source.stable_id);
            const bool needed = !rows.cooked_bounds[index] || inputs.non_view_consumer ||
                attached_skin_consumer ||
                IntersectsSkinCullViews(inputs.cull, cull_views, position, vertical_offset, conservative_radius);
#ifndef NDEBUG
            if (!needed)
                assert(IsMonsterMesh(source.mesh) && rows.cooked_bounds[index] &&
                    !inputs.non_view_consumer && !attached_skin_consumer);
#endif
            if (needed)
            {
                rows.needed[index] = 1;
                SkinVertexRange range;
                const bool has_range = ranges.Resolve(key, vertex_count, range, geometry_identity);
                if (vertex_count >= (1u << 20u))
                    return Result::Failure(ErrorCode::InvalidArgument, "hs_renderer_d3d12",
                        "Skin cache vertex range exceeds shader addressing.");
                if (!has_range)
                    return Result::Failure(ErrorCode::InvalidArgument, "hs_renderer_d3d12",
                        "Skin cache vertex range conflicts with its instance.");
                rows.offsets[index] = range.offset;
                rows.vertex_counts[index] = range.count;
                const auto *previous_range = inputs.previous_ranges ? inputs.previous_ranges->Find(key) : nullptr;
                rows.history[index] = skin.history_valid && previous_range &&
                    previous_range->count == vertex_count &&
                    previous_range->geometry_identity == geometry_identity &&
                    SkinVertexRangeFits(previous_range->offset, vertex_count, inputs.previous_vertex_stride,
                        inputs.previous_vertex_bytes) ? 1u : 0u;
                if (rows.history[index])
                    rows.previous_offsets[index] = previous_range->offset;
            }
        }
        else pose_key = MakeRenderPoseKey(source, nullptr);
        gpu_instances[index] = {{position.x, position.y + vertical_offset, position.z,
                                 conservative_radius},
                                {source.scale.x, source.scale.y, source.scale.z, 1.0f},
                                source.color_rgba,
                                mesh,
                                yaw_value,
                                animation_time};
        rows.canonical_inputs[index] = {
            pose_key, MakeRenderContentKey(source),
            rows.geometry_ids[index], source.revisions.transform,
            source.revisions.material, source.status_visual_mask};
    }
    return Result::Success();
}

struct DynamicSceneReconcileInputs
{
    std::span<const RenderInstance> instances;
    std::span<const GpuInstance> gpu_instances;
    std::span<const std::uint32_t> ordered_source_indices;
    std::span<const std::uint32_t> original_source_ordinals;
    const EntitySurfaceFrame &entity_surfaces;
    // Empty without a previous instance snapshot.
    std::span<const InstanceHistory> previous_identities;
    std::uint32_t previous_skin_vertex_stride{};
    // Indexed by persistent slot.
    std::byte *view_skins{};
    bool new_session{};
};

struct DynamicSceneReconcile
{
    bool have_skinned_instances{};
    bool reads_previous_instance_scene{};
};

// Keeps transform, material and deformation payloads in stable GPU slots; draw
// order, LOD fade and draw flags go to the per-frame draw reference stream.
Result ReconcileDynamicScene(const DynamicSceneReconcileInputs &inputs, PersistentGpuSceneSlots &slots,
    DynamicSkinRows &rows, std::span<GpuStaticDrawRef> draw_refs, DynamicSceneReconcile &reconcile)
{
    slots.BeginFrame(inputs.new_session);
    const auto &previous = inputs.previous_identities;
    for (std::size_t index = 0; index < inputs.instances.size(); ++index)
    {
        const auto &source = inputs.instances[index];
        const auto environment = render_data::IsEnvironmentMesh(source.mesh);
        const auto monster = IsMonsterMesh(source.mesh);
        const auto skinned = rows.needed[index] != 0;
        GpuSceneMetadata scene_metadata{
            source.asset_id.value,
            source.material_id.value,
            std::numeric_limits<std::uint32_t>::max(),
            skinned ? render_data::kDrawCachedSkin : 0u,
            0u,
            inputs.entity_surfaces.InstancePayload(source.stable_id),
            rows.offsets[index], rows.previous_offsets[index],
            SkinVertexRanges::kVertexBytes,
            inputs.previous_skin_vertex_stride};
        GpuSceneSkinEntry view_skin{
            scene_metadata.skin_index, scene_metadata.skin_flags,
            scene_metadata.skin_vertex_offset, scene_metadata.previous_skin_vertex_offset,
            scene_metadata.skin_vertex_stride, scene_metadata.previous_skin_vertex_stride};
        scene_metadata.previous_skin_vertex_offset = 0;
        scene_metadata.previous_skin_vertex_stride = SkinVertexRanges::kVertexBytes;
        const auto &current_instance = inputs.gpu_instances[index];
        const auto slot = slots.Upsert(
            MakeRenderSceneInstanceKey(source.stable_id,
                inputs.original_source_ordinals[inputs.ordered_source_indices[index]]),
            current_instance, scene_metadata, rows.canonical_inputs[index]);
        if (slot.conflict)
            return Result::Failure(
                ErrorCode::InvalidState, "hs_renderer_d3d12",
                "A stable render instance produced conflicting persistent GPU payloads.");
        view_skin.skin_index = skinned ? slot.index : std::numeric_limits<std::uint32_t>::max();
        std::memcpy(inputs.view_skins + slot.index * sizeof(GpuSceneSkinEntry), &view_skin, sizeof(view_skin));
        if (skinned)
        {
            rows.slots[index] = slot.index;
            reconcile.have_skinned_instances = true;
        }
        const bool continuous_motion = slot.index < previous.size() &&
            previous[slot.index].generation == slot.generation &&
            previous[slot.index].motion_epoch == source.motion_epoch;
        auto draw_flags = environment ? 0u : rows.pose_flags[index];
        if (skinned) draw_flags |= render_data::kDrawCachedSkin;
        if (rows.cooked_bounds[index]) draw_flags |= render_data::kDrawCookedSkinBounds;
        if (render_data::HasEnvironmentWind(source.mesh, source.environment_variant) && continuous_motion &&
            previous[slot.index].mesh == current_instance.mesh)
            draw_flags |= render_data::kDrawWindHistory;
        if (skinned && rows.history[index] && continuous_motion)
            draw_flags |= render_data::kDrawCachedSkinHistory;
        draw_refs[index] = {
            slot.index,
            draw_flags,
            environment ? 1.0f : (monster ? rows.pose_times[index] : 1.0f),
            slot.generation};
        reconcile.reads_previous_instance_scene |=
            (draw_flags & (render_data::kDrawCachedSkinHistory | render_data::kDrawWindHistory)) != 0;
    }
    slots.EndFrame();
    return Result::Success();
}

struct StaticDrawInputs
{
    std::span<const RenderInstance> instances;
    std::uint32_t generation{};
    float foliage_density{};
};

// Leaf references per environment family, then the static ground. All three
// LOD buckets of a family share its reference range.
Result BuildStaticDrawData(const StaticDrawInputs &inputs, StaticDrawData &draws)
{
    std::array<std::vector<GpuStaticDrawRef>, kEnvironmentVisibilityBucketCount> static_environment_buckets;
    std::array<std::vector<GeometryDemandPoint>, kEnvironmentMaterialNames.size()> demand_points;
    std::vector<GpuStaticDrawRef> static_ground_bucket;
    for (std::size_t index = 0; index < inputs.instances.size(); ++index)
    {
        const auto &source = inputs.instances[index];
        const auto instance_index = static_cast<std::uint32_t>(index);
        if (render_data::IsEnvironmentMesh(source.mesh))
        {
            if (!RetainDecorativeFoliage(source, index, inputs.foliage_density)) continue;
            const std::size_t ordinal = render_data::EnvironmentGeometryOrdinal(source.mesh, source.environment_variant);
            const auto base = ordinal * 3;
            static_environment_buckets[base].push_back({instance_index, 0, 1.0f, inputs.generation});
            demand_points[ordinal].push_back({{source.position.x, source.position.y, source.position.z},
                std::max({std::abs(source.scale.x), std::abs(source.scale.y), std::abs(source.scale.z)}),
                instance_index, render_data::HasEnvironmentWind(source.mesh, source.environment_variant)});
        }
        else if (source.mesh == RenderMesh::Ground || source.mesh == RenderMesh::DirtPatch)
            static_ground_bucket.push_back({instance_index, 0, 1.0f, inputs.generation});
        else
            return Result::Failure(ErrorCode::InvalidArgument, "hs_renderer_d3d12",
                                   "Unsupported mesh in static scene.");
    }
    for (std::size_t asset = 0; asset < static_environment_buckets.size(); asset += 3)
    {
        const auto &bucket = static_environment_buckets[asset];
        const auto begin = draws.refs.size();
        draws.refs.insert(draws.refs.end(), bucket.begin(), bucket.end());
        for (std::size_t lod = 0; lod < 3; ++lod)
            draws.ranges[asset + lod] = {begin, bucket.size()};
        draws.geometry_demand_cells[asset / 3] = BuildGeometryDemandCells(demand_points[asset / 3]);
    }
    draws.ground_range = {draws.refs.size(), static_ground_bucket.size()};
    draws.refs.insert(draws.refs.end(), static_ground_bucket.begin(), static_ground_bucket.end());
    draws.leaf_count = draws.refs.size();
    draws.shadow_bases.resize(draws.leaf_count);
    draws.shadow_keys.reserve(draws.leaf_count);
    for (const auto &reference : draws.refs)
    {
        const auto &source = inputs.instances[reference.instance_index];
        draws.shadow_keys.emplace_back(true, source.stable_id,
            source.stable_id == 0 ? reference.instance_index + 1u : 0u);
    }
    draws.foliage_density = inputs.foliage_density;
    draws.valid = true;
    return Result::Success();
}

constexpr std::size_t kArcherVisibilityBucket = kEnvironmentVisibilityBucketCount;
constexpr std::size_t kMonsterVisibilityBucketBegin = kArcherVisibilityBucket + 1;

struct VisibilityRangeInputs
{
    std::span<const std::pair<std::size_t, std::size_t>> static_environment;
    std::span<const bool> cluster_active;
    std::span<const std::pair<std::size_t, std::size_t>> dynamic_environment;
    std::pair<std::size_t, std::size_t> archer{};
    std::uint32_t archer_index_count{};
    // Base LODs of the six families, then each family's two reduced LODs.
    std::span<const std::pair<std::size_t, std::size_t>, 18> monster_buckets;
    std::span<const MonsterAsset, 6> monster_assets;
    std::span<const std::array<GeometryPageGpu, 2>, 6> monster_reduced_geometry;
    std::span<const GeometryMaterialDomains, kGpuVisibilityBucketCount> material_domains;
};

// The trailing range of each table is reserved for the HZB metadata record.
struct VisibilityRanges
{
    std::array<GpuStaticVisibilityRange, kGpuVisibilityBucketCount + 1> static_ranges{}, dynamic_ranges{};
    std::array<std::uint32_t, kGpuVisibilityBucketCount> static_output_begins{}, dynamic_output_begins{};
    std::size_t visible_ref_count{}, visible_ref_stride{}, visible_ref_capacity{};
    std::size_t dynamic_visible_ref_stride{}, dynamic_visible_ref_capacity{};
    std::array<TranslucencyDraw, kGpuVisibilityBucketCount * 2> translucency_storage{};
    std::size_t translucency_count{};
};

Result BuildVisibilityRanges(const VisibilityRangeInputs &inputs, VisibilityRanges &ranges)
{
    std::size_t static_output_count{};
    for (std::size_t asset = 0; asset < inputs.static_environment.size(); asset += 3)
        for (std::size_t lod = 0; lod < 3; ++lod)
        {
            ranges.static_output_begins[asset + lod] = static_cast<std::uint32_t>(static_output_count);
            static_output_count += inputs.static_environment[asset].second;
        }
    for (auto &range : ranges.static_ranges)
        range.argument_stride = static_cast<std::uint32_t>(kGpuVisibilityBucketCount);
    for (std::size_t asset = 0; asset < inputs.static_environment.size(); ++asset)
    {
        const auto [begin, count] = inputs.static_environment[asset];
        ranges.static_ranges[asset] = {
            static_cast<std::uint32_t>(begin), static_cast<std::uint32_t>(count),
            0,
            static_cast<std::uint32_t>(kGpuVisibilityBucketCount)};
        if (inputs.cluster_active[asset / 3]) ranges.static_ranges[asset].count = 0;
    }
    ranges.visible_ref_count = static_output_count;
    ranges.visible_ref_stride = std::max<std::size_t>(ranges.visible_ref_count, 1);
    if (ranges.visible_ref_stride > std::numeric_limits<std::uint32_t>::max() / kGpuVisibilityViewCount ||
        ranges.visible_ref_stride > std::numeric_limits<std::size_t>::max() /
            (kGpuVisibilityViewCount * sizeof(GpuStaticDrawRef)))
        return Result::Failure(ErrorCode::InvalidArgument, "hs_renderer_d3d12",
                               "Static visibility output index overflow.");
    ranges.visible_ref_capacity = ranges.visible_ref_stride * kGpuVisibilityViewCount;
    for (auto &range : ranges.dynamic_ranges)
        range.argument_stride = static_cast<std::uint32_t>(kGpuVisibilityBucketCount);
    std::size_t dynamic_output_count = inputs.dynamic_environment.front().first;
    for (std::size_t asset = 0; asset < inputs.dynamic_environment.size(); ++asset)
    {
        const auto [begin, count] = inputs.dynamic_environment[asset];
        ranges.dynamic_ranges[asset] = {
            static_cast<std::uint32_t>(begin), static_cast<std::uint32_t>(count),
            0,
            static_cast<std::uint32_t>(kGpuVisibilityBucketCount)};
        ranges.dynamic_output_begins[asset] = static_cast<std::uint32_t>(dynamic_output_count);
        dynamic_output_count += count;
    }
    ranges.dynamic_visible_ref_stride = std::max<std::size_t>(dynamic_output_count, 1);
    if (ranges.dynamic_visible_ref_stride > std::numeric_limits<std::uint32_t>::max() / kGpuVisibilityViewCount ||
        ranges.dynamic_visible_ref_stride > std::numeric_limits<std::size_t>::max() /
            (kGpuVisibilityViewCount * sizeof(GpuStaticDrawRef)))
        return Result::Failure(ErrorCode::InvalidArgument, "hs_renderer_d3d12",
                               "Dynamic visibility output index overflow.");
    ranges.dynamic_visible_ref_capacity = ranges.dynamic_visible_ref_stride * kGpuVisibilityViewCount;
    if (inputs.archer.second != 0)
    {
        ranges.dynamic_output_begins[kArcherVisibilityBucket] = static_cast<std::uint32_t>(inputs.archer.first);
        ranges.dynamic_ranges[kArcherVisibilityBucket] = {
            static_cast<std::uint32_t>(inputs.archer.first),
            static_cast<std::uint32_t>(inputs.archer.second),
            inputs.archer_index_count,
            static_cast<std::uint32_t>(kGpuVisibilityBucketCount)};
    }
    for (std::size_t asset = 0; asset < inputs.monster_buckets.size(); ++asset)
    {
        const auto [begin, count] = inputs.monster_buckets[asset];
        ranges.dynamic_output_begins[kMonsterVisibilityBucketBegin + asset] = static_cast<std::uint32_t>(begin);
        if (count == 0) continue;
        ranges.dynamic_ranges[kMonsterVisibilityBucketBegin + asset] = {
            static_cast<std::uint32_t>(begin), static_cast<std::uint32_t>(count),
            asset < 6 ? inputs.monster_assets[asset].index_count
                : inputs.monster_reduced_geometry[(asset - 6) / 2][(asset - 6) % 2].index_count,
            static_cast<std::uint32_t>(kGpuVisibilityBucketCount)};
    }
    for (const bool immutable : {false, true})
        for (std::size_t order = 0; order < kGpuVisibilityBucketCount; ++order)
        {
            const auto bucket = (order + kEnvironmentVisibilityBucketCount) % kGpuVisibilityBucketCount;
            if (!inputs.material_domains[bucket].translucent) continue;
            const auto &source = immutable ? ranges.static_ranges[bucket] : ranges.dynamic_ranges[bucket];
            if (source.count)
                ranges.translucency_storage[ranges.translucency_count++] =
                    {bucket, source.begin, source.count, immutable};
        }
    return Result::Success();
}

constexpr std::uint32_t kMaxDistortions = 32;
constexpr std::uint32_t kMaxDecals = VfxDecalCandidates::kCapacity;
constexpr std::size_t kMaxFresnelShells = 32;

struct FrameUploadInputs
{
    std::size_t instance_count{};
    std::size_t entity_surface_bytes{};
    std::size_t particle_spawn_count{};
    std::span<const VfxGroundSpawnInput> ground_spawns;
    std::size_t flash_spawn_count{}, owner_mesh_count{};
    std::size_t ribbon_update_count{}, ribbon_output_count{};
    std::span<const VfxDistortionInput> distortions;
    std::size_t fresnel_count{};
    std::size_t archer_instance_count{};
    std::uint32_t archer_bone_count{};
    std::size_t dynamic_slot_count{};
};

struct FrameUploadLayout
{
    std::size_t dynamic_scene_staging_capacity{};
    std::size_t particle_spawn_data_offset{}, particle_owner_data_offset{};
    std::size_t ground_ring_data_offset{}, flash_data_offset{}, owner_mesh_data_offset{};
    std::size_t ribbon_update_offset{}, ribbon_output_offset{};
    std::size_t ground_gap_offset{}, ground_gap_count{};
    std::size_t distortion_data_offset{}, decal_data_offset{}, fresnel_data_offset{};
    std::size_t dynamic_ref_data_offset{};
    std::size_t visibility_range_offset{}, dynamic_visibility_range_offset{}, retest_visibility_range_offset{};
    std::size_t archer_palette_data_offset{}, archer_palette_stride{}, archer_palette_bytes{};
    std::size_t view_skin_data_offset{}, view_skin_slot_capacity{};
    std::size_t required_upload_size{};
};

constexpr std::size_t AlignUpload(std::size_t offset)
{
    return (offset + 255u) & ~std::size_t{255u};
}

Result PlanFrameUpload(const FrameUploadInputs &inputs, FrameUploadLayout &layout)
{
    constexpr auto kSizeMax = std::numeric_limits<std::size_t>::max();
    if (inputs.instance_count >
        (kSizeMax - kInstanceDataOffset - sizeof(GpuSceneTableHeader) - 255u - inputs.entity_surface_bytes) /
            kGpuSceneSlotPayloadBytes)
        return Result::Failure(
            ErrorCode::InvalidArgument, "hs_renderer_d3d12",
            "Dynamic split GPU scene staging size overflow.");
    layout.dynamic_scene_staging_capacity =
        sizeof(GpuSceneTableHeader) + kGpuSceneSlotPayloadBytes * inputs.instance_count + inputs.entity_surface_bytes;
    layout.particle_spawn_data_offset = AlignUpload(kInstanceDataOffset + layout.dynamic_scene_staging_capacity);
    layout.particle_owner_data_offset = AlignUpload(layout.particle_spawn_data_offset +
        sizeof(GpuParticleSpawnCommand) * std::max<std::size_t>(inputs.particle_spawn_count, 1));
    layout.ground_ring_data_offset =
        AlignUpload(layout.particle_owner_data_offset + sizeof(std::uint32_t) * kParticleCount);
    layout.flash_data_offset = AlignUpload(layout.ground_ring_data_offset +
        sizeof(GpuParticleSpawnCommand) * std::max<std::size_t>(inputs.ground_spawns.size(), 1));
    if (inputs.ground_spawns.size() > std::numeric_limits<UINT>::max() ||
        std::max<std::size_t>(inputs.ground_spawns.size(), 1) >
            (kSizeMax - layout.ground_ring_data_offset) / sizeof(GpuParticleSpawnCommand))
        return Result::Failure(ErrorCode::InvalidArgument, "hs_renderer_d3d12",
                               "Too many authored ground rings for frame upload.");
    if (inputs.flash_spawn_count > std::numeric_limits<UINT>::max() ||
        std::max<std::size_t>(inputs.flash_spawn_count, 1) >
            (kSizeMax - layout.flash_data_offset) / sizeof(GpuParticleSpawnCommand))
        return Result::Failure(ErrorCode::InvalidArgument, "hs_renderer_d3d12",
                               "Too many authored flashes for frame upload.");
    layout.owner_mesh_data_offset = AlignUpload(layout.flash_data_offset +
        sizeof(GpuParticleSpawnCommand) * std::max<std::size_t>(inputs.flash_spawn_count, 1));
    if (inputs.owner_mesh_count > std::numeric_limits<UINT>::max() ||
        std::max<std::size_t>(inputs.owner_mesh_count, 1) >
            (kSizeMax - layout.owner_mesh_data_offset) / sizeof(GpuParticleSpawnCommand))
        return Result::Failure(ErrorCode::InvalidArgument, "hs_renderer_d3d12", "Too many owner mesh commands.");
    layout.ribbon_update_offset = AlignUpload(layout.owner_mesh_data_offset +
        sizeof(GpuParticleSpawnCommand) * std::max<std::size_t>(inputs.owner_mesh_count, 1));
    layout.ribbon_output_offset = AlignUpload(layout.ribbon_update_offset +
        sizeof(GpuRibbonSourceUpdate) * std::max<std::size_t>(inputs.ribbon_update_count, 1));
    layout.ground_gap_offset = AlignUpload(layout.ribbon_output_offset +
        sizeof(GpuRibbonOutput) * std::max<std::size_t>(inputs.ribbon_output_count, 1));
    auto &gap_count = layout.ground_gap_count;
    for (const auto &spawn : inputs.ground_spawns)
    {
        if (spawn.geometry.GapCount() > std::numeric_limits<UINT>::max() - gap_count)
            return Result::Failure(ErrorCode::InvalidArgument, "hs_renderer_d3d12", "Ground gap index overflow.");
        gap_count += spawn.geometry.GapCount();
    }
    for (const auto &distortion : inputs.distortions)
    {
        if (distortion.shape != VfxDistortionShape::GappedAnnulus) continue;
        if (distortion.GapCount() > std::numeric_limits<UINT>::max() - gap_count)
            return Result::Failure(ErrorCode::InvalidArgument, "hs_renderer_d3d12", "Distortion gap index overflow.");
        gap_count += distortion.GapCount();
    }
    if (std::max<std::size_t>(gap_count, 1) > (kSizeMax - layout.ground_gap_offset) / sizeof(float))
        return Result::Failure(ErrorCode::InvalidArgument, "hs_renderer_d3d12", "Ground gap upload overflow.");
    layout.distortion_data_offset =
        AlignUpload(layout.ground_gap_offset + sizeof(float) * std::max<std::size_t>(gap_count, 1));
    layout.decal_data_offset = AlignUpload(layout.distortion_data_offset + sizeof(GpuDistortion) * kMaxDistortions);
    if (inputs.fresnel_count > kMaxFresnelShells)
        return Result::Failure(ErrorCode::InvalidArgument, "hs_renderer_d3d12",
                               "Too many Fresnel shell commands.");
    layout.fresnel_data_offset = AlignUpload(layout.decal_data_offset + sizeof(GpuDecal) * kMaxDecals);
    layout.dynamic_ref_data_offset =
        AlignUpload(layout.fresnel_data_offset + sizeof(GpuFresnelShell) * kMaxFresnelShells);
    if (inputs.instance_count > std::numeric_limits<UINT>::max() ||
        inputs.instance_count > (kSizeMax - layout.dynamic_ref_data_offset) / sizeof(GpuStaticDrawRef))
        return Result::Failure(ErrorCode::InvalidArgument, "hs_renderer_d3d12",
                               "Dynamic draw reference overflow.");
    layout.visibility_range_offset = AlignUpload(layout.dynamic_ref_data_offset +
        sizeof(GpuStaticDrawRef) * std::max<std::size_t>(inputs.instance_count, 1));
    layout.dynamic_visibility_range_offset = layout.visibility_range_offset + sizeof(VisibilityRanges::static_ranges);
    layout.retest_visibility_range_offset =
        layout.dynamic_visibility_range_offset + sizeof(VisibilityRanges::dynamic_ranges);
    layout.archer_palette_data_offset =
        AlignUpload(layout.retest_visibility_range_offset + sizeof(VisibilityRanges::static_ranges));
    if ((inputs.archer_instance_count != 0 && inputs.archer_bone_count == 0) ||
        inputs.archer_bone_count > kMaxCharacterBones ||
        inputs.archer_bone_count > kSizeMax / sizeof(DirectX::XMFLOAT4X4))
        return Result::Failure(ErrorCode::InvalidState, "hs_renderer_d3d12",
                               "Archer skeleton exceeds the frame palette ABI.");
    layout.archer_palette_stride =
        static_cast<std::size_t>(inputs.archer_bone_count) * sizeof(DirectX::XMFLOAT4X4);
    if (inputs.archer_instance_count > 0 &&
        layout.archer_palette_stride > kSizeMax / inputs.archer_instance_count)
        return Result::Failure(ErrorCode::InvalidArgument, "hs_renderer_d3d12",
                               "Archer palette upload size overflow.");
    const auto archer_palette_bytes = layout.archer_palette_bytes =
        layout.archer_palette_stride * inputs.archer_instance_count;
    if (archer_palette_bytes > kSizeMax - 255u ||
        layout.archer_palette_data_offset > kSizeMax - archer_palette_bytes - 255u)
        return Result::Failure(ErrorCode::InvalidArgument, "hs_renderer_d3d12",
                               "Archer palette upload range overflow.");
    layout.view_skin_data_offset = AlignUpload(layout.archer_palette_data_offset + archer_palette_bytes);
    // Slot reconciliation can append at most one slot per instance.
    layout.view_skin_slot_capacity = std::max<std::size_t>(1, inputs.dynamic_slot_count + inputs.instance_count);
    if (layout.view_skin_slot_capacity > UINT32_MAX / sizeof(GpuSceneSkinEntry) ||
        layout.view_skin_data_offset > kSizeMax - layout.view_skin_slot_capacity * sizeof(GpuSceneSkinEntry))
        return Result::Failure(ErrorCode::InvalidArgument, "hs_renderer_d3d12",
                               "View skin upload range exceeds its byte-address ABI.");
    layout.required_upload_size =
        layout.view_skin_data_offset + layout.view_skin_slot_capacity * sizeof(GpuSceneSkinEntry);
    return Result::Success();
}

struct VisibilityPassInputs
{
    ResourceVersion dynamic_lod, static_lod, geometry_records, dynamic_instances, skin_bounds,
        static_instances, static_refs, previous_hzb, static_visible_refs, static_draw_args,
        dynamic_visible_refs, dynamic_draw_args, static_rejected_refs, static_rejected_args;
    bool static_lod_state{}, skinned_instances{}, static_instances_buffer{}, static_refs_buffer{};
};

VisibilityGraphLayout::Outputs DeclareVisibilityPass(PassBuilder &pass, const VisibilityPassInputs &inputs)
{
    VisibilityGraphLayout::Outputs outputs;
    outputs.dynamic_lod = pass.ReadWrite(inputs.dynamic_lod, Access::UnorderedWrite);
    outputs.static_lod = inputs.static_lod_state
        ? pass.ReadWrite(inputs.static_lod, Access::UnorderedWrite) : inputs.static_lod;
    outputs.geometry_records = pass.ReadWrite(inputs.geometry_records, Access::UnorderedWrite);
    pass.Read(inputs.dynamic_instances, Access::ComputeRead);
    if (inputs.skinned_instances) pass.Read(inputs.skin_bounds, Access::ComputeRead);
    if (inputs.static_instances_buffer) pass.Read(inputs.static_instances, Access::ComputeRead);
    if (inputs.static_refs_buffer) pass.Read(inputs.static_refs, Access::ComputeRead);
    pass.Read(inputs.previous_hzb, Access::ComputeRead);
    outputs.static_visible_refs = pass.Write(inputs.static_visible_refs, Access::UnorderedWrite);
    outputs.static_draw_args = pass.Write(inputs.static_draw_args, Access::UnorderedWrite);
    outputs.dynamic_visible_refs = pass.Write(inputs.dynamic_visible_refs, Access::UnorderedWrite);
    outputs.dynamic_draw_args = pass.Write(inputs.dynamic_draw_args, Access::UnorderedWrite);
    outputs.static_rejected_refs = pass.Write(inputs.static_rejected_refs, Access::UnorderedWrite);
    outputs.static_rejected_args = pass.Write(inputs.static_rejected_args, Access::UnorderedWrite);
    return outputs;
}

struct VisibilityRetestInputs
{
    ResourceVersion static_instances, static_refs, static_rejected_refs, static_rejected_args,
        geometry_records, current_hzb, static_retest_refs, static_retest_args;
    bool static_instances_buffer{}, static_refs_buffer{};
};

struct VisibilityRetestVersions
{
    ResourceVersion records, refs, args;
};

VisibilityRetestVersions DeclareVisibilityRetestPass(PassBuilder &pass, const VisibilityRetestInputs &inputs)
{
    if (inputs.static_instances_buffer) pass.Read(inputs.static_instances, Access::ComputeRead);
    if (inputs.static_refs_buffer) pass.Read(inputs.static_refs, Access::ComputeRead);
    pass.Read(inputs.static_rejected_refs, Access::ComputeRead);
    pass.Read(inputs.static_rejected_args, Access::UnorderedRead);
    const auto records = pass.ReadWrite(inputs.geometry_records, Access::UnorderedWrite);
    pass.Read(inputs.current_hzb, Access::ComputeRead);
    const auto refs = pass.Write(inputs.static_retest_refs, Access::UnorderedWrite);
    const auto args = pass.Write(inputs.static_retest_args, Access::UnorderedWrite);
    return {records, refs, args};
}

std::uint64_t HashImportName(std::string_view name) noexcept
{
    std::uint64_t hash = 14695981039346656037ull;
    for (const unsigned char c : name) hash = (hash ^ c) * 1099511628211ull;
    return hash;
}

// Retained frames rebind the recorded slots in declaration order; deduplication
// is keyed by allocation owner, never by rescanning prior imports.
struct FrameGraphImports
{
    RenderGraphBuilder &graph;
    ID3D12Device *device{};
    std::vector<FrameGraphLayout::ImportSlot> &slots;
    const std::pmr::unordered_map<ID3D12Resource *, ResourceHandle> &canonical_textures;
    std::pmr::unordered_map<AllocationResource *, ResourceHandle> imported;
    bool restored{};
    std::size_t cursor{};
    bool binding_failed{};

    ResourceHandle Import(AllocationResource &resource, Access initial, std::string_view name, ResourceKind kind)
    {
        if (const auto existing = imported.find(&resource); existing != imported.end()) return existing->second;
        if (resource.allocation)
            if (auto certified = resource.EnsureNativeContract(device); !certified) binding_failed = true;
        if (kind == ResourceKind::Texture)
            if (const auto canonical = canonical_textures.find(resource.resource.Get());
                canonical != canonical_textures.end())
            {
                imported.emplace(&resource, canonical->second);
                return canonical->second;
            }
        const auto access = resource.graph_access == Access::Undefined ? initial : resource.graph_access;
        const ExternalResource external{resource.resource.Get(), resource.graph_completion, resource.graph_queue, {},
            resource.NativeContract()};
        const auto name_hash = HashImportName(name);
        ResourceHandle handle;
        if (restored)
        {
            if (cursor >= slots.size() || slots[cursor].name_hash != name_hash || slots[cursor].handle.kind != kind)
                binding_failed = true;
            else
            {
                handle = slots[cursor].handle;
                binding_failed |= !(kind == ResourceKind::Buffer
                    ? graph.BindBuffer(handle, external, access) : graph.BindTexture(handle, external, access));
            }
            ++cursor;
        }
        else
            handle = kind == ResourceKind::Buffer
                ? graph.ImportBuffer(external, access, name) : graph.ImportTexture(external, access, name);
        imported.emplace(&resource, handle);
        if (!restored) slots.push_back({name_hash, handle});
        return handle;
    }
    BufferHandle Buffer(AllocationResource &resource, Access initial, std::string_view name)
    {
        return Import(resource, initial, name, ResourceKind::Buffer);
    }
    TextureHandle Texture(AllocationResource &resource, Access initial, std::string_view name)
    {
        return Import(resource, initial, name, ResourceKind::Texture);
    }
    [[nodiscard]] bool Matched() const noexcept
    {
        return !binding_failed && (!restored || cursor == slots.size());
    }
};

enum class MaterialSampling { Surface, Opacity };

struct MaterialSamplingReads
{
    std::span<const TextureStreamingGraphBinding *const> material_textures, terrain_textures;
    ResourceVersion terrain_mips, terrain_sections, texture_metadata;
    ResourceVersion entity_surface_noise, entity_surface_gradient, entity_surface_stbn;
    ResourceVersion *feedback_requests{};
};

void DeclareMaterialSampling(PassBuilder &pass, const MaterialSamplingReads &reads, bool feedback_writer,
    MaterialSampling domain = MaterialSampling::Surface, Access sampling = Access::AllShaderRead)
{
    const bool opacity_only = domain == MaterialSampling::Opacity;
    for (const auto *binding : reads.material_textures)
        if (!opacity_only || binding->opacity_sampling) pass.Read(binding->sampled, sampling);
    if (!opacity_only)
    {
        for (const auto *binding : reads.terrain_textures) pass.Read(binding->sampled, sampling);
        if (reads.terrain_mips.resource) pass.Read(reads.terrain_mips, sampling);
    }
    if (reads.terrain_sections.resource) pass.Read(reads.terrain_sections, sampling);
    pass.Read(reads.texture_metadata, sampling);
    if (!opacity_only && reads.entity_surface_noise.resource)
    {
        pass.Read(reads.entity_surface_noise, sampling);
        pass.Read(reads.entity_surface_gradient, sampling);
        pass.Read(reads.entity_surface_stbn, sampling);
    }
    if (feedback_writer && reads.feedback_requests)
        RendererTextureFeedback::DeclareSampling(pass, *reads.feedback_requests);
}

struct GeometryPageGraph
{
    const GeometryPageGpu *page{};
    ResourceVersion version{};
};

void DeclareGeometryPageReads(PassBuilder &pass, std::span<const GeometryPageGraph> pages, bool skin_only = false)
{
    for (const auto &entry : pages)
    {
        if (skin_only)
        {
            const auto range = GeometryPageRangeOf(entry.page->page_slot);
            if (range == GeometryPageRange::Archer || range == GeometryPageRange::Monster ||
                range == GeometryPageRange::MonsterReduced)
                pass.Read(entry.version, Access::ComputeRead);
            continue;
        }
        pass.Read(entry.version, Access::VertexShaderRead);
    }
}

struct SurfaceVersionRefs
{
    ResourceVersion &visibility_ids, &visibility_face, &visibility_counts;
    ResourceVersion &base, &normal, &metadata, &material, &motion, &surface_history, &depth;
    std::span<ResourceVersion> sidecars;
};

void CaptureSurfaceVersions(const SurfaceVersionRefs &surface, SurfacePassGraphLayout &layout)
{
    layout.versions = {surface.visibility_ids, surface.visibility_face, surface.visibility_counts, surface.base,
        surface.normal, surface.metadata, surface.material, surface.motion, surface.surface_history, surface.depth};
    layout.sidecar_count = static_cast<std::uint32_t>(surface.sidecars.size());
    std::ranges::copy(surface.sidecars, layout.sidecars.begin());
}

bool RestoreSurfaceVersions(const SurfacePassGraphLayout &layout, const SurfaceVersionRefs &surface)
{
    if (layout.sidecar_count != surface.sidecars.size()) return false;
    surface.visibility_ids = layout.versions[0];
    surface.visibility_face = layout.versions[1];
    surface.visibility_counts = layout.versions[2];
    surface.base = layout.versions[3];
    surface.normal = layout.versions[4];
    surface.metadata = layout.versions[5];
    surface.material = layout.versions[6];
    surface.motion = layout.versions[7];
    surface.surface_history = layout.versions[8];
    surface.depth = layout.versions[9];
    std::ranges::copy_n(layout.sidecars.begin(), surface.sidecars.size(), surface.sidecars.begin());
    return true;
}

void DeclareSurfacePlaneWrites(PassBuilder &pass, const SurfaceVersionRefs &surface, Access access,
    bool read_previous)
{
    const auto write = [&](ResourceVersion &version) {
        version = read_previous ? pass.ReadWrite(version, access) : pass.Write(version, access);
    };
    for (auto *version : {&surface.base, &surface.normal, &surface.metadata, &surface.material, &surface.motion,
            &surface.surface_history})
        write(*version);
    for (auto &sidecar : surface.sidecars) write(sidecar);
}

void DeclareGBufferTargetWrites(PassBuilder &pass, const SurfaceVersionRefs &surface, bool visibility, bool retest)
{
    if (visibility)
    {
        surface.visibility_ids = pass.ReadWrite(surface.visibility_ids, Access::RenderTarget);
        surface.visibility_face = pass.ReadWrite(surface.visibility_face, Access::RenderTarget);
    }
    else
        DeclareSurfacePlaneWrites(pass, surface, Access::RenderTarget, retest);
    surface.depth = retest ? pass.ReadWrite(surface.depth, Access::DepthWrite)
        : pass.Write(surface.depth, Access::DepthWrite);
}

struct CascadedShadowSceneReads
{
    ResourceVersion geometry_records, material_parameters, hero_bindings, dynamic_instances, skin_cache,
        contact_map, static_instances, static_refs, static_visible_refs, static_draw_args,
        dynamic_visible_refs, dynamic_draw_args;
    bool skinned_instances{}, static_instances_buffer{}, static_refs_buffer{};
};

void DeclareCascadedShadowSceneReads(PassBuilder &pass, const CascadedShadowSceneReads &reads)
{
    pass.Read(reads.geometry_records, Access::ShaderRead);
    pass.Read(reads.material_parameters, Access::ShaderRead);
    pass.Read(reads.hero_bindings, Access::ShaderRead);
    pass.Read(reads.dynamic_instances, Access::ShaderRead);
    if (reads.skinned_instances) pass.Read(reads.skin_cache, Access::ShaderRead);
    pass.Read(reads.contact_map, Access::ShaderRead);
    if (reads.static_instances_buffer) pass.Read(reads.static_instances, Access::ShaderRead);
    if (reads.static_refs_buffer) pass.Read(reads.static_refs, Access::ShaderRead);
    pass.Read(reads.static_visible_refs, Access::ShaderRead);
    pass.Read(reads.static_draw_args, Access::IndirectArgs);
    pass.Read(reads.dynamic_visible_refs, Access::ShaderRead);
    pass.Read(reads.dynamic_draw_args, Access::IndirectArgs);
}

using GeometryPasses = std::array<std::array<std::uint32_t, 4>, kGpuVisibilityBucketCount>;

struct ShadowBinding
{
    const GeometryPageGpu *page{};
    ID3D12PipelineState *pipeline{};
    UINT material{};
    bool immutable{};
    std::uint32_t source_material{UINT32_MAX};
};

void NoteShadowMaterial(ShadowBinding &binding, bool environment, UINT ordinal)
{
    constexpr auto kNoShadowMaterial = UINT32_MAX;
    constexpr auto kAmbiguousShadowMaterial = UINT32_MAX - 1u;
    auto &source_material = binding.source_material;
    if (!environment) source_material = kAmbiguousShadowMaterial;
    else if (source_material == kNoShadowMaterial) source_material = ordinal;
    else if (source_material != ordinal) source_material = kAmbiguousShadowMaterial;
}

using EnvironmentSurfaceBounds = std::array<std::array<float, 6>, kEnvironmentMaterialNames.size()>;

// Union of the three LOD boxes of each environment family.
EnvironmentSurfaceBounds MergeEnvironmentSurfaceBounds(std::span<const EnvironmentMeshGpu> meshes)
{
    EnvironmentSurfaceBounds merged;
    for (std::size_t ordinal = 0; ordinal < merged.size(); ++ordinal)
    {
        auto &box = merged[ordinal];
        const auto &first = meshes[ordinal * 3].metadata.bounds;
        for (unsigned axis = 0; axis < 3; ++axis)
        { box[axis] = first.minimum[axis]; box[axis + 3] = first.maximum[axis]; }
        for (unsigned lod = 1; lod < 3; ++lod)
        {
            const auto &bounds = meshes[ordinal * 3 + lod].metadata.bounds;
            for (unsigned axis = 0; axis < 3; ++axis)
            { box[axis] = std::min(box[axis], bounds.minimum[axis]); box[axis + 3] = std::max(box[axis + 3], bounds.maximum[axis]); }
        }
    }
    return merged;
}

bool HasTranslucentSurface(std::span<const GeometryMaterialDomains, kGpuVisibilityBucketCount> domains,
    const RenderInstance &source)
{
    if (render_data::IsEnvironmentMesh(source.mesh))
        return domains[render_data::EnvironmentGeometryOrdinal(source.mesh, source.environment_variant) *
            render_data::kEnvironmentGeometryLodCount].translucent;
    if (source.mesh == RenderMesh::Archer)
        return domains[kArcherVisibilityBucket].translucent;
    if (IsMonsterMesh(source.mesh))
        return domains[kMonsterVisibilityBucketBegin +
            static_cast<std::size_t>(source.mesh) - static_cast<std::size_t>(RenderMesh::MonsterMelee)].translucent;
    // This existing forward-only draw has no material-table geometry bucket.
    return source.mesh == RenderMesh::EnemyProjectile;
}

struct ShadowSurfaceInputs
{
    const EnvironmentSurfaceBounds &environment_bounds;
    std::span<const GeometryMaterialDomains, kGpuVisibilityBucketCount> material_domains;
    const ArcherPalettes &archer_palettes;
    std::span<const PreparedArcherPalette> prepared_archer_palettes;
    const render_data::GeometryBounds &archer_bounds;
    std::uint32_t archer_bone_count{};
    std::span<const MonsterAsset, 6> monster_assets;
    const DynamicSkinRows &dynamic_skin;
    std::span<const std::uint16_t> ordered_monster_lods;
    const render_data::GeometryBounds &projectile_bounds;
    const render_data::GeometryBounds &procedural_bounds;
    float wind_radius{};
};

// Camera shadow queries originate at raster surfaces, independently of
// shadow-caster eligibility.
Result AppendShadowSurface(const ShadowSurfaceInputs &inputs, const RenderInstance &source, const GpuInstance *draw,
    std::size_t dynamic_index, std::vector<ShadowSurfaceReceiver> &destination,
    std::vector<VirtualShadowReceiver> &forward_receivers, const render_data::GeometryBounds *proxy_bounds = nullptr)
{
    const bool environment=render_data::IsEnvironmentMesh(source.mesh);
    const auto scale=draw?draw->scale:DirectX::XMFLOAT4{source.scale.x,source.scale.y,source.scale.z,1};
    const auto center=draw?draw->position:DirectX::XMFLOAT4{source.position.x,
        source.position.y+(environment?0.0f:source.scale.y*0.5f),source.position.z,0};
    const double yaw=draw?draw->yaw:source.yaw;
    if(!std::isfinite(center.x)||!std::isfinite(center.y)||!std::isfinite(center.z)||
       !std::isfinite(scale.x)||!std::isfinite(scale.y)||!std::isfinite(scale.z)||!std::isfinite(yaw))
        return Result::Failure(ErrorCode::InvalidState,"hs_renderer_d3d12","Camera shadow receiver transform is nonfinite.");
    std::array<double,3> lo{INFINITY,INFINITY,INFINITY},hi{-INFINITY,-INFINITY,-INFINITY};
    const auto merge_local=[&](const auto &bounds) {
        for(unsigned axis=0;axis<3;++axis)
        { lo[axis]=std::min(lo[axis],double(bounds.minimum[axis]));hi[axis]=std::max(hi[axis],double(bounds.maximum[axis])); }
    };
    if(proxy_bounds) merge_local(*proxy_bounds); // HLOD pages contain baked world-space vertices.
    else if(environment)
    {
        const auto &box=inputs.environment_bounds[render_data::EnvironmentGeometryOrdinal(source.mesh, source.environment_variant)];
        for(unsigned axis=0;axis<3;++axis) { lo[axis]=box[axis];hi[axis]=box[axis+3]; }
    }
    else if(source.mesh==RenderMesh::Archer)
    {
        // The exact prepared palette is the SkinCache input. Every
        // nonnegative weighted matrix result is inside this bone/AABB
        // envelope; the source codec admits weight sums 1 +/- .001.
        const auto &slots=inputs.archer_palettes.slots;
        if(dynamic_index>=slots.size()||slots[dynamic_index]==UINT32_MAX)
        return Result::Success();
        const auto &bounds=inputs.archer_bounds;
        const auto &palette=inputs.prepared_archer_palettes[inputs.archer_palettes.sources[slots[dynamic_index]]].bones;
        lo={0,0,0};hi={0,0,0};std::array<double,3> magnitude{};
        double source_l1{};
        for(unsigned column=0;column<3;++column)
            source_l1+=std::max(std::abs(double(bounds.minimum[column])),std::abs(double(bounds.maximum[column])));
        for(unsigned bone=0;bone<inputs.archer_bone_count;++bone)
        {
            const auto &matrix=palette[bone];
            for(unsigned axis=0;axis<3;++axis)
            {
                double minimum{},maximum{},absolute{};
                for(unsigned column=0;column<3;++column)
                {
                    const double coefficient=matrix.m[axis][column];
                    const double a=coefficient*bounds.minimum[column],b=coefficient*bounds.maximum[column];
                    minimum+=std::min(a,b);
                    maximum+=std::max(a,b);
                    absolute+=std::max(std::abs(a),std::abs(b));
                }
                const double translation=matrix.m[axis][3];
                lo[axis]=std::min(lo[axis],minimum+translation);
                hi[axis]=std::max(hi[axis],maximum+translation);
                magnitude[axis]=std::max(magnitude[axis],absolute+std::abs(translation));
            }
        }
        constexpr double gamma64=(64*0x1p-24)/(1-64*0x1p-24);
        for(unsigned axis=0;axis<3;++axis)
        {
            const double pad=gamma64*magnitude[axis]*1.0011+64*double(FLT_MIN)*(1+source_l1);
            lo[axis]=lo[axis]*1.0011-pad;hi[axis]=hi[axis]*1.0011+pad;
        }
    }
    else if(IsMonsterMesh(source.mesh))
    {
        const auto &asset=inputs.monster_assets[static_cast<UINT>(source.mesh)-static_cast<UINT>(RenderMesh::MonsterMelee)];
        const auto &skin=inputs.dynamic_skin;
        if(!(asset.deformation_flags&render_data::kMonsterBoundsPositionEnclosure)||
           dynamic_index>=skin.pose_times.size())
        return Result::Success();
        const auto clip=std::min((skin.pose_flags[dynamic_index]>>kInstanceMeshVariantShift)&0xfu,4u);
        const auto meta=asset.clip_meta[clip];
        if(!meta.y) return Result::Success();
        if(!std::isfinite(skin.pose_times[dynamic_index]))
            return Result::Failure(ErrorCode::InvalidState,"hs_renderer_d3d12","Camera skin receiver time is nonfinite.");
        const float frame_position=std::clamp(skin.pose_times[dynamic_index],0.0f,1.0f)*float(meta.y-1u);
        const auto frame0=std::min(static_cast<UINT>(std::floor(frame_position)),meta.y-1u);
        const auto selected_lod=dynamic_index<inputs.ordered_monster_lods.size()?inputs.ordered_monster_lods[dynamic_index]:0u;
        const auto *found=asset.IntervalBound(selected_lod,
            static_cast<CharacterAnimationClip>(clip),frame0);
        if(!found) return Result::Success();
        for(unsigned axis=0;axis<3;++axis) { lo[axis]=found->minimum[axis];hi[axis]=found->maximum[axis]; }
    }
    else
    {
        merge_local(source.mesh==RenderMesh::EnemyProjectile?inputs.projectile_bounds:inputs.procedural_bounds);
        if(source.mesh==RenderMesh::Area||source.mesh==RenderMesh::Ground) { lo[1]*=.1;hi[1]*=.1; }
        else if(source.mesh==RenderMesh::DirtPatch) { lo[1]*=.035;hi[1]*=.035; }
        else if(source.mesh==RenderMesh::PlayerProjectile) { lo[1]*=.55;hi[1]*=.55; }
        else if(source.mesh==RenderMesh::Pickup)
        {
            const double extent=std::max(std::abs(lo[0]),std::abs(hi[0]))+std::max(std::abs(lo[1]),std::abs(hi[1]));
            lo[0]=lo[1]=-extent;hi[0]=hi[1]=extent;
        }
        // Other placeholder operations only shrink the source box.
    }
    const double wind=render_data::HasEnvironmentWind(source.mesh,source.environment_variant)?inputs.wind_radius:0;
    const auto receiver=TransformShadowSurfaceBounds(lo,hi,{scale.x,scale.y,scale.z},
        {center.x,center.y,center.z},yaw,wind);
    if(!receiver)
        return Result::Failure(ErrorCode::InvalidState,"hs_renderer_d3d12","Camera shadow receiver bounds are unbounded.");
    destination.push_back(*receiver);
    // Translucent surfaces do not appear in opaque-depth page feedback.
    if (HasTranslucentSurface(inputs.material_domains, source))
        forward_receivers.push_back({
            {receiver->minimum.x, receiver->minimum.y, receiver->minimum.z, 0},
            {receiver->maximum.x, receiver->maximum.y, receiver->maximum.z, 1}});
    return Result::Success();
}

struct StaticShadowSurfaceInputs
{
    const ShadowSurfaceInputs &surfaces;
    std::span<const RenderInstance> instances;
    std::span<const GpuStaticDrawRef> leaf_refs;
    std::span<const RenderInstance> hlod_instances;
    // Present with HLOD instances; indexed like them.
    const std::vector<render_data::SceneHlodProxy> *hlod_proxies{};
};

// Retains all static draw bounds once in the immutable batch, including
// shadow-off surfaces and HLOD proxies.
Result CollectStaticShadowSurfaces(const StaticShadowSurfaceInputs &inputs, StaticShadowCasterBatch &batch)
{
    batch.surface_receivers.clear();
    batch.receivers.clear();
    batch.surface_aggregate.reset();
    for (const auto &reference : inputs.leaf_refs)
        if (auto added = AppendShadowSurface(inputs.surfaces, inputs.instances[reference.instance_index], nullptr,
                SIZE_MAX, batch.surface_receivers, batch.receivers); !added) return added;
    for (std::size_t index = 0; index < inputs.hlod_instances.size(); ++index)
        if (auto added = AppendShadowSurface(inputs.surfaces, inputs.hlod_instances[index], nullptr, SIZE_MAX,
                batch.surface_receivers, batch.receivers, &inputs.hlod_proxies->at(index).bounds); !added)
            return added;
    for (const auto &surface : batch.surface_receivers)
    {
        auto &aggregate = batch.surface_aggregate;
        if (!aggregate) aggregate = surface;
        else
        {
            aggregate->minimum.x = std::min(aggregate->minimum.x, surface.minimum.x);
            aggregate->minimum.y = std::min(aggregate->minimum.y, surface.minimum.y);
            aggregate->minimum.z = std::min(aggregate->minimum.z, surface.minimum.z);
            aggregate->maximum.x = std::max(aggregate->maximum.x, surface.maximum.x);
            aggregate->maximum.y = std::max(aggregate->maximum.y, surface.maximum.y);
            aggregate->maximum.z = std::max(aggregate->maximum.z, surface.maximum.z);
        }
    }
    return Result::Success();
}

struct StaticShadowSignatureInputs
{
    std::shared_ptr<const StaticRenderScene> scene;
    std::uint32_t generation{};
    std::shared_ptr<const render_data::AdmittedSceneHlod> receiver_hlod_scene;
    float density{}, wind_radius{};
    bool mesh_shader{};
    std::span<const std::pair<std::size_t, std::size_t>> environment_ranges;
    std::pair<std::size_t, std::size_t> ground_range{};
    std::span<const GeometryPageGpu *const, kGpuVisibilityBucketCount> pages;
    const GeometryPasses &static_passes;
    std::uint32_t ground_pass{};
    const GeometryPageGpu &procedural;
    const EnvironmentSurfaceBounds &environment_bounds;
};

StaticShadowCasterBatch MakeStaticShadowSignature(const StaticShadowSignatureInputs &inputs)
{
    StaticShadowCasterBatch signature;
    signature.source=inputs.scene; signature.generation=inputs.generation;
    signature.receiver_hlod_scene=inputs.receiver_hlod_scene;
    signature.density=inputs.density; signature.wind_radius=inputs.wind_radius;
    signature.mesh_shader=inputs.mesh_shader;
    for(std::size_t ordinal=0;ordinal<kEnvironmentMaterialNames.size();++ordinal)
    {
        const auto bucket=render_data::EnvironmentShadowPage(static_cast<UINT>(ordinal));
        if (inputs.environment_ranges[bucket].second == 0) continue;
        const auto *page=inputs.pages[bucket];
        signature.geometry[ordinal]=page ? (std::uint64_t(page->generation)<<32)|page->page_slot : 0;
        signature.passes[ordinal]=inputs.static_passes[bucket][1];
        if (page) signature.caster_spheres[ordinal]=page->metadata.bounds.sphere;
        signature.receiver_bounds[ordinal]=inputs.environment_bounds[ordinal];
    }
    if (inputs.ground_range.second != 0)
    {
        signature.geometry.back()=(std::uint64_t(inputs.procedural.generation)<<32)|inputs.procedural.page_slot;
        signature.passes.back()=inputs.ground_pass;
        const auto &bounds=inputs.procedural.metadata.bounds;
        signature.caster_spheres.back()=bounds.sphere;
        for(unsigned axis=0;axis<3;++axis)
        { signature.receiver_bounds.back()[axis]=bounds.minimum[axis]; signature.receiver_bounds.back()[axis+3]=bounds.maximum[axis]; }
    }
    return signature;
}

struct ShadowGroupTemplate
{
    ID3D12PipelineState *pipeline{};
    VirtualShadowFrontend frontend{};
};

struct ShadowCasterGeometryInputs
{
    std::span<const GeometryPageGpu *const, kGpuVisibilityBucketCount> pages;
    // One per visibility bucket, then the procedural page.
    std::span<const ShadowGroupTemplate, kGpuVisibilityBucketCount + 1> group_templates;
    const GeometryPasses &static_passes;
    const GeometryPasses &dynamic_passes;
    std::uint32_t ground_pass{}, dynamic_terrain_pass{}, procedural_pass{};
    const GeometryPageGpu &procedural;
    std::span<const std::uint32_t> material_parameter_bases;
};

struct ShadowCasterGeometry
{
    std::uint32_t bucket{};
    const GeometryPageGpu *page{};
    std::uint32_t pass{};
    UINT ordinal{};
    UINT material{};
    bool environment{}, terrain{};
};

ShadowCasterGeometry ResolveShadowCasterGeometry(const ShadowCasterGeometryInputs &inputs,
    const RenderInstance &source, bool immutable, std::uint32_t monster_lod)
{
    ShadowCasterGeometry geometry;
    geometry.environment = render_data::IsEnvironmentMesh(source.mesh);
    geometry.terrain = source.mesh == RenderMesh::Ground || source.mesh == RenderMesh::DirtPatch;
    const auto monster_family = static_cast<UINT>(source.mesh) - static_cast<UINT>(RenderMesh::MonsterMelee);
    geometry.bucket = geometry.environment ? render_data::EnvironmentShadowPage(static_cast<UINT>(
            render_data::EnvironmentGeometryOrdinal(source.mesh, source.environment_variant)))
        : source.mesh == RenderMesh::Archer ? kArcherVisibilityBucket
        : IsMonsterMesh(source.mesh) ? kMonsterVisibilityBucketBegin +
            (monster_lod == 0 ? monster_family : 6u + 2u * monster_family + monster_lod - 1u)
        : UINT32_MAX;
    geometry.page = geometry.bucket != UINT32_MAX ? inputs.pages[geometry.bucket] : &inputs.procedural;
    geometry.pass = geometry.bucket != UINT32_MAX
        ? (immutable ? inputs.static_passes[geometry.bucket][1] : inputs.dynamic_passes[geometry.bucket][1])
        : immutable ? inputs.ground_pass : geometry.terrain ? inputs.dynamic_terrain_pass : inputs.procedural_pass;
    geometry.ordinal = geometry.environment ? render_data::EnvironmentGeometryMaterialOrdinal(geometry.bucket / 3)
        : geometry.terrain ? kTerrainMaterialOrdinal : UINT32_MAX;
    geometry.material = geometry.ordinal < kAuthoredMaterialNames.size()
        ? (inputs.material_parameter_bases[geometry.ordinal] << 1) | 1u : kDefaultSceneDrawMaterial | 1u;
    return geometry;
}

struct ShadowGroupTable
{
    std::vector<VirtualShadowDrawGroup> &groups;
    std::vector<ShadowBinding> &bindings;
    // Dynamic, then immutable group per binding selector.
    std::array<std::array<UINT, kGpuVisibilityBucketCount + 2>, 2> indices;
};

std::uint32_t ResolveShadowGroup(ShadowGroupTable &table, const ShadowCasterGeometryInputs &inputs,
    const ShadowCasterGeometry &geometry, bool immutable)
{
    const auto binding_key = (std::uint64_t(geometry.material) << 32) | (immutable ? 0x80000000u : 0u) |
        geometry.page->page_slot;
    const auto binding_slot = ShadowCasterGroupSelector(geometry.bucket, kGpuVisibilityBucketCount, geometry.terrain);
    return ResolveShadowCasterGroup(table.indices[immutable ? 1u : 0u][binding_slot], table.groups, binding_key, [&] {
        // The pipeline belongs to the draw group, not each static instance.
        const auto &group = inputs.group_templates[geometry.bucket != UINT32_MAX ? geometry.bucket : kGpuVisibilityBucketCount];
        table.groups.push_back({binding_key, group.frontend, geometry.page->index_count, 0, 0,
            geometry.page->meshlet_count});
        table.bindings.push_back({geometry.page, group.pipeline, geometry.material, immutable});
    });
}

DirectX::XMFLOAT4 StaticCasterSphere(const GeometryPageGpu &page, const RenderInstance &source, bool environment)
{
    const auto &sphere = page.metadata.bounds.sphere;
    const float sx = sphere[0] * source.scale.x, sy = sphere[1] * source.scale.y, sz = sphere[2] * source.scale.z;
    const float sine = std::sin(source.yaw), cosine = std::cos(source.yaw);
    const float radius = sphere[3] * std::max({std::abs(source.scale.x), std::abs(source.scale.y), std::abs(source.scale.z)});
    return {source.position.x + cosine * sx + sine * sz,
        source.position.y + (environment ? 0.0f : source.scale.y * 0.5f) + sy,
        source.position.z - sine * sx + cosine * sz, radius};
}

void InheritShadowCasterHistory(VirtualShadowCaster &caster, const VirtualShadowCaster &old)
{
    caster.previous_bounds = old.current_bounds;
    caster.previous_revisions = old.current_revisions;
    caster.previous_cut_revision = old.current_cut_revision;
    caster.previous_generation = old.instance_generation;
    caster.previous_present = true;
    caster.previous_immutable_source = old.immutable_source;
    caster.previous_skin = old.skin;
}

struct StaticShadowCasterInputs
{
    const ShadowCasterGeometryInputs &geometry;
    std::span<const RenderInstance> instances;
    std::span<const GpuStaticDrawRef> leaf_refs;
    std::span<const ShadowCasterKey> keys;
    // Null for a new session.
    const StaticShadowCasterBatch *previous{};
    float wind_radius{};
};

// Builds the immutable caster membership. Previous members without a current
// key come back as absent casters in key order.
Result CollectStaticShadowCasters(const StaticShadowCasterInputs &inputs, std::span<StaticDrawData::ShadowBase> bases,
    ShadowGroupTable &groups, StaticShadowCasterBatch &batch, std::vector<VirtualShadowCaster> &removed)
{
    std::unordered_map<ShadowCasterKey, std::size_t, ShadowCasterKeyHash> previous_indices, indices;
    indices.reserve(inputs.leaf_refs.size());
    if (inputs.previous)
        for (std::size_t i = 0; i < inputs.previous->keys.size(); ++i) previous_indices.emplace(inputs.previous->keys[i], i);
    for (std::size_t index = 0; index < inputs.leaf_refs.size(); ++index)
    {
        const auto &reference = inputs.leaf_refs[index];
        const auto &source = inputs.instances[reference.instance_index];
        if (!render_data::IsShadowCasterMesh(source)) continue;
        const auto geometry = ResolveShadowCasterGeometry(inputs.geometry, source, true, 0);
        if (!geometry.page || geometry.pass == 0) return Result::Failure(ErrorCode::InvalidState,
            "hs_renderer_d3d12", "Virtual caster has no complete geometry record.");
        const auto draw_group = ResolveShadowGroup(groups, inputs.geometry, geometry, true);
        const auto &key = inputs.keys[index];
        const VirtualShadowCaster *previous{};
        if (const auto found = previous_indices.find(key); found != previous_indices.end())
            previous = &inputs.previous->records[found->second];
        const auto cut_revision = (std::uint64_t(geometry.page->generation) << 32) | geometry.page->page_slot;
        VirtualShadowCaster caster;
        caster.skin = source.mesh == RenderMesh::Archer || IsMonsterMesh(source.mesh);
        caster.grass = source.mesh == RenderMesh::Grass;
        caster.wind = render_data::HasEnvironmentWind(source.mesh, source.environment_variant);
        auto &base = bases[index];
        if (!base.valid || base.geometry_revision != cut_revision)
            base = {StaticCasterSphere(*geometry.page, source, geometry.environment), cut_revision, true};
        caster.current_bounds = base.sphere;
        if (caster.wind) caster.current_bounds.w += inputs.wind_radius;
        caster.current_revisions = source.revisions;
        caster.current_cut_revision = cut_revision;
        caster.instance_index = reference.instance_index | 0x80000000u;
        caster.instance_generation = reference.instance_generation;
        caster.source_ref = static_cast<std::uint32_t>(index);
        caster.geometry_record = geometry.pass >> 2;
        caster.draw_group = draw_group;
        caster.immutable_source = true;
        if (!indices.emplace(key, batch.records.size()).second) continue;
        batch.keys.push_back(key);
        if (previous) InheritShadowCasterHistory(caster, *previous);
        NoteShadowMaterial(groups.bindings[draw_group], geometry.environment, geometry.ordinal);
        if (geometry.environment && !caster.grass) batch.opacity_materials[geometry.ordinal] = true;
        batch.records.push_back(caster);
    }
    if (!inputs.previous) return Result::Success();
    std::vector<std::size_t> removed_indices;
    for (std::size_t i = 0; i < inputs.previous->keys.size(); ++i)
        if (!indices.contains(inputs.previous->keys[i])) removed_indices.push_back(i);
    std::ranges::sort(removed_indices, {}, [&](std::size_t i) { return inputs.previous->keys[i]; });
    for (const auto i : removed_indices)
    {
        auto &caster = removed.emplace_back(inputs.previous->records[i]);
        AdvanceShadowCasterHistory(caster);
        caster.present = false;
    }
    return Result::Success();
}

struct StaticShadowRebindInputs
{
    const ShadowCasterGeometryInputs &geometry;
    std::span<const RenderInstance> instances;
    std::span<const GpuStaticDrawRef> refs;
    const StaticShadowCasterBatch &previous;
    float wind_radius{};
};

// Rebinds the retained membership to current geometry and pipelines.
Result RebindStaticShadowCasters(const StaticShadowRebindInputs &inputs, std::span<StaticDrawData::ShadowBase> bases,
    ShadowGroupTable &groups, StaticShadowCasterBatch &batch)
{
    for (auto &caster : batch.records)
    {
        const auto &source = inputs.instances[inputs.refs[caster.source_ref].instance_index];
        const auto geometry = ResolveShadowCasterGeometry(inputs.geometry, source, true, 0);
        if (!geometry.page || geometry.pass == 0)
            return Result::Failure(ErrorCode::InvalidState, "hs_renderer_d3d12",
                "Virtual caster has no complete geometry record.");
        const auto cut_revision = (std::uint64_t(geometry.page->generation) << 32) | geometry.page->page_slot;
        const auto shape = geometry.environment ? geometry.bucket / 3 : StaticShadowCasterBatch::kGeometryCount - 1;
        auto &base = bases[caster.source_ref];
        if (!base.valid || base.geometry_revision != cut_revision ||
            inputs.previous.caster_spheres[shape] != batch.caster_spheres[shape])
            base = {StaticCasterSphere(*geometry.page, source, geometry.environment), cut_revision, true};
        caster.current_bounds = base.sphere;
        if (caster.wind) caster.current_bounds.w += inputs.wind_radius;
        caster.current_cut_revision = cut_revision;
        caster.draw_group = ResolveShadowGroup(groups, inputs.geometry, geometry, true);
        NoteShadowMaterial(groups.bindings[caster.draw_group], geometry.environment, geometry.ordinal);
        caster.geometry_record = geometry.pass >> 2;
        caster.current_revisions.material = source.revisions.material;
    }
    return Result::Success();
}

struct DynamicShadowCasterInputs
{
    const ShadowCasterGeometryInputs &geometry;
    const ShadowSurfaceInputs &surfaces;
    std::span<const RenderInstance> instances;
    std::span<const GpuStaticDrawRef> refs;
    std::span<const GpuInstance> scene_instances;
    const PersistentGpuSceneSlots &scene_slots;
    const ShadowCasterMap &previous;
    std::uint64_t preparation_epoch{};
    bool new_session{};
};

struct DynamicShadowCasterOutputs
{
    ShadowCasterMap &current;
    std::vector<VirtualShadowCaster> &casters;
    std::vector<ShadowSurfaceReceiver> &surface_receivers;
    std::vector<VirtualShadowReceiver> &receivers;
    std::bitset<kAuthoredMaterialNames.size()> &opacity_materials;
};

// Previous casters without a current key come back as absent casters in key order.
Result CollectDynamicShadowCasters(const DynamicShadowCasterInputs &inputs, ShadowGroupTable &groups,
    const DynamicShadowCasterOutputs &outputs)
{
    std::size_t matched_previous{}, prepared{};
    const auto &skin = inputs.surfaces.dynamic_skin;
    const auto monster_lods = inputs.surfaces.ordered_monster_lods;
    for (std::size_t index = 0; index < inputs.refs.size(); ++index)
    {
        if (skin.cooked_bounds[index] && !skin.needed[index])
            continue;
        const auto &source = inputs.instances[index];
        const auto &reference = inputs.refs[index];
        const auto &instance = inputs.scene_instances[reference.instance_index];
        const auto surface_begin = outputs.surface_receivers.size();
        if (auto added = AppendShadowSurface(inputs.surfaces, source, &instance, index,
                outputs.surface_receivers, outputs.receivers); !added) return added;
        if (!render_data::IsShadowCasterMesh(source)) continue;
        const bool hero = source.mesh == RenderMesh::Archer || IsMonsterMesh(source.mesh);
        if (IsMonsterMesh(source.mesh) && (index >= monster_lods.size() || monster_lods[index] >= 3u))
            return Result::Failure(ErrorCode::InvalidState, "hs_renderer_d3d12",
                "Monster shadow reference has no valid selected LOD.");
        const auto geometry = ResolveShadowCasterGeometry(inputs.geometry, source, false,
            IsMonsterMesh(source.mesh) ? monster_lods[index] : 0u);
        if (!geometry.page || geometry.pass == 0) return Result::Failure(ErrorCode::InvalidState,
            "hs_renderer_d3d12", "Virtual caster has no complete geometry record.");
        const auto draw_group = ResolveShadowGroup(groups, inputs.geometry, geometry, false);
        const ShadowCasterKey key{false, source.stable_id, source.stable_id == 0 ? reference.instance_index + 1u : 0u};
        const auto found = inputs.previous.find(key);
        const auto cut_revision = (std::uint64_t(geometry.page->generation) << 32) | geometry.page->page_slot;
        VirtualShadowCaster caster;
        caster.skin = hero;
        caster.grass = source.mesh == RenderMesh::Grass;
        caster.wind = render_data::HasEnvironmentWind(source.mesh, source.environment_variant);
        if (hero && outputs.surface_receivers.size() > surface_begin)
        {
            const auto sphere = ShadowSurfaceCasterSphere(outputs.surface_receivers.back(), caster.packed_half_extents);
            if (!sphere)
                return Result::Failure(ErrorCode::InvalidState,"hs_renderer_d3d12","Qualified skin shadow radius is unbounded.");
            caster.current_bounds = {sphere->x, sphere->y, sphere->z, sphere->w};
        }
        else
        {
            const auto &sphere = geometry.page->metadata.bounds.sphere;
            const float sx = sphere[0] * source.scale.x, sy = sphere[1] * source.scale.y, sz = sphere[2] * source.scale.z;
            const auto center = instance.position;
            const float radius = sphere[3] * std::max({std::abs(source.scale.x), std::abs(source.scale.y), std::abs(source.scale.z)});
            if (hero)
                caster.current_bounds = {center.x, center.y, center.z, std::max(center.w, std::sqrt(sx*sx + sy*sy + sz*sz) + radius)};
            else
            {
                const float sine = std::sin(instance.yaw), cosine = std::cos(instance.yaw);
                caster.current_bounds = {center.x + cosine * sx + sine * sz, center.y + sy,
                    center.z - sine * sx + cosine * sz, radius};
            }
        }
        if (caster.wind) caster.current_bounds.w += inputs.surfaces.wind_radius;
        caster.current_revisions = inputs.scene_slots.Revisions(reference.instance_index);
        caster.current_cut_revision = cut_revision;
        caster.instance_index = reference.instance_index;
        caster.instance_generation = reference.instance_generation;
        caster.source_ref = static_cast<std::uint32_t>(index);
        caster.geometry_record = geometry.pass >> 2;
        caster.draw_group = draw_group;
        caster.immutable_source = false;
        auto &current = outputs.current.try_emplace(key).first->second;
        if (!MarkShadowCasterPrepared(current.prepared_epoch, inputs.preparation_epoch)) continue;
        ++prepared;
        if (!inputs.new_session && found != inputs.previous.end())
        {
            ++matched_previous;
            InheritShadowCasterHistory(caster, found->second.caster);
        }
        NoteShadowMaterial(groups.bindings[draw_group], geometry.environment, geometry.ordinal);
        if (geometry.environment && !caster.grass) outputs.opacity_materials[geometry.ordinal] = true;
        current.caster = caster;
        outputs.casters.push_back(caster);
    }
    PruneShadowCasterStorage(outputs.current, inputs.preparation_epoch, prepared);
    assert(outputs.current.size() == prepared);
    // Unique current keys matching every previous key prove that no caster was removed.
    if (inputs.new_session || matched_previous == inputs.previous.size()) return Result::Success();
    std::vector<const ShadowCasterMap::value_type *> removed;
    for (const auto &entry : inputs.previous)
        if (!outputs.current.contains(entry.first)) removed.push_back(&entry);
    // Keep the former ordered-map order when removed casters invalidate cached pages.
    std::ranges::sort(removed, {}, [](const auto *entry) { return entry->first; });
    for (const auto *entry : removed)
    {
        auto &caster = outputs.casters.emplace_back(entry->second.caster);
        AdvanceShadowCasterHistory(caster);
        caster.present = false;
    }
    return Result::Success();
}
}

Result D3D12Renderer::Render(const RenderPackage &input, RendererFrameResult &result)
{
    return RenderFrame(input, result, nullptr);
}

#if defined(HS_DEVELOPMENT_TOOLS)
Result D3D12Renderer::Render(const RenderPackage &input, RendererFrameResult &result, RendererFrameCapture &capture)
{
    return RenderFrame(input, result, &capture);
}
#endif

Result D3D12Renderer::RenderFrame(const RenderPackage &source_input, RendererFrameResult &frame_result,
    RendererFrameCapture *capture)
{
    // Rejected preflight keeps the last frame evidence, with no new submission receipt.
    frame_result.render_history_committed = false;
    frame_result.vfx_world_step_submitted = false;
    frame_result.vfx_world_tick = {};
    frame_result.vfx_world_session_id = 0;
    frame_result.vfx_world_batch_sequence = 0;
    frame_result.presented_ui_packet_generation = 0;
#if defined(HS_DEVELOPMENT_TOOLS)
    const bool capture_cpu = impl_->config.capture_timing_stream;
    const auto wrapper_start = capture_cpu ? std::chrono::steady_clock::now()
                                          : std::chrono::steady_clock::time_point{};
#endif
    if (!impl_->initialized || impl_->frame_submission_faulted)
        return Result::Failure(ErrorCode::InvalidState, "hs_render_view", "Renderer is not available for frame submission.");
    auto main_view = MainViewInput(source_input.camera);
    main_view.camera_cut = source_input.camera_cut;
    const std::span<const RenderViewSample> views(&main_view.Sample(), 1);
    if (impl_->sdk_presentation.LatencyOwner() != SdkLatencyOwner::None &&
        impl_->native_input_phase != NativeInputPhase::SimulationCompleted)
        return FrameViewFailure("Native latency rendering requires acknowledged input sampling and simulation.");
    if (impl_->streamline_session && impl_->streamline_session->Initialized() && impl_->render_package_id >= UINT32_MAX)
        return FrameViewFailure("Native rendered-package identity is exhausted; reinitialize the renderer.");
    CanonicalFrame canonical{source_input, views};
    auto &input = canonical.input;
    const auto package_time = input.display_sample.time;
    const auto alpha = input.display_sample.interpolation;
    if (!(alpha >= 0.0f && alpha <= 1.0f) || (alpha < 1.0f && !input.snapshots.has_previous))
        return FrameViewFailure("Display interpolation requires a finite fraction and a previous snapshot.");
    const bool interpolating = alpha < 1.0f;
    if (interpolating)
    {
        const auto &previous = input.snapshots.previous.header;
        const auto &current = input.snapshots.current.header;
        if (previous.session_id != current.session_id ||
            previous.clock.epoch != current.clock.epoch || previous.tick >= current.tick ||
            current.tick - previous.tick != 1 || previous.simulation_time >= current.simulation_time)
            return FrameViewFailure("Display interpolation requires adjacent samples from the same session and clock.");
    }
    auto &sample_header = input.snapshots.current.header;
    const auto current_time = sample_header.simulation_time;
    auto display_time = current_time;
    if (interpolating)
    {
        const auto previous_time = input.snapshots.previous.header.simulation_time;
        display_time = previous_time + std::chrono::nanoseconds(static_cast<std::int64_t>(
            static_cast<double>((current_time - previous_time).count()) * alpha));
    }
    const auto previous_count = interpolating
        ? input.snapshots.previous.instances.size() : 0;
    if (input.snapshots.current.instances.size() > UINT32_MAX ||
        previous_count > UINT32_MAX - input.snapshots.current.instances.size())
        return FrameViewFailure("Display sample exceeds native instance addressing.");
    impl_->render_scene_sample.Prepare(input.snapshots, alpha,
        [&](const RenderInstance &instance, CharacterAnimationClip clip) {
            const auto index = static_cast<std::size_t>(clip);
            if (instance.mesh == RenderMesh::Archer)
                return index < impl_->archer_clips.size() && impl_->archer_clips[index].looping != 0;
            if (instance.mesh >= RenderMesh::MonsterMelee && instance.mesh <= RenderMesh::BossFinal)
            {
                const auto &asset = impl_->monster_assets[static_cast<std::size_t>(instance.mesh) -
                    static_cast<std::size_t>(RenderMesh::MonsterMelee)];
                return index < asset.clip_meta.size() && asset.clip_meta[index].z != 0;
            }
            return false;
        });
    canonical.interpolation = alpha;
    input.snapshots.current = impl_->render_scene_sample.View(input.snapshots.current);
    sample_header.simulation_time = display_time;
    impl_->prepared_archer_palettes.clear();
    if (auto r = impl_->PrepareFramePayload(input, canonical.hero_volumes); !r) return r;
    const auto main_entry = impl_->owned_views.find(kMainRenderViewId.value);
    if (main_entry == impl_->owned_views.end() || !main_entry->second->ready)
        return FrameViewFailure("Main render view has no initialized GPU owner.");
    auto &owner = *main_entry->second;
    impl_->active_render_package_id = impl_->render_package_id + 1;
    canonical.advance_native_world = input.vfx.world_batch.sequence != 0;
    canonical.native_display_tick = static_cast<double>(input.snapshots.current.header.tick);
    if (interpolating)
        canonical.native_display_tick -= 1.0 - alpha;
    if (auto r = impl_->BeginHlodViewPackage(input, views); !r) return r;
    auto &prepared_scene = impl_->prepared_scene_package;
    prepared_scene.ReleaseBorrowed();
    struct PreparedSceneLease
    {
        Impl::PreparedScenePackage &scene;
        ~PreparedSceneLease() { scene.ReleaseBorrowed(); }
    } prepared_scene_lease{prepared_scene};
    if (main_view.camera_cut) owner.ResetHistory(Impl::OwnedView::HistoryReset::CameraCut);
#if defined(HS_DEVELOPMENT_TOOLS)
    const auto view_start = capture_cpu ? std::chrono::steady_clock::now()
                                        : std::chrono::steady_clock::time_point{};
#endif
    const auto elapsed_delta = owner.exposure_sample_time.time_since_epoch().count() == 0 ? 1.0f / 60.0f
        : std::chrono::duration<float>(package_time - owner.exposure_sample_time).count();
#if defined(HS_DEVELOPMENT_TOOLS)
    const auto delta = input.devtools.delta_seconds.value_or(elapsed_delta);
#else
    const auto delta = elapsed_delta;
#endif
    RendererFrameResult rendered{};
    const auto result = RenderView(canonical, main_view, delta, rendered, capture);
#if defined(HS_DEVELOPMENT_TOOLS)
    if (capture && capture_cpu)
        capture->cpu_timings.wrapper_us = static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::microseconds>(view_start - wrapper_start).count());
#endif
    if (result)
    {
        frame_result = std::move(rendered);
        return result;
    }
    // Accepted GPU work and a completed Present stay reported after a later failure.
    frame_result.render_history_committed = rendered.render_history_committed;
    frame_result.vfx_world_step_submitted = rendered.vfx_world_step_submitted;
    frame_result.vfx_world_tick = rendered.vfx_world_tick;
    frame_result.vfx_world_session_id = rendered.vfx_world_session_id;
    frame_result.vfx_world_batch_sequence = rendered.vfx_world_batch_sequence;
    if (rendered.presented_ui_packet_generation)
    {
        frame_result.presented_ui_packet_generation = rendered.presented_ui_packet_generation;
        frame_result.rendered_view = rendered.rendered_view;
    }
    if (!rendered.render_history_committed)
        owner.ResetHistory(Impl::OwnedView::HistoryReset::FailedSubmission);
    const auto removed = impl_->device->GetDeviceRemovedReason();
    if (FAILED(removed)) return impl_->CheckDevice(removed, "Render view submission");
    return result;
}

Result D3D12Renderer::RenderView(const CanonicalFrame &canonical_frame,
    const RenderViewSample &view_input, float view_delta_seconds,
    RendererFrameResult &frame_result, RendererFrameCapture *capture)
{
    const auto &frame_input = canonical_frame.input;
    const auto &snapshots = frame_input.snapshots;
    const auto &vfx = frame_input.vfx;
    const auto particle_spawns = vfx.particle_spawns;
    const auto effect_lines = vfx.effect_lines;
    const auto typed_ground_spawns = vfx.ground;
    const auto typed_flash_spawns = vfx.flashes;
    const auto typed_mesh_spawns = vfx.meshes;
    const auto typed_fresnels = vfx.fresnels;
    const auto &typed_ribbons = vfx.ribbons;
    const auto typed_lights = vfx.lights;
    const auto typed_distortions = vfx.distortions;
    const auto typed_decals = vfx.decals;
    const auto active_hero_volumes = impl_->config.vfx_quality == VfxQuality::High &&
        impl_->config.volumetric_quality != GraphicsOptionalQuality::Off ? vfx.volumes : VfxVolumeInputs{};
    const auto typed_screen = vfx.screen;
    const auto typed_entity_surfaces = vfx.entity_surfaces;
    const auto &devtools = frame_input.devtools;
#if defined(HS_DEVELOPMENT_TOOLS)
    auto preview_edit = devtools.preview;
#endif
    const bool show_devtools = impl_->config.devtools_visible;
    RendererCpuTimings cpu_timings;
#if defined(HS_DEVELOPMENT_TOOLS)
    CpuStageClock stage_clock{.enabled = impl_->config.capture_timing_stream};
#else
    CpuStageClock stage_clock;
#endif
    const auto near_plane = view_input.near_plane;
    const auto far_plane = view_input.far_plane;
    if (impl_->frame_submission_faulted)
        return Result::Failure(ErrorCode::InvalidState, "hs_renderer_d3d12",
            "A partial frame submission requires renderer reinitialization.");
    if (!impl_->initialized)
    {
        return Result::Failure(ErrorCode::InvalidState, "hs_renderer_d3d12",
                               "Renderer not initialized.");
    }
    auto &owned_view = *impl_->owned_views.at(view_input.id.value);
    const auto *volumetric_data = impl_->config.volumetric_quality == GraphicsOptionalQuality::Off
        ? nullptr : impl_->volumetric_media.get();
    const auto volumetric_media = volumetric_data
        ? std::span<const VolumetricVolume>{volumetric_data->volumes}
        : std::span<const VolumetricVolume>{};
    const auto volumetric_revision = volumetric_data ? volumetric_data->revision : 0;
#if defined(HS_DEVELOPMENT_TOOLS)
    const bool wait_for_streaming = frame_input.devtools.wait_for_streaming;
#else
    constexpr bool wait_for_streaming = false;
#endif
    struct GrassHistoryAttempt
    {
        DirectX::XMFLOAT4 &state;
        bool succeeded{};
        ~GrassHistoryAttempt() { if (!succeeded) state.z = 0.0f; }
    } grass_history_attempt{owned_view.previous_grass_state};
    auto &prepared_scene = impl_->prepared_scene_package;
    auto &pose_by_source = prepared_scene.poses_by_source;
    auto &entity_surface_frame = prepared_scene.entity_surfaces;
    // The package owns this CPU data; no frame slot is touched until the wait below.
    stage_clock.Stage();
    auto &prepared_instances = prepared_scene.instances;
    pose_by_source.assign(prepared_instances.size(), nullptr);
    for (const auto &pose : snapshots.current.poses)
        if (pose.instance_index < snapshots.current.instances.size())
            pose_by_source[pose.instance_index] = &pose;
    const auto retained_vfx_start = stage_clock.Now();
    for (std::size_t index = snapshots.current.instances.size(); index < prepared_instances.size(); ++index)
    {
        const auto found = std::ranges::find_if(typed_entity_surfaces, [&](const auto &command) {
            return command.has_retained_instance &&
                command.render_instance_id == prepared_instances[index].stable_id;
        });
        if (found != typed_entity_surfaces.end() && found->has_retained_animation_pose)
            pose_by_source[index] = &found->retained_animation_pose;
    }
    cpu_timings.retained_vfx_us = stage_clock.Since(retained_vfx_start);
    auto &original_ordinals = prepared_scene.original_source_ordinals;
    original_ordinals.resize(prepared_instances.size());
    for (std::size_t index = 0; index < original_ordinals.size(); ++index)
        original_ordinals[index] = static_cast<std::uint32_t>(index);
    if (!typed_ground_spawns.empty() || !typed_mesh_spawns.empty())
        FilterRenderInstancesForOwnedVfx(prepared_instances, typed_ground_spawns,
            typed_mesh_spawns, prepared_scene.vfx_replacements, &original_ordinals);
    prepared_scene.dynamic_terrain.clear();
    for (std::size_t index = 0; index < prepared_instances.size(); ++index)
    {
        auto &source = prepared_instances[index];
        PopulateRenderInstanceIdentity(source);
        if (UsesTerrainSection(source.mesh))
            if (auto r = impl_->AppendDynamicTerrainSection(index, source); !r) return r;
    }
    // Filtering and draw ordering retain the original pose ordinal, including anonymous instances.
    const auto pose_for_source = [&](std::size_t source_index) {
        return pose_by_source[prepared_scene.original_source_ordinals[source_index]];
    };
    auto &owned_frame_lights = prepared_scene.view_lights;
    owned_frame_lights.clear();
    std::span<const LightView> frame_lights = snapshots.current.lights;
    auto &transient_light_ids = prepared_scene.transient_light_ids;
    transient_light_ids.clear();
    std::optional<LightView> selected_primary_sun;
    for (const auto &candidate : frame_lights)
        if (candidate.type == LightType::Directional && (candidate.shadow_flags & kLightShadowRequested) != 0 &&
            (!selected_primary_sun || candidate.stable_id < selected_primary_sun->stable_id)) selected_primary_sun = candidate;
    const auto *primary_sun = selected_primary_sun ? std::addressof(*selected_primary_sun) : nullptr;
    const double lod_shadow_distance = impl_->config.shadow_distance_m;
    const std::array<double, 3> lod_cascade_extents{
        lod_shadow_distance * double(kShadowCascadeExtentRatios[0]),
        lod_shadow_distance * double(kShadowCascadeExtentRatios[1]),
        lod_shadow_distance * double(kShadowCascadeExtentRatios[2])};
    const double lod_shadow_resolution = CsmShadowResolution(impl_->config.shadow_resolution);
    const auto vsm_extents = VirtualShadowClipmapExtents(impl_->config.shadow_distance_m, view_input.far_plane);
    const double vsm_half_texels = 0.5 * kVirtualShadowInner * std::max(owned_view.virtual_shadows.ActiveVirtualSide(), 1u);
    const bool vsm_active = owned_view.virtual_shadows.AllocatedBytes() != 0;
    const bool local_shadows_active = owned_view.local_shadows.AllocatedBytes() != 0;
    std::vector<MonsterLodShadowWindow> vsm_windows;
    std::vector<MonsterLodShadowWindow> csm_windows;
    if (primary_sun)
    {
        const DirectX::XMFLOAT3 sun_direction{primary_sun->direction.x, primary_sun->direction.y,
            primary_sun->direction.z};
        if (vsm_active)
            vsm_windows = CollectVsmLodWindows(canonical_frame.views, sun_direction, impl_->config.shadow_distance_m,
                [&](ViewId id) -> const VirtualShadowSystem & { return impl_->owned_views.at(id.value)->virtual_shadows; });
        else
            csm_windows = CollectCsmLodWindows(canonical_frame.views, sun_direction, impl_->config.shadow_distance_m,
                CsmShadowResolution(impl_->config.shadow_resolution));
    }
    const MonsterLodProjectionInputs monster_projection_inputs{
        canonical_frame.views,
        frame_lights,
        {lod_cascade_extents[0] / lod_shadow_resolution,
         lod_cascade_extents[1] / lod_shadow_resolution,
         lod_cascade_extents[2] / lod_shadow_resolution},
        {vsm_extents[0] / vsm_half_texels, vsm_extents[1] / vsm_half_texels, vsm_extents[2] / vsm_half_texels},
        impl_->QualityProfileFor(impl_->config.geometry_quality).geometry_screen_error_px,
        impl_->QualityProfileFor(impl_->config.shadow_quality).local_shadow_resolution,
        primary_sun != nullptr && !vsm_active, primary_sun != nullptr && vsm_active, local_shadows_active,
        true, true, vsm_windows, csm_windows};
    const auto monster_consumers = PrepareMonsterLodConsumers(monster_projection_inputs,
        [&](ViewId id) { return impl_->owned_views.at(id.value)->state.output_extent; });
    prepared_scene.monster_lod_consumers_valid = monster_consumers.baseline.valid;
    prepared_scene.vsm_skin_consumer = vsm_active;
    prepared_scene.local_shadow_consumers = monster_consumers.local_lights;
    CollectMonsterProjections({.instances = prepared_scene.instances, .poses_by_source = pose_by_source,
        .original_source_ordinals = prepared_scene.original_source_ordinals, .assets = impl_->monster_assets,
        .consumers = monster_consumers}, prepared_scene.monster_projections);
    const auto early_scene_prepare_us = stage_clock.Stage();
    impl_->asset_io.SetWaitForReads(wait_for_streaming);
    if (wait_for_streaming)
        if (auto waited = impl_->WaitForGpu(); !waited) return waited;
    const auto output_index = impl_->swap_chain->GetCurrentBackBufferIndex();
    const auto frame_slot = static_cast<std::uint32_t>(impl_->rendered_submission_count % kFrameCount);
    const auto frame_output = impl_->back_buffers[output_index];
    auto &output_completion = impl_->back_buffer_completion[output_index];
    auto &back_buffer_contract = impl_->back_buffer_contracts[output_index];
    auto &back_buffer_contract_device = impl_->back_buffer_contract_devices[output_index];
    auto &back_buffer_contract_generation = impl_->back_buffer_contract_generations[output_index];
    auto &frame = impl_->frames[frame_slot];
    auto &visibility_frame = impl_->visibility_frames[frame_slot];
    const bool use_visibility =
        impl_->config.surface_frontend == SurfaceFrontend::VisibilityBuffer;
#if defined(HS_DEVELOPMENT_TOOLS)
    if (impl_->config.capture_timing_stream)
        cpu_timings.frame_slot_wait_begin_qpc = RendererDiagnosticsCounter();
#endif
    if (auto result = impl_->WaitForFrame(frame); !result)
    {
        return result;
    }
    if (frame.auto_fg_cadence_pending)
    {
        const auto sequence = frame.auto_fg_cadence_sequence;
        impl_->auto_fg_cadence_samples[sequence % impl_->auto_fg_cadence_samples.size()] = {
            sequence, frame.submitted_frame_id, frame.auto_fg_cadence_submit_qpc,
            frame.auto_fg_cadence_qpc_frequency, frame.auto_fg_cadence_validation,
            frame.auto_fg_cadence_gpu_validation};
        impl_->auto_fg_cadence_completed_sequence =
            std::max(impl_->auto_fg_cadence_completed_sequence, sequence);
        frame.auto_fg_cadence_pending = false;
    }
    impl_->WriteOptionTargetDescriptors(owned_view, frame_slot);
#if defined(HS_DEVELOPMENT_TOOLS)
    if (impl_->config.capture_timing_stream)
        cpu_timings.frame_slot_wait_end_qpc = RendererDiagnosticsCounter();
#endif
    if (impl_->sdk_presentation.LatencyOwner() != SdkLatencyOwner::None && impl_->native_input_phase != NativeInputPhase::SimulationCompleted)
        return Result::Failure(ErrorCode::InvalidState, "hs_renderer_d3d12",
            "Native latency rendering requires acknowledged input sampling and simulation for this frame token.");
    if (impl_->sdk_presentation.IsEnabled())
    {
        std::vector<ID3D12CommandQueue *> queues;
        for (const auto hint : {QueueHint::Direct, QueueHint::Compute, QueueHint::Copy})
            if (auto *native = impl_->graph_queue_executor.NativeQueue(hint)) queues.push_back(native);
        if (auto reusable = impl_->sdk_presentation.BeforeReuse(queues); !reusable) return reusable;
    }
    cpu_timings.wait_us = stage_clock.Stage();
    const auto cpu_recording_start = std::chrono::steady_clock::now();
    if (auto completed = impl_->ReadFrameGpuTimings(frame); completed.valid)
    {
#if defined(HS_DEVELOPMENT_TOOLS)
        if (impl_->config.capture_timing_stream)
            impl_->diagnostics.RecordCompleted(completed);
#endif
        if (completed.completed_frame_id > owned_view.completed_gpu_timings.completed_frame_id)
            owned_view.completed_gpu_timings = completed;
    }
#if defined(HS_DEVELOPMENT_TOOLS)
    frame.constants_submission_id = 0;
#endif
    owned_view.state.view_id = view_input.id.value;
    owned_view.state.metric_generation = impl_->view_configuration_revision;
    const auto active_features = impl_->ResolveFeatures(impl_->config);
    const bool dynamic_resolution_active = impl_->config.dynamic_resolution;
    if (!owned_view.state.quality_generation ||
        owned_view.timing_last_active != owned_view.state.render_active)
    {
        ++owned_view.state.quality_generation;
        owned_view.timing_last_active = owned_view.state.render_active;
    }
    if (!owned_view.state.provider_generation ||
        owned_view.timing_last_provider != owned_view.reconstruction_provider.get())
    {
        ++owned_view.state.provider_generation;
        owned_view.timing_last_provider = owned_view.reconstruction_provider.get();
    }
    if (const auto &timing = owned_view.completed_gpu_timings;
        timing.completed_frame_id > owned_view.dynamic_resolution_sample_id)
    {
        owned_view.dynamic_resolution_sample_id = timing.completed_frame_id;
        const DynamicResolutionConfig resolution_config{
            dynamic_resolution_active,
            static_cast<double>(impl_->config.target_render_fps),
            impl_->config.dynamic_min_percent, impl_->config.dynamic_max_percent};
        const bool current_timing = timing.view_id == view_input.id.value &&
            timing.metric_generation == impl_->view_configuration_revision &&
            timing.resize_epoch == owned_view.state.resize_epoch &&
            timing.render_active == owned_view.state.render_active;
        DynamicResolutionSample sample;
        if (timing.metric_kind == GpuFrameTimingKind::SourceOutputReady)
        {
            sample.completed = current_timing && timing.fence_completed;
            sample.generated = timing.generated_frame;
            sample.metric_kind = DynamicResolutionMetricKind::SourceOutputReady;
            sample.view_id = timing.view_id;
            sample.source_frame_id = timing.source_frame_id;
            sample.metric_generation = timing.metric_generation;
            sample.quality_generation = timing.quality_generation;
            sample.provider_generation = timing.provider_generation;
            sample.render_active = timing.render_active;
            sample.calibration_valid = timing.calibration_valid;
            sample.calibration_drift = timing.calibration_drift;
            sample.cadence_valid = timing.cadence_valid;
            sample.span_valid = timing.span_valid;
            sample.gpu_backlog_proven = timing.gpu_backlog_proven;
            sample.cadence_gap = timing.cadence_gap;
            sample.closure_span_gap = timing.closure_span_gap;
            sample.source_ready_cadence_ms = timing.source_ready_cadence_ms;
            sample.output_dependency_span_ms = timing.output_dependency_span_ms;
        }
        else
            sample = {current_timing && timing.critical_path_valid, timing.generated_frame,
                timing.gpu_limited, timing.critical_path_ms,
                timing.metric_kind == GpuFrameTimingKind::OutputDependencyInterval
                    ? DynamicResolutionMetricKind::OutputDependencyInterval
                    : DynamicResolutionMetricKind::Unavailable};
        auto selected = owned_view.dynamic_resolution_controller.Select(
            owned_view.state, resolution_config, sample);
        if (owned_view.reconstruction_provider && owned_view.reconstruction_provider->Initialized())
        {
            const auto &plan = owned_view.reconstruction_plan;
            selected.active_extent.width = std::clamp(selected.active_extent.width,
                plan.input_minimum.width, plan.input_maximum.width);
            selected.active_extent.height = std::clamp(selected.active_extent.height,
                plan.input_minimum.height, plan.input_maximum.height);
            selected.changed = selected.active_extent != owned_view.state.render_active;
        }
        if (selected.changed)
        {
            owned_view.state.render_active = selected.active_extent;
            ++owned_view.state.quality_generation;
            owned_view.timing_last_active = selected.active_extent;
            owned_view.render_width = selected.active_extent.width;
            owned_view.render_height = selected.active_extent.height;
            owned_view.targets.hzb_layout = MakeHzbLayout(owned_view.render_width, owned_view.render_height);
            owned_view.hzb_history_valid = false;
        }
    }
    const auto completed_streaming = impl_->graph_queue_executor.Completed();
    impl_->UpdateResidencyBudget();
    if (auto result = impl_->asset_io.CollectCancelled(impl_->streaming, impl_->residency); !result) return result;
    if (auto result = impl_->texture_feedback.Consume(frame_slot, completed_streaming,
            impl_->active_render_package_id, impl_->texture_streaming); !result) return result;
    if (auto result = impl_->PumpEnvironmentGeometryStreaming(); !result)
    {
        return result;
    }
    if (auto result = impl_->PumpHlodDemand(); !result) return result;
    if (auto result = impl_->PumpClusterStreaming(frame_slot); !result) return result;
    if (auto result = impl_->CaptureClusterFrame(frame_slot); !result) return result;
    if (auto result = impl_->BeginGeometryDrawRecords(frame_slot); !result)
        return result;
    impl_->WriteGeometryPageDescriptors(frame_slot);
    frame.timestamps_recorded = false;
    CompletionSet texture_upload_completion;
#if defined(HS_DEVELOPMENT_TOOLS)
    GraphExecutionStats texture_upload_stats, texture_prepare_cpu;
#endif
    bool render_submit_started{};
#if defined(HS_DEVELOPMENT_TOOLS)
    impl_->last_frame_graph_stats = {};
#endif
#if defined(HS_DEVELOPMENT_TOOLS)
    const bool full_timing_capture = impl_->config.capture_timing_stream && impl_->config.capture_gpu_timings;
#else
    constexpr bool full_timing_capture = false;
#endif
#if defined(HS_DEVELOPMENT_TOOLS)
    frame.texture_upload_timing.recorded = false;
#endif

    struct PendingScenePreparation
    {
        PersistentGpuSceneSlots &slots;
        SkinCache &skin;
        ~PendingScenePreparation()
        {
            slots.Abort();
            skin.Abort();
        }
    } pending_scene{impl_->dynamic_scene_slots,
                    owned_view.skin_history};
    if (!impl_->static_scene_fence_unreliable)
    {
        const auto completed = impl_->graph_queue_executor.Completed();
        std::erase_if(impl_->retired_static_gpu_scenes, [&](const auto &scene) {
            if (!scene->last_completion.IsSatisfiedBy(completed) ||
                (scene->refs && !scene->refs->last_completion.IsSatisfiedBy(completed)))
                return false;
            return std::ranges::all_of(scene->retired_refs, [&](const auto &refs) {
                return refs->last_completion.IsSatisfiedBy(completed);
            });
        });
        if (impl_->static_gpu_scene && impl_->static_gpu_scene->submitted &&
            impl_->static_gpu_scene->upload.resource &&
            impl_->static_gpu_scene->upload_completion.IsSatisfiedBy(completed))
            impl_->static_gpu_scene->upload.Reset();
        if (impl_->static_gpu_scene)
        {
            std::erase_if(impl_->static_gpu_scene->retired_refs, [&](const auto &refs) {
                return refs->last_completion.IsSatisfiedBy(completed);
            });
            auto &refs = impl_->static_gpu_scene->refs;
            if (refs && refs->submitted && refs->upload.resource &&
                refs->upload_completion.IsSatisfiedBy(completed)) refs->upload.Reset();
        }
    }
    auto &transient_pool = owned_view.targets.transient_pools[frame_slot];
    transient_pool.ResetCompletedClaims(impl_->graph_queue_executor.Completed());

    cpu_timings.streaming_us = stage_clock.Stage();
    const auto &snapshot = snapshots.current;
    const auto &world_batch = frame_input.vfx.world_batch;
    const Tick stateful_target = world_batch.stateful_target;
    const bool world_step_requested = canonical_frame.advance_native_world;
    const double native_display_tick = canonical_frame.native_display_tick;
    const float vertical_fov = view_input.camera.vertical_fov_degrees;
    const float vertical_fov_radians = DirectX::XMConvertToRadians(vertical_fov);
    const bool scene_new_session = snapshot.header.session_id != impl_->render_session_id;
    const bool new_session = scene_new_session || snapshot.header.session_id != owned_view.view_session_id;
    const auto *last_sample = owned_view.previous_instances.get();
    const bool clock_discontinuity = last_sample &&
        (last_sample->clock_epoch != snapshot.header.clock.epoch ||
         last_sample->clock_mode != snapshot.header.clock.mode ||
         snapshot.header.simulation_time < last_sample->simulation_time);
    const bool motion_history_reset = new_session || clock_discontinuity;
    if (motion_history_reset)
    {
        if (scene_new_session) impl_->particles_initialized = false;
        owned_view.temporal_history_valid = false;
        owned_view.hzb_history_valid = false;
        owned_view.previous_submission_valid = false;
    }
    // A rewound simulation clock starts a fresh shared particle schedule/pool.
    if (world_batch.reset_particle_state ||
        (impl_->particles_initialized && stateful_target < impl_->last_particle_tick))
        impl_->particles_initialized = false;
    const auto now = frame_input.display_sample.time;
    const auto interpolation = canonical_frame.interpolation;
    if (!entity_surface_frame.Bytes().empty() &&
        (impl_->material_surface_layouts[kAuthoredMaterialNames.size() + 6].varying_mask & 16u) == 0)
        return Result::Failure(ErrorCode::InvalidState, "hs_renderer_d3d12",
            "Boss surface effects require the actual monster emission sidecar.");
    const auto &render_instances = prepared_scene.ordered_instances;
    const auto camera_vector = [](Float3 p) {
        return DirectX::XMVectorSet(p.x, p.y, p.z, 1);
    };
    const auto eye = camera_vector(view_input.camera.position);
    const auto target = camera_vector(view_input.camera.target);
    const auto camera_distance = DirectX::XMVectorGetX(
        DirectX::XMVector3Length(DirectX::XMVectorSubtract(target, eye)));
    const auto direction = DirectX::XMVector3Normalize(DirectX::XMVectorSubtract(target, eye));
    const auto camera_up = DirectX::XMVectorSet(view_input.camera.up.x, view_input.camera.up.y, view_input.camera.up.z, 0);
    DirectX::XMFLOAT3 lod_eye{};
    DirectX::XMStoreFloat3(&lod_eye, eye);
    const auto ribbon_prepare_start = stage_clock.Now();
    std::uint64_t ribbon_cpu_begin{};
    const bool ribbon_cpu_available = impl_->config.capture_timing_stream && CurrentThreadCpuTicks(ribbon_cpu_begin);
    const auto ribbon_state_start = stage_clock.Now();
    const Float3 ribbon_eye{lod_eye.x, lod_eye.y, lod_eye.z};
    if (scene_new_session || impl_->rendered_submission_count == 0) impl_->previous_ribbon_eye = ribbon_eye;
    const auto ribbon_sources = typed_ribbons.sources;
    const std::array<std::uint64_t, 3> ribbon_buffer_widths{
        ResourceWidth(impl_->ribbon_history), ResourceWidth(impl_->ribbon_previous),
        ResourceWidth(frame.ribbon_arguments)};
    const auto expected_history_bytes = static_cast<std::uint64_t>(
        impl_->config.ribbon_history_points / kRibbonHistorySamples) * kRibbonHistoryStride;
    // Failed allocation must not consume a slot's pending GPU history reset.
    std::optional<VfxRibbonState> ribbon_checkpoint;
    if (ribbon_buffer_widths[0] != expected_history_bytes || ribbon_buffer_widths[1] != expected_history_bytes ||
        ribbon_buffer_widths[2] == 0 || impl_->ribbon_state.OutputsMayExceed(
            ribbon_sources, ribbon_buffer_widths[2] / kRibbonArgumentStride, typed_ribbons.outputs))
        ribbon_checkpoint = impl_->ribbon_state;
    const auto reject_ribbon_update = [&](Result failure) {
        if (ribbon_checkpoint) impl_->ribbon_state = std::move(*ribbon_checkpoint);
        return failure;
    };
    std::string vfx_error;
    if (!impl_->ribbon_state.UpdateValidated(
            ribbon_sources,
            snapshot.header.tick, snapshot.header.session_id,
            impl_->config.ribbon_history_points, interpolation, impl_->previous_ribbon_eye, vfx_error,
            typed_ribbons.outputs))
        return reject_ribbon_update(Result::Failure(ErrorCode::InvalidArgument, "hs_renderer_d3d12", vfx_error));
    const auto ribbon_updates = impl_->ribbon_state.Updates();
    const auto ribbon_outputs = impl_->ribbon_state.Outputs();
    cpu_timings.ribbon_state_us = stage_clock.Since(ribbon_state_start);
    const auto ribbon_history_bytes = static_cast<UINT64>(impl_->ribbon_state.Capacity()) * kRibbonHistoryStride;
    const auto ribbon_args_bytes = RibbonArgumentBufferBytes(ribbon_buffer_widths[2],
        std::max<std::size_t>(ribbon_outputs.size(), 1) * kRibbonArgumentStride);
    const auto ribbon_replacements = RibbonBufferReplacements(ribbon_buffer_widths, ribbon_history_bytes, ribbon_args_bytes);
    if (std::ranges::any_of(ribbon_replacements, [](bool replace) { return replace; }))
    {
        // Arguments are scratch for this already-completed frame slot; only shared history needs all readers.
        if (ribbon_replacements[0] || ribbon_replacements[1])
        {
            const auto ribbon_wait_start = stage_clock.Now();
            const auto waited = impl_->WaitForGpu();
            cpu_timings.ribbon_wait_us = stage_clock.Since(ribbon_wait_start);
            if (!waited) return reject_ribbon_update(waited);
        }
        const auto ribbon_allocation_start = stage_clock.Now();
        D3D12MA::ALLOCATION_DESC allocation{};
        allocation.HeapType = D3D12_HEAP_TYPE_DEFAULT;
        const auto allocate = [&](AllocationResource &resource, UINT64 bytes) {
            if (impl_->config.capture_timing_stream)
            {
                ++cpu_timings.ribbon_replacement_count;
                cpu_timings.ribbon_allocation_bytes += bytes;
            }
            return impl_->CreateAllocation(resource, allocation,
                BufferDescription(bytes, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        };
        if (auto allocated = ReplaceRibbonBuffers(
                std::array{&impl_->ribbon_history, &impl_->ribbon_previous, &frame.ribbon_arguments},
                ribbon_replacements, ribbon_history_bytes, ribbon_args_bytes, allocate); !allocated)
            return reject_ribbon_update(allocated);
        cpu_timings.ribbon_allocation_us = stage_clock.Since(ribbon_allocation_start);
    }
    ribbon_checkpoint.reset();
    std::uint64_t ribbon_cpu_end{};
    if (ribbon_cpu_available && CurrentThreadCpuTicks(ribbon_cpu_end) && ribbon_cpu_end >= ribbon_cpu_begin)
    {
        cpu_timings.ribbon_prepare_thread_cpu_us = (ribbon_cpu_end - ribbon_cpu_begin) / 10;
        cpu_timings.ribbon_prepare_thread_cpu_valid = true;
    }
    cpu_timings.ribbon_prepare_us = stage_clock.Since(ribbon_prepare_start);
    const auto is_environment_mesh = [](RenderMesh mesh) {
        return render_data::IsEnvironmentMesh(mesh);
    };
    const auto environment_mesh_index = [](const RenderInstance &source) -> std::size_t {
        return render_data::EnvironmentGeometryOrdinal(source.mesh, source.environment_variant);
    };
    const auto authored_source = [&](const RenderInstance &source) {
        return is_environment_mesh(source.mesh) || source.mesh == RenderMesh::Ground || source.mesh == RenderMesh::DirtPatch;
    };
    const auto masked_source = [&](const RenderInstance &source) {
        return is_environment_mesh(source.mesh) &&
            impl_->environment_material_variants[render_data::EnvironmentGeometryMaterialOrdinal(
                static_cast<std::uint32_t>(environment_mesh_index(source)))] ==
                render_data::EnvironmentMaterialVariant::MaskedTwoSided;
    };
    // Scene identity belongs to the unique input objects. Sorting and LOD
    // expansion produce draw references to those objects, including anonymous
    // fallback identities based on this canonical source index.
    const auto &canonical_instances = prepared_scene.instances;
    const auto foliage_density = impl_->QualityProfileFor(impl_->config.foliage_quality).foliage_density;
    auto &selected_monster_lods = prepared_scene.selected_lods;
    selected_monster_lods.assign(canonical_instances.size(), 0);
    SelectMonsterLods({.projections = prepared_scene.monster_projections, .instances = canonical_instances,
        .original_source_ordinals = prepared_scene.original_source_ordinals, .assets = impl_->monster_assets,
        .reduced_geometry = impl_->monster_reduced_geometry, .residency = impl_->residency,
        .previous_skin = impl_->canonical_skin_current ? &impl_->canonical_skin_current->vertex_ranges : nullptr},
        selected_monster_lods);
    auto &ordered_instances = prepared_scene.ordered_instances;
    auto &ordered_source_indices = prepared_scene.ordered_source_indices;
    ordered_instances.clear();
    ordered_instances.reserve(canonical_instances.size());
    ordered_source_indices.reserve(canonical_instances.size());
    auto &lod_order = prepared_scene.order;
    lod_order = BuildRenderInstanceOrderWithMonsterLods(
        canonical_instances, selected_monster_lods, foliage_density, ordered_source_indices,
        prepared_scene.order_scratch, prepared_scene.original_source_ordinals);
    if (!lod_order) return Result::Failure(ErrorCode::InvalidState,
        "hs_renderer_d3d12", "Monster LOD draw order is invalid.");
    auto &ordered_monster_lods = prepared_scene.ordered_lods;
    ordered_monster_lods.clear();
    ordered_monster_lods.reserve(ordered_source_indices.size());
    for (const auto source_index : ordered_source_indices)
    {
        ordered_instances.push_back(canonical_instances[source_index]);
        ordered_monster_lods.push_back(selected_monster_lods[source_index]);
    }
    if (!typed_fresnels.empty()) prepared_scene.instance_lookup.Update(ordered_instances);
    auto &attachment_ids = prepared_scene.skin_attachment_ids;
    attachment_ids.clear();
    attachment_ids.reserve(typed_fresnels.size() + typed_entity_surfaces.size());
    for (const auto &effect : typed_fresnels)
        if (effect.render_instance_id) attachment_ids.push_back(effect.render_instance_id);
    for (const auto &effect : typed_entity_surfaces)
        if (effect.render_instance_id) attachment_ids.push_back(effect.render_instance_id);
    std::ranges::sort(attachment_ids);
    attachment_ids.erase(std::unique(attachment_ids.begin(), attachment_ids.end()), attachment_ids.end());
    const auto &instance_ranges = prepared_scene.order->ranges;
    const auto &monster_lod_ranges = prepared_scene.order->monster_lod_ranges;
    std::array<std::pair<std::size_t, std::size_t>,
               kEnvironmentVisibilityBucketCount> environment_ranges{};
    const auto static_scene = snapshot.static_scene;
    if (auto prepared = impl_->PrepareTerrainPages(static_scene, frame_slot); !prepared) return prepared;
    std::span<const RenderInstance> hlod_static_instances;
    if (auto prepared = impl_->PrepareHlodStaticScene(static_scene, hlod_static_instances); !prepared) return prepared;
    const bool scene_lease_changed = owned_view.scene_lease != static_scene;
    const bool view_scene_changed = owned_view.frame_number != 0 && scene_lease_changed;
    if (view_scene_changed)
    {
        owned_view.hzb_history_valid = false; owned_view.temporal_history_valid = false;
        owned_view.ambient_occlusion.ResetHistory(); owned_view.screen_reflections.ResetHistory();
        owned_view.volumetrics.ResetHistory();
    }
    if (static_scene)
    {
        const bool replace_static_scene = !impl_->static_gpu_scene || impl_->static_gpu_scene->source != static_scene;
        if (replace_static_scene && impl_->next_static_instance_generation == UINT32_MAX)
            return Result::Failure(ErrorCode::InvalidState, "hs_renderer_d3d12", "Static instance generation exhausted.");
        const auto static_generation = replace_static_scene ? impl_->next_static_instance_generation++
            : impl_->static_gpu_scene->instance_generation;
        if (static_scene->instances.size() > std::numeric_limits<std::uint32_t>::max())
            return Result::Failure(ErrorCode::InvalidArgument, "hs_renderer_d3d12",
                                   "Static scene instance index overflow.");
        const bool rebuild_draws = replace_static_scene || !impl_->static_gpu_scene->draws.valid ||
            impl_->static_gpu_scene->draws.foliage_density != foliage_density;
        std::optional<StaticDrawData> rebuilt_draws;
        if (rebuild_draws)
            if (auto built = BuildStaticDrawData({.instances = static_scene->instances,
                    .generation = static_generation, .foliage_density = foliage_density},
                    rebuilt_draws.emplace()); !built)
                return built;
        if (!impl_->static_gpu_scene || impl_->static_gpu_scene->source != static_scene)
        {
            // Previous HZB/temporal history belongs to the old immutable static
            // scene generation. Never use it to reject geometry from a newly
            // published scene.
            if (impl_->static_gpu_scene)
            {
                owned_view.hzb_history_valid = false;
                owned_view.temporal_history_valid = false;
            }
            auto next = std::make_shared<Impl::StaticGpuScene>();
            next->source = static_scene;
            next->instance_generation = static_generation;
            const auto static_slot_count = static_scene->instances.size() + hlod_static_instances.size();
            if (!BuildGpuSceneTableLayout(
                    std::max<std::size_t>(static_slot_count, 1),
                    static_slot_count, next->layout))
                return Result::Failure(
                    ErrorCode::InvalidArgument, "hs_renderer_d3d12",
                    "Static split GPU scene table size overflow.");
            const auto bytes = next->layout.total_bytes;
            D3D12MA::ALLOCATION_DESC allocation{};
            allocation.HeapType = D3D12_HEAP_TYPE_DEFAULT;
            if (auto created = impl_->CreateAllocation(next->instances, allocation,
                    BufferDescription(bytes), D3D12_RESOURCE_STATE_COPY_DEST); !created)
                return created;
            allocation.HeapType = D3D12_HEAP_TYPE_UPLOAD;
            if (auto created = impl_->CreateAllocation(next->upload, allocation,
                    BufferDescription(bytes), D3D12_RESOURCE_STATE_GENERIC_READ); !created)
                return created;
            std::byte *mapped{};
            D3D12_RANGE no_read{};
            const auto map_result = next->upload.resource->Map(
                0, &no_read, reinterpret_cast<void **>(&mapped));
            if (FAILED(map_result)) return HResultFailure("Map static scene upload", map_result);
            std::memcpy(mapped, &next->layout.header, sizeof(next->layout.header));
            for (std::size_t index = 0; index < static_slot_count; ++index)
            {
                const auto &source = index < static_scene->instances.size() ? static_scene->instances[index]
                    : hlod_static_instances[index - static_scene->instances.size()];
                if (index < static_scene->instances.size())
                {
                    next->has_authored_material |= authored_source(source);
                    next->has_masked_material |= masked_source(source);
                }
                const auto environment = is_environment_mesh(source.mesh);
                const float vertical_offset = environment ? 0.0f : source.scale.y * 0.5f;
                const auto mesh = PackGpuInstanceMesh(source.mesh, source.environment_variant);
                const auto seed = UsesTerrainSection(source.mesh)
                    ? std::bit_cast<float>(impl_->StaticTerrainSectionIndex(index, source))
                    : (source.mesh == RenderMesh::Grass || source.mesh == RenderMesh::GroundDetail
                          ? PackSurfaceSlope(source.surface_slope) : 0.0f);
                const float radius = environment
                    ? impl_->environment_variant_radii[environment_mesh_index(source)] *
                        std::max({std::abs(source.scale.x), std::abs(source.scale.y),
                                  std::abs(source.scale.z)})
                    : 0.0f;
                const GpuInstance gpu_instance{
                    {source.position.x, source.position.y + vertical_offset,
                     source.position.z, radius},
                    {source.scale.x, source.scale.y, source.scale.z, 1.0f},
                    source.color_rgba, mesh, source.yaw, seed};
                const auto slot = static_cast<std::uint32_t>(index);
                const auto serialized = SerializeGpuSceneSlot(
                    slot, gpu_instance,
                    {source.asset_id.value, source.material_id.value,
                     std::numeric_limits<std::uint32_t>::max(), 0u, static_generation, 0u});
                const auto &header = next->layout.header;
                std::memcpy(mapped + header.instance_offset +
                                index * sizeof(GpuSceneInstanceEntry),
                            &serialized.instance, sizeof(serialized.instance));
                std::memcpy(mapped + header.transform_offset +
                                index * sizeof(GpuSceneTransformEntry),
                            &serialized.transform, sizeof(serialized.transform));
                std::memcpy(mapped + header.mesh_offset +
                                index * sizeof(GpuSceneMeshEntry),
                            &serialized.mesh, sizeof(serialized.mesh));
                std::memcpy(mapped + header.material_offset +
                                index * sizeof(GpuSceneMaterialEntry),
                            &serialized.material, sizeof(serialized.material));
                std::memcpy(mapped + header.bounds_offset +
                                index * sizeof(GpuSceneBoundsEntry),
                            &serialized.bounds, sizeof(serialized.bounds));
                std::memcpy(mapped + header.skin_offset +
                                index * sizeof(GpuSceneSkinEntry),
                            &serialized.skin, sizeof(serialized.skin));
            }
            next->upload.resource->Unmap(0, nullptr);
            if (impl_->static_gpu_scene)
                impl_->retired_static_gpu_scenes.push_back(std::move(impl_->static_gpu_scene));
            impl_->static_gpu_scene = std::move(next);
        }
        if (rebuild_draws)
        {
            impl_->static_gpu_scene->draws = std::move(*rebuilt_draws);
            impl_->static_gpu_scene->refs_dirty = true;
        }
    }
    if (static_scene && impl_->static_gpu_scene)
        if (auto prepared = impl_->PrepareLodStateBuffer(impl_->static_gpu_scene->lod_states,
                impl_->static_gpu_scene->layout.header.capacity); !prepared) return prepared;
    std::optional<StaticDrawData> empty_static_draws;
    auto &static_draws = static_scene ? impl_->static_gpu_scene->draws : empty_static_draws.emplace();
    auto &static_draw_refs = static_draws.refs;
    // Discard the preceding frame's HLOD tail, including any partially prepared failed frame.
    auto &cluster_candidates = static_draws.candidates;
    std::array<ClusterCutInput, kEnvironmentMaterialNames.size()> cluster_inputs{};
    std::array<bool, kEnvironmentMaterialNames.size()> cluster_active{};
    const auto &static_environment_ranges = static_draws.ranges;
    for (std::size_t asset = 0; asset < static_environment_ranges.size(); asset += 3)
    {
        const auto [begin, count] = static_environment_ranges[asset];
        const auto ordinal = asset / 3;
        cluster_active[ordinal] = !impl_->geometry_material_domains[asset].translucent &&
            ordinal < render_data::kMeadowGeometryBegin && impl_->ClusterHierarchyReady(static_cast<std::uint32_t>(ordinal));
        if (!cluster_active[ordinal]) continue;
        const auto &catalog = impl_->cluster_runtime->catalogs[ordinal];
        const std::array<std::uint32_t, 3> catalog_key{catalog.group_base, catalog.group_count, catalog.first_root};
        auto &candidates = cluster_candidates[ordinal];
        if (!static_draws.candidates_valid[ordinal] || static_draws.candidate_catalogs[ordinal] != catalog_key)
        {
            auto next_candidates = std::make_shared<std::vector<GpuClusterCandidate>>();
            next_candidates->reserve(count);
            const auto mesh = static_cast<std::uint32_t>(render_data::EnvironmentMeshForOrdinal(static_cast<std::uint32_t>(ordinal)));
            for (std::size_t index = begin; index < begin + count; ++index)
            {
                const auto &reference = static_draw_refs[index];
                next_candidates->push_back({reference.instance_index, reference.instance_generation,
                    static_cast<std::uint32_t>(ordinal), 15u, catalog.group_base, catalog.group_count,
                    mesh, 0u, 0.0f, reference.mesh_flags, catalog.first_root, 0u});
            }
            candidates = std::move(next_candidates);
            static_draws.candidate_catalogs[ordinal] = catalog_key;
            static_draws.candidates_valid[ordinal] = true;
        }
        cluster_inputs[ordinal].candidates = candidates;
        cluster_inputs[ordinal].max_instance_count = static_cast<std::uint32_t>(candidates->size());
        cluster_inputs[ordinal].constants.raster_record_base = UINT32_MAX;
    }
    const auto &static_ground_range = static_draws.ground_range;
    if (static_draw_refs.size() > std::numeric_limits<std::uint32_t>::max())
        return Result::Failure(ErrorCode::InvalidArgument, "hs_renderer_d3d12",
                               "Static draw reference index overflow.");
    for (std::size_t asset = 0; asset < environment_ranges.size(); asset += 3)
    {
        for (std::size_t lod = 0; lod < 3; ++lod)
            environment_ranges[asset + lod] =
                instance_ranges[kInstanceEnvironmentBucketBegin + asset / 3];
    }
    const auto actor_range = [&](std::size_t bucket) {
        return instance_ranges[bucket].second != 0 ? instance_ranges[bucket]
            : std::pair<std::size_t, std::size_t>{};
    };
    const auto archer_range = actor_range(kInstanceArcherBucket);
    const auto projectile_range = actor_range(kInstanceProjectileBucket);
    std::array<std::pair<std::size_t, std::size_t>, 18> monster_bucket_ranges{};
    for (std::size_t asset = 0; asset < 6; ++asset)
    {
        monster_bucket_ranges[asset] = monster_lod_ranges[asset * 3];
        monster_bucket_ranges[6 + asset * 2] = monster_lod_ranges[asset * 3 + 1];
        monster_bucket_ranges[7 + asset * 2] = monster_lod_ranges[asset * 3 + 2];
    }
    VisibilityRanges visibility_plan;
    if (auto built = BuildVisibilityRanges({.static_environment = static_environment_ranges,
            .cluster_active = cluster_active, .dynamic_environment = environment_ranges,
            .archer = archer_range, .archer_index_count = impl_->archer_geometry.index_count,
            .monster_buckets = monster_bucket_ranges, .monster_assets = impl_->monster_assets,
            .monster_reduced_geometry = impl_->monster_reduced_geometry,
            .material_domains = impl_->geometry_material_domains}, visibility_plan); !built)
        return built;
    auto &visibility_ranges = visibility_plan.static_ranges;
    auto &dynamic_visibility_ranges = visibility_plan.dynamic_ranges;
    const auto &static_output_begins = visibility_plan.static_output_begins;
    const auto &dynamic_output_begins = visibility_plan.dynamic_output_begins;
    const auto visible_ref_count = visibility_plan.visible_ref_count;
    const auto visible_ref_stride = visibility_plan.visible_ref_stride;
    const auto dynamic_visible_ref_stride = visibility_plan.dynamic_visible_ref_stride;
    const auto translucency_draws = std::span{visibility_plan.translucency_storage}.first(visibility_plan.translucency_count);
    const auto [dynamic_terrain_begin, dynamic_terrain_count] =
        instance_ranges[kInstanceTerrainBucket];
    const auto previous_instance_snapshot = !motion_history_reset && !view_input.camera_cut &&
        owned_view.previous_instances &&
        owned_view.previous_instances->device == impl_->device.Get() &&
        owned_view.previous_instances->scene.resource
            ? owned_view.previous_instances : nullptr;
    const auto coverage_bucket = [&](std::size_t bucket) {
        return bucket < kEnvironmentVisibilityBucketCount ? bucket - bucket % 3 : bucket;
    };
    const auto environment_pipeline = [&](std::size_t asset, bool shadow_draw) {
        if (impl_->geometry_material_domains[asset].binding_set != 0)
            return shadow_draw ? impl_->hero_shadow_pipeline.Get()
                : use_visibility ? impl_->hero_visibility_pipeline.Get() : impl_->hero_scene_pipeline.Get();
        const auto material = render_data::EnvironmentGeometryMaterialOrdinal(static_cast<std::uint32_t>(asset / 3));
        return shadow_draw
            ? impl_->environment_material_shadow_pipelines[material].Get()
            : (use_visibility ? impl_->EnvironmentVisibilityPipeline(asset / 3, false)
                              : impl_->environment_material_scene_pipelines[material].Get());
    };
    GeometryPasses static_geometry_passes{}, dynamic_geometry_passes{};
    std::array<std::uint32_t, kGpuVisibilityBucketCount> retest_geometry_passes{};
    auto retest_visibility_ranges = visibility_ranges;
    std::array<const GeometryPageGpu *, kGpuVisibilityBucketCount> bucket_pages{};
    std::array<ID3D12PipelineState *, kGpuVisibilityBucketCount> bucket_pipelines{};
    std::array<std::uint32_t, kGpuVisibilityBucketCount> bucket_mesh_ids{};
    const auto prepare_geometry_range = [&](GpuStaticVisibilityRange &range,
            const GeometryPageGpu &page, ID3D12PipelineState *pipeline,
            std::size_t stride, std::uint32_t output_begin, std::uint32_t mesh_id,
            std::span<std::uint32_t> passes, std::uint32_t ref_source,
            bool static_instances = false, bool source_absent = false,
            std::uint32_t material_binding_set = 0) -> Result {
        if (source_absent)
        {
            // Empty sources still need their own zeroed indirect commands on the GPU.
            range.flags = kVisibilityEmptySource | (static_instances ? kVisibilityStaticSource : 0u);
            return Result::Success();
        }
        range.index_count = page.index_count;
        range.meshlet_count = page.meshlet_count;
        const bool mesh_eligible = impl_->GeometryUsesMesh(pipeline, page, range.count);
        range.flags = mesh_eligible ? kVisibilityMeshEligible : 0u;
        for (std::uint32_t view = 0; view < passes.size(); ++view)
        {
            if (auto result = impl_->AddGeometryDrawRecord(frame_slot, page,
                    static_cast<std::uint32_t>(view * stride + output_begin), range.count,
                    render_data::kGeometryGpuSceneRefs | (mesh_eligible ? render_data::kGeometryMeshEligible : 0u) |
                        (static_instances ? render_data::kGeometryStaticInstances : 0u),
                    view, mesh_id, passes[view], material_binding_set); !result)
                return result;
            frame.geometry_draw_records_cpu[passes[view] >> 2].reserved1 = ref_source;
        }
        range.draw_record_base = passes[0] >> 2;
        return Result::Success();
    };
    for (std::size_t bucket = 0; bucket < kGpuVisibilityBucketCount; ++bucket)
    {
        const auto monster_bucket = bucket - kMonsterVisibilityBucketBegin;
        const auto page_slot = bucket < kEnvironmentVisibilityBucketCount ? static_cast<std::uint32_t>(bucket)
            : bucket == kArcherVisibilityBucket ? kArcherGeometryPage
            : monster_bucket < 6 ? kMonsterGeometryPage + static_cast<std::uint32_t>(monster_bucket)
            : kMonsterReducedGeometryPage + static_cast<std::uint32_t>(monster_bucket - 6);
        const bool selected_monster_lod = bucket >= kMonsterVisibilityBucketBegin + 6 &&
            dynamic_visibility_ranges[bucket].count != 0;
        const auto *page = selected_monster_lod ? impl_->FindGeometryPage(page_slot)
                                                : impl_->FindGeometryPageOrFallback(page_slot);
        if (!page)
            return Result::Failure(ErrorCode::InvalidState, "hs_renderer_d3d12", selected_monster_lod
                ? "Selected monster LOD has no resident page." : "Geometry bucket has no resident page or terminal fallback.");
        bucket_pages[bucket] = page;
        auto *pipeline = bucket < kEnvironmentVisibilityBucketCount ? environment_pipeline(bucket, false)
            : (use_visibility ? impl_->hero_visibility_pipeline.Get() : impl_->hero_scene_pipeline.Get());
        if (owned_view.translucency.AllocatedBytes() != 0 &&
            impl_->geometry_material_domains[bucket].translucent)
            pipeline = nullptr;
        const auto mesh_id = bucket < kEnvironmentVisibilityBucketCount
            ? static_cast<std::uint32_t>(render_data::EnvironmentMeshForOrdinal(static_cast<std::uint32_t>(bucket / 3)))
            : bucket == kArcherVisibilityBucket ? static_cast<std::uint32_t>(RenderMesh::Archer)
            : static_cast<std::uint32_t>(RenderMesh::MonsterMelee) +
                  static_cast<std::uint32_t>(monster_bucket < 6 ? monster_bucket : (monster_bucket - 6) / 2);
        bucket_pipelines[bucket] = pipeline;
        bucket_mesh_ids[bucket] = mesh_id;
        const bool static_source_absent = bucket >= kEnvironmentVisibilityBucketCount ||
            static_environment_ranges[bucket].second == 0;
        if (auto result = prepare_geometry_range(visibility_ranges[bucket], *page,
                pipeline, visible_ref_stride, static_output_begins[bucket], mesh_id,
                static_geometry_passes[bucket], 1u, true, static_source_absent,
                impl_->geometry_material_domains[bucket].binding_set); !result)
            return result;
        retest_visibility_ranges[bucket].begin = static_output_begins[bucket];
        if (auto result = prepare_geometry_range(retest_visibility_ranges[bucket], *page,
                pipeline, 0, static_output_begins[bucket], mesh_id,
                std::span{&retest_geometry_passes[bucket], 1}, 3u, true, static_source_absent,
                impl_->geometry_material_domains[bucket].binding_set); !result)
            return result;
    }
    const auto procedural_begin = std::ranges::find_if(
        render_instances, [&](const auto &source) {
            return source.mesh != RenderMesh::Archer && !is_environment_mesh(source.mesh) &&
                   !(source.mesh >= RenderMesh::MonsterMelee &&
                      source.mesh <= RenderMesh::BossFinal) &&
                   source.mesh != RenderMesh::EnemyProjectile &&
                   source.mesh != RenderMesh::Ground && source.mesh != RenderMesh::DirtPatch;
        });
    const std::size_t procedural_first = static_cast<std::size_t>(
        procedural_begin - render_instances.begin());
    const std::size_t procedural_count = render_instances.size() - procedural_first;
    std::array<std::uint32_t, 4> ground_geometry_passes{}, dynamic_terrain_geometry_passes{},
        procedural_geometry_passes{};
    const auto terrain_draw_material =
        (impl_->material_parameter_bases[kTerrainMaterialOrdinal] << 1) | 1u;
    auto *terrain_pipeline = use_visibility
        ? impl_->environment_material_visibility_pipelines[kTerrainMaterialOrdinal].Get()
        : impl_->environment_material_scene_pipelines[kTerrainMaterialOrdinal].Get();
    const auto prepare_builtin = [&](std::size_t begin, std::size_t count,
            bool static_instances, bool terrain, std::span<std::uint32_t, 4> passes) -> Result {
        if (count == 0) return Result::Success();
        for (std::uint32_t view = 0; view < passes.size(); ++view)
        {
            auto *pipeline = view == 0
                ? (terrain ? terrain_pipeline
                    : (use_visibility ? impl_->visibility_pipeline.Get() : impl_->scene_pipeline.Get()))
                : impl_->shadow_pipeline.Get();
            const auto flags = render_data::kGeometryGpuSceneRefs | render_data::kGeometryBuiltin |
                (static_instances ? render_data::kGeometryStaticInstances : 0u) |
                (impl_->GeometryUsesMesh(pipeline, impl_->procedural_geometry,
                    static_cast<std::uint32_t>(count)) ? render_data::kGeometryMeshEligible : 0u);
            if (auto result = impl_->AddGeometryDrawRecord(frame_slot,
                    impl_->procedural_geometry, static_cast<std::uint32_t>(begin),
                    static_cast<std::uint32_t>(count), flags, view,
                    terrain ? static_cast<std::uint32_t>(RenderMesh::Ground) : 0u,
                    passes[view]); !result) return result;
            frame.geometry_draw_records_cpu[passes[view] >> 2].reserved1 =
                static_instances ? 4u : 5u;
        }
        return Result::Success();
    };
    if (auto result = prepare_builtin(static_ground_range.first, static_ground_range.second,
            true, true, ground_geometry_passes); !result) return result;
    // Keep static shadow record indices independent of dynamic source membership.
    for (std::size_t bucket = 0; bucket < kGpuVisibilityBucketCount; ++bucket)
        if (auto result = prepare_geometry_range(dynamic_visibility_ranges[bucket], *bucket_pages[bucket],
                bucket_pipelines[bucket], dynamic_visible_ref_stride, dynamic_output_begins[bucket],
                bucket_mesh_ids[bucket], dynamic_geometry_passes[bucket], 2u, false,
                dynamic_visibility_ranges[bucket].count == 0,
                impl_->geometry_material_domains[bucket].binding_set); !result)
            return result;
    // Each family has one candidate owner. Its three records describe complete
    // resident cuts; aliasing fallback pages are deduplicated by the GPU.
    for (std::size_t family = 0; family < kEnvironmentMaterialNames.size(); ++family)
    {
        std::uint32_t epoch = 2166136261u;
        const auto hash = [&](std::uint32_t value) { epoch = (epoch ^ value) * 16777619u; };
        hash(static_cast<std::uint32_t>(family));
        for (std::size_t lod = 0; lod < 3; ++lod)
        {
            const auto &page = *bucket_pages[family * 3 + lod];
            hash(page.page_slot);
            hash(page.generation);
        }
        for (std::size_t lod = 0; lod < 3; ++lod)
        {
            const auto bucket = family * 3 + lod;
            visibility_ranges[bucket].flags |= kVisibilityLodFamily;
            dynamic_visibility_ranges[bucket].flags |= kVisibilityLodFamily;
            visibility_ranges[bucket].reserved = epoch;
            dynamic_visibility_ranges[bucket].reserved = epoch;
        }
    }
    std::uint32_t projectile_geometry_pass{};
    if (projectile_range.second != 0)
        if (auto result = impl_->AddGeometryDrawRecord(frame_slot,
                impl_->gel_projectile_geometry, static_cast<std::uint32_t>(projectile_range.first),
                static_cast<std::uint32_t>(projectile_range.second), render_data::kGeometryGpuSceneRefs |
                    (impl_->GeometryUsesMesh(impl_->slime_pipeline.Get(), impl_->gel_projectile_geometry,
                        static_cast<std::uint32_t>(projectile_range.second)) ? render_data::kGeometryMeshEligible : 0u),
                0, static_cast<std::uint32_t>(RenderMesh::EnemyProjectile), projectile_geometry_pass); !result)
            return result;
    if (auto result = prepare_builtin(dynamic_terrain_begin, dynamic_terrain_count,
            false, true, dynamic_terrain_geometry_passes); !result) return result;
    if (auto result = prepare_builtin(procedural_first, procedural_count,
            false, false, procedural_geometry_passes); !result) return result;
    const auto static_leaf_ref_count = static_draws.leaf_count;
    bool hlod_refs_changed{};
    const auto prepared_hlod_refs = impl_->PrepareHlodFrame(frame_slot,
        static_draw_refs, hlod_refs_changed);
    if (static_scene && impl_->static_gpu_scene && hlod_refs_changed)
        impl_->static_gpu_scene->refs_dirty = true;
    if (!prepared_hlod_refs) return prepared_hlod_refs;
    if (static_draw_refs.size() > std::numeric_limits<UINT>::max() ||
        static_draw_refs.size() > std::numeric_limits<std::size_t>::max() /
            sizeof(GpuStaticDrawRef))
        return Result::Failure(ErrorCode::InvalidArgument, "hs_renderer_d3d12",
            "Static draw reference overflow.");
    if (static_scene && impl_->static_gpu_scene &&
        (impl_->static_gpu_scene->refs_dirty || !impl_->static_gpu_scene->refs))
    {
        using RefTable = Impl::StaticGpuScene::RefTable;
        auto next = std::make_shared<RefTable>();
        next->cpu = std::make_shared<const std::vector<GpuStaticDrawRef>>(static_draw_refs);
        const auto bytes = std::max<std::size_t>(sizeof(GpuStaticDrawRef),
            static_draw_refs.size() * sizeof(GpuStaticDrawRef));
        D3D12MA::ALLOCATION_DESC allocation{};
        allocation.HeapType = D3D12_HEAP_TYPE_DEFAULT;
        if (auto created = impl_->CreateAllocation(next->storage, allocation,
                BufferDescription(bytes), D3D12_RESOURCE_STATE_COPY_DEST); !created) return created;
        allocation.HeapType = D3D12_HEAP_TYPE_UPLOAD;
        if (auto created = impl_->CreateAllocation(next->upload, allocation,
                BufferDescription(bytes), D3D12_RESOURCE_STATE_GENERIC_READ); !created) return created;
        void *mapped{};
        const D3D12_RANGE no_read{};
        const auto result = next->upload.resource->Map(0, &no_read, &mapped);
        if (FAILED(result)) return HResultFailure("Map static draw refs", result);
        std::memset(mapped, 0, bytes);
        if (!static_draw_refs.empty())
            std::memcpy(mapped, static_draw_refs.data(),
                static_draw_refs.size() * sizeof(GpuStaticDrawRef));
        next->upload.resource->Unmap(0, nullptr);
        if (impl_->static_gpu_scene->refs)
            impl_->static_gpu_scene->retired_refs.push_back(std::move(impl_->static_gpu_scene->refs));
        impl_->static_gpu_scene->refs = std::move(next);
        impl_->static_gpu_scene->refs_dirty = false;
    }
    if (static_scene && impl_->static_gpu_scene && impl_->static_gpu_scene->refs)
        if (auto certified = impl_->static_gpu_scene->refs->storage.EnsureNativeContract(
                impl_->device.Get()); !certified) return certified;
    if (use_visibility)
    {
        visibility_frame.Clear();
        std::uint32_t raster_cursor = 1;
        const auto add_raster_range = [&](std::uint32_t packed, std::uint32_t material) -> Result {
            if (packed == 0) return Result::Success();
            auto &record = frame.geometry_draw_records_cpu[packed >> 2];
            if (record.instance_count == 0) return Result::Success();
            if (record.instance_count >= UINT32_MAX - raster_cursor)
                return Result::Failure(ErrorCode::InvalidState, "hs_renderer_d3d12",
                                       "Visibility raster record ID capacity exceeded.");
            record.reserved2 = raster_cursor;
            visibility_frame.ranges_cpu.push_back({packed >> 2, raster_cursor,
                record.instance_count, material});
            raster_cursor += record.instance_count;
            return Result::Success();
        };
        for (std::size_t bucket = 0; bucket < kGpuVisibilityBucketCount; ++bucket)
        {
            std::uint32_t material = kDefaultSceneDrawMaterial | 1u;
            if (bucket < kEnvironmentVisibilityBucketCount)
            {
                material = (impl_->material_parameter_bases[render_data::EnvironmentGeometryMaterialOrdinal(static_cast<std::uint32_t>(bucket / 3))] << 1) | 1u;
            }
            for (const auto packed : {static_geometry_passes[bucket][0],
                    dynamic_geometry_passes[bucket][0], retest_geometry_passes[bucket]})
                if (auto result = add_raster_range(packed, material); !result) return result;
        }
        for (const auto packed : {ground_geometry_passes[0], dynamic_terrain_geometry_passes[0]})
            if (auto result = add_raster_range(packed, terrain_draw_material); !result) return result;
        if (auto result = add_raster_range(procedural_geometry_passes[0],
                kDefaultSceneDrawMaterial | 1u); !result) return result;
        for (std::size_t ordinal = 0; ordinal < cluster_inputs.size(); ++ordinal)
        {
            if (!cluster_active[ordinal] || !cluster_candidates[ordinal] || cluster_candidates[ordinal]->empty()) continue;
            const auto count = std::max<std::uint64_t>(
                static_cast<std::uint64_t>(cluster_candidates[ordinal]->size()) *
                    impl_->cluster_runtime->catalogs[ordinal].worst_cut_records,
                impl_->cluster_runtime->frames[frame_slot].cuts[ordinal].required_capacity);
            if (count > UINT32_MAX - raster_cursor)
                return Result::Failure(ErrorCode::InvalidState, "hs_renderer_d3d12", "Cluster raster record capacity overflows.");
            cluster_inputs[ordinal].constants.raster_record_base = raster_cursor;
            raster_cursor += static_cast<std::uint32_t>(count);
        }
        if (auto *hlod_view = impl_->ActiveHlodView(); hlod_view && hlod_view->frames[frame_slot].enabled)
            for (const auto &binding : hlod_view->frames[frame_slot].bindings)
                if ((binding.flags & kHlodProxyResident) != 0u)
                    if (auto result = add_raster_range(binding.geometry_record_id << 2u,
                        hlod_view->frames[frame_slot].buckets[binding.bucket_index].material_word); !result) return result;
        visibility_frame.raster_capacity = raster_cursor;
        visibility_frame.range_capacity = std::max<std::uint32_t>(1,
            static_cast<std::uint32_t>(visibility_frame.ranges_cpu.size()));
        if (auto result = EnsureVisibilityBuffers(impl_->device.Get(), impl_->allocator,
                visibility_frame); !result) return result;
    }
    const auto particle_spawn_prepare_start = stage_clock.Now();
    auto &frame_particle_spawns = owned_view.particle_spawn_scratch;
    CollectParticleSpawns(particle_spawns, effect_lines, typed_ribbons.sources, frame_particle_spawns);
    cpu_timings.particle_spawn_prepare_us = stage_clock.Since(particle_spawn_prepare_start);
    const auto archer_instance_count = archer_range.second;
    FrameUploadLayout frame_upload;
    if (auto planned = PlanFrameUpload({
            .instance_count = render_instances.size(),
            .entity_surface_bytes = entity_surface_frame.Bytes().size(),
            .particle_spawn_count = frame_particle_spawns.size(),
            .ground_spawns = typed_ground_spawns,
            .flash_spawn_count = typed_flash_spawns.size(),
            .owner_mesh_count = typed_mesh_spawns.size(),
            .ribbon_update_count = ribbon_updates.size(),
            .ribbon_output_count = ribbon_outputs.size(),
            .distortions = typed_distortions,
            .fresnel_count = typed_fresnels.size(),
            .archer_instance_count = archer_instance_count,
            .archer_bone_count = impl_->archer_bone_count,
            .dynamic_slot_count = impl_->dynamic_scene_slots.SlotCount()},
            frame_upload); !planned)
        return planned;
    if (frame_upload.required_upload_size > frame.upload_size)
    {
        std::size_t new_size = frame.upload_size;
        while (new_size < frame_upload.required_upload_size) new_size *= 2;
        frame.upload.resource->Unmap(0, nullptr);
        frame.mapped = nullptr;
        frame.upload.Reset();
        D3D12MA::ALLOCATION_DESC upload_allocation{};
        upload_allocation.HeapType = D3D12_HEAP_TYPE_UPLOAD;
        if (auto result = impl_->CreateAllocation(
                frame.upload, upload_allocation, BufferDescription(new_size),
                D3D12_RESOURCE_STATE_GENERIC_READ);
            !result)
        {
            return result;
        }
        D3D12_RANGE no_read{};
        const auto mapped = frame.upload.resource->Map(
            0, &no_read, reinterpret_cast<void **>(&frame.mapped));
        if (FAILED(mapped)) return HResultFailure("Map grown frame upload", mapped);
        frame.upload_size = new_size;
    }
    if (!ribbon_updates.empty()) std::memcpy(frame.mapped + frame_upload.ribbon_update_offset, ribbon_updates.data(), ribbon_updates.size_bytes());
    if (!ribbon_outputs.empty()) std::memcpy(frame.mapped + frame_upload.ribbon_output_offset, ribbon_outputs.data(), ribbon_outputs.size_bytes());
    // Trailing metadata record consumed only by HZB lookup. The preceding
    // bucket records and their 32-byte stride remain unchanged. Target/DRS
    // changes invalidate previous HZB before this producer layout is reused.
    const GpuStaticVisibilityRange hzb_metadata{
        owned_view.targets.hzb_layout.levels[0].width, owned_view.targets.hzb_layout.levels[0].height,
        owned_view.targets.hzb_layout.count,
        owned_view.targets.hzb_layout.elements <= UINT32_MAX
            ? static_cast<std::uint32_t>(owned_view.targets.hzb_layout.elements) : 0u};
    visibility_ranges.back() = hzb_metadata;
    dynamic_visibility_ranges.back() = hzb_metadata;
    retest_visibility_ranges.back() = hzb_metadata;
    std::memcpy(frame.mapped + frame_upload.visibility_range_offset, visibility_ranges.data(),
                sizeof(visibility_ranges));
    std::memcpy(frame.mapped + frame_upload.dynamic_visibility_range_offset,
                dynamic_visibility_ranges.data(),
                sizeof(dynamic_visibility_ranges));
    std::memcpy(frame.mapped + frame_upload.retest_visibility_range_offset,
                retest_visibility_ranges.data(), sizeof(retest_visibility_ranges));
#if defined(HS_DEVELOPMENT_TOOLS)
    frame.visibility_range_offset = frame_upload.visibility_range_offset;
#endif
    D3D12MA::ALLOCATION_DESC visibility_allocation{};
    visibility_allocation.HeapType = D3D12_HEAP_TYPE_DEFAULT;
    if (!frame.static_visible_refs.resource ||
        frame.static_visible_capacity < visibility_plan.visible_ref_capacity)
    {
        frame.static_visible_refs.Reset();
        frame.static_visible_capacity = visibility_plan.visible_ref_capacity;
        if (auto created = impl_->CreateAllocation(
                frame.static_visible_refs, visibility_allocation,
                BufferDescription(frame.static_visible_capacity * sizeof(GpuStaticDrawRef),
                                  D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS),
                D3D12_RESOURCE_STATE_UNORDERED_ACCESS); !created)
            return created;
    }
    constexpr auto visibility_argument_bytes = kGpuVisibilityBucketCount *
        kGpuVisibilityViewCount * kGeometryArgumentStride;
    if (!frame.static_draw_args.resource || ResourceWidth(frame.static_draw_args) < visibility_argument_bytes)
    {
        frame.static_draw_args.Reset();
        if (auto created = impl_->CreateAllocation(
                frame.static_draw_args, visibility_allocation,
                BufferDescription(visibility_argument_bytes,
                                  D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS),
                D3D12_RESOURCE_STATE_UNORDERED_ACCESS); !created)
            return created;
    }
    if (!frame.dynamic_visible_refs.resource ||
        frame.dynamic_visible_capacity < visibility_plan.dynamic_visible_ref_capacity)
    {
        frame.dynamic_visible_refs.Reset();
        // Match the existing heap granularity so one extra ref does not replace the bank or its graph shape.
        constexpr auto refs_per_allocation = D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT / sizeof(GpuStaticDrawRef);
        frame.dynamic_visible_capacity = std::min<std::size_t>(UINT32_MAX,
            (visibility_plan.dynamic_visible_ref_capacity + refs_per_allocation - 1) / refs_per_allocation * refs_per_allocation);
        if (auto created = impl_->CreateAllocation(
                frame.dynamic_visible_refs, visibility_allocation,
                BufferDescription(
                    frame.dynamic_visible_capacity * sizeof(GpuStaticDrawRef),
                    D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS),
                D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            !created)
            return created;
    }
    if (!frame.dynamic_draw_args.resource || ResourceWidth(frame.dynamic_draw_args) < visibility_argument_bytes)
    {
        frame.dynamic_draw_args.Reset();
        if (auto created = impl_->CreateAllocation(
                frame.dynamic_draw_args, visibility_allocation,
                BufferDescription(visibility_argument_bytes,
                                  D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS),
                D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            !created)
            return created;
    }
    const auto retest_ref_capacity = std::max<std::size_t>(visible_ref_count, 1);
    const auto ensure_visibility_refs =
        [&](AllocationResource &resource, std::size_t &capacity) -> Result {
            if (resource.resource && capacity >= retest_ref_capacity)
                return Result::Success();
            resource.Reset();
            capacity = retest_ref_capacity;
            return impl_->CreateAllocation(
                resource, visibility_allocation,
                BufferDescription(capacity * sizeof(GpuStaticDrawRef),
                                  D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS),
                D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        };
    if (auto created = ensure_visibility_refs(
            frame.static_rejected_refs, frame.static_rejected_capacity);
        !created)
        return created;
    if (auto created = ensure_visibility_refs(
            frame.static_retest_refs, frame.static_retest_capacity);
        !created)
        return created;
    constexpr auto retest_argument_bytes =
        kGpuVisibilityBucketCount * kGeometryArgumentStride;
    const auto ensure_visibility_args = [&](AllocationResource &resource) -> Result {
        if (resource.resource && ResourceWidth(resource) >= retest_argument_bytes)
            return Result::Success();
        resource.Reset();
        return impl_->CreateAllocation(
            resource, visibility_allocation,
            BufferDescription(retest_argument_bytes,
                              D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS),
            D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    };
    if (auto created = ensure_visibility_args(frame.static_rejected_args); !created)
        return created;
    if (auto created = ensure_visibility_args(frame.static_retest_args); !created)
        return created;
    const auto chunk_groups = [](const auto &ranges) {
        std::uint32_t groups = 1;
        for (std::size_t bucket = 0; bucket < kGpuVisibilityBucketCount; ++bucket)
            groups = std::max(groups, (ranges[bucket].count + HS_VISIBILITY_GROUP_SIZE - 1u) / HS_VISIBILITY_GROUP_SIZE);
        return groups;
    };
    const auto static_chunk_groups = chunk_groups(visibility_ranges);
    const auto dynamic_chunk_groups = chunk_groups(dynamic_visibility_ranges);
    const auto chunk_count_bytes = std::size_t{32} * kGpuVisibilityBucketCount *
        kGpuVisibilityViewCount * std::max(static_chunk_groups, dynamic_chunk_groups);
    if (!frame.static_visibility_chunks.resource ||
        ResourceWidth(frame.static_visibility_chunks) < chunk_count_bytes)
    {
        frame.static_visibility_chunks.Reset();
        if (auto created = impl_->CreateAllocation(
                frame.static_visibility_chunks, visibility_allocation,
                BufferDescription(chunk_count_bytes, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS),
                D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            !created)
            return created;
    }
    DevToolsDebugCommand devtools_command;
    cpu_timings.scene_prepare_us = early_scene_prepare_us + stage_clock.Stage();
    const bool redraw_ui = !owned_view.ui_draw_content[frame_slot] ||
        owned_view.ui_draw_content[frame_slot] != frame_input.ui_draw_content;
    if (redraw_ui)
        if (auto result = impl_->PrepareUiDraw(owned_view, frame_slot, frame_input.ui_draw_content); !result)
            return result;
    cpu_timings.ui_us = stage_clock.Stage();
    const auto instance_count = render_instances.size();

    FrameConstants host_constants{};
    auto *constants = &host_constants;
    auto &next_draw_instances = frame.next_draw_instances_scratch;
    next_draw_instances.resize(instance_count);
    const auto typed_vfx_upload_start = stage_clock.Now();
    impl_->ground_ring_scratch.resize(typed_ground_spawns.size());
    auto *gpu_fresnels = reinterpret_cast<GpuFresnelShell *>(frame.mapped + frame_upload.fresnel_data_offset);
    struct FresnelDraw
    {
        std::size_t instance_index{};
        std::size_t asset_index{};
        std::size_t command_index{};
        bool archer{};
        std::uint16_t lod{};
        std::uint32_t geometry_pass{};
    };
    std::vector<FresnelDraw> fresnel_draws;
    fresnel_draws.reserve(typed_fresnels.size());
    // Immutable typed payloads were admitted by PrepareFramePayload before any view submission.
    for (std::size_t index = 0; index < typed_fresnels.size(); ++index)
    {
        const auto &source = typed_fresnels[index];
        const auto &recipe = impl_->config.vfx_fresnel_recipes.Rows()[source.recipe_index];
        const bool player = recipe.kind == VfxFresnelShellKind::PlayerInvulnerable;
        const auto *match = prepared_scene.instance_lookup.Find(source.render_instance_id);
        if (!match || !(player ? match->mesh == RenderMesh::Archer :
                match->mesh >= RenderMesh::BossFiveMinute && match->mesh <= RenderMesh::BossFinal)) continue;
        const auto instance_index = static_cast<std::size_t>(match - render_instances.data());
        if (instance_index >= ordered_monster_lods.size() || ordered_monster_lods[instance_index] >= 3u)
            return Result::Failure(ErrorCode::InvalidState, "hs_renderer_d3d12",
                "Fresnel owner has no valid selected LOD.");
        const auto lod = ordered_monster_lods[instance_index];
        const auto asset_index = player ? 0 : static_cast<std::size_t>(match->mesh) -
            static_cast<std::size_t>(RenderMesh::MonsterMelee);
        auto &fresnel = gpu_fresnels[index];
        fresnel.current_transform = source.current_transform;
        fresnel.previous_transform = source.previous_transform;
        fresnel.color = {recipe.color.x, recipe.color.y, recipe.color.z, recipe.color.w};
        fresnel.geometry = {source.footprint_radius, source.source_progress,
                           source.elapsed_seconds, recipe.hdr};
        fresnel.motion = {recipe.motion_rate_hz, recipe.motion_amplitude,
                         recipe.motion_inset_fraction, recipe.rotation_hz};
        fresnel.signature = {recipe.fresnel_power, recipe.noise_amount, 0.0f, 0.0f};
        fresnel.metadata = {static_cast<std::uint32_t>(recipe.kind), recipe.sector_count,
                           recipe.end_crack, recipe.gradient_row};
        fresnel.identity = {static_cast<std::uint32_t>(source.render_instance_id),
                           static_cast<std::uint32_t>(source.render_instance_id >> 32),
                           static_cast<std::uint32_t>(source.stable_id),
                           static_cast<std::uint32_t>(source.stable_id >> 32)};
        std::uint32_t geometry_pass{};
        const GeometryPageGpu &page = player ? impl_->archer_geometry
            : lod == 0 ? static_cast<const GeometryPageGpu &>(impl_->monster_assets[asset_index])
            : impl_->monster_reduced_geometry[asset_index][lod - 1u];
        if (auto result = impl_->AddGeometryDrawRecord(frame_slot, page,
                static_cast<std::uint32_t>(instance_index), 1, render_data::kGeometryGpuSceneRefs, 0,
                static_cast<std::uint32_t>(render_instances[instance_index].mesh), geometry_pass,
                impl_->geometry_material_domains[player ? kArcherVisibilityBucket :
                    kMonsterVisibilityBucketBegin + asset_index].binding_set); !result)
            return result;
        fresnel_draws.push_back({instance_index, asset_index, index, player, lod, geometry_pass});
    }
    const auto flash_count = static_cast<std::uint32_t>(typed_flash_spawns.size());
    const auto flash_add_count = static_cast<std::uint32_t>(prepared_scene.additive_flash_count);
    const std::span ground_gaps{reinterpret_cast<float *>(frame.mapped + frame_upload.ground_gap_offset),
        std::max<std::size_t>(frame_upload.ground_gap_count, 1)};
    TypedVfxCounts typed_vfx;
    if (auto written = WriteTypedVfxCommands({
            .meshes = typed_mesh_spawns,
            .mesh_recipes = impl_->config.vfx_mesh_recipes.Rows(),
            .mesh_transverse_radii = impl_->vfx_mesh_transverse_radii,
            .mesh_longitudinal_bounds = impl_->vfx_mesh_longitudinal_bounds,
            .interpolation = interpolation,
            .flashes = typed_flash_spawns,
            .additive_flash_count = flash_add_count,
            .ground = typed_ground_spawns,
            .ground_gap_angles = frame_input.vfx.ground_gap_angles,
            .mesh_destination = {reinterpret_cast<GpuParticleSpawnCommand *>(frame.mapped + frame_upload.owner_mesh_data_offset),
                typed_mesh_spawns.size()},
            .flash_destination = {reinterpret_cast<GpuParticleSpawnCommand *>(frame.mapped + frame_upload.flash_data_offset),
                typed_flash_spawns.size()},
            .ground_scratch = impl_->ground_ring_scratch,
            .ground_destination = {reinterpret_cast<GpuParticleSpawnCommand *>(frame.mapped + frame_upload.ground_ring_data_offset),
                typed_ground_spawns.size()},
            .gaps = ground_gaps,
        }, typed_vfx); !written)
        return written;
    constexpr auto particle_capacity = kParticleCount;
    cpu_timings.typed_vfx_upload_prepare_us = stage_clock.Since(typed_vfx_upload_start);
    const auto particle_upload_start = stage_clock.Now();
    const auto particle_upload = PackParticleSpawns({
        .spawns = frame_particle_spawns,
        .stateful_target = stateful_target,
        .native_display_tick = native_display_tick,
        .destination = {reinterpret_cast<GpuParticleSpawnCommand *>(frame.mapped + frame_upload.particle_spawn_data_offset),
            std::max<std::size_t>(frame_particle_spawns.size(), 1)},
        .owners = {reinterpret_cast<std::uint32_t *>(frame.mapped + frame_upload.particle_owner_data_offset), particle_capacity},
    });
    cpu_timings.particle_upload_prepare_us = stage_clock.Since(particle_upload_start);
    const auto particle_delta_ticks =
        impl_->particles_initialized && stateful_target > impl_->last_particle_tick
            ? stateful_target - impl_->last_particle_tick
            : 0;
    const auto view =
        DirectX::XMMatrixLookAtLH(eye, target, camera_up);
    const bool grid_aa_disabled = impl_->config.grid_floor_probe &&
                                  impl_->config.grid_floor_disable_aa;
    const bool temporal_enabled = impl_->config.temporal_reconstruction &&
                                  !grid_aa_disabled;
    const bool use_sr_reconstruction = temporal_enabled && owned_view.reconstruction_provider &&
                          owned_view.reconstruction_provider->Initialized();
    const bool use_native_reconstruction = use_sr_reconstruction;
    const auto projection = DirectX::XMMatrixPerspectiveFovLH(
        vertical_fov_radians,
        static_cast<float>(owned_view.render_width) / static_cast<float>(owned_view.render_height), far_plane,
        near_plane);
    DirectX::XMFLOAT2 jitter{};
    if (auto selected = SelectViewJitter({
            .provider = use_sr_reconstruction ? owned_view.reconstruction_provider.get() : nullptr,
            .render_active = owned_view.state.render_active, .frame_number = owned_view.frame_number,
            .width = owned_view.width, .render_width = owned_view.render_width,
            .render_height = owned_view.render_height, .temporal = temporal_enabled}, jitter); !selected)
        return selected;
    const auto jitter_translation = DirectX::XMMatrixTranslation(jitter.x, jitter.y, 0.0f);
    const auto clip_matrix = view * projection * jitter_translation;
    const auto camera_relative_view = DirectX::XMMatrixTranslationFromVector(eye) * view;
    const auto camera_relative_clip = DirectX::XMMatrixTranslationFromVector(eye) * clip_matrix;
#if defined(HS_DEVELOPMENT_TOOLS)
    if (show_devtools)
    {
        DevToolsPanelInputs panel{.devtools = devtools, .graph = impl_->graph, .allocator = *impl_->allocator,
            .tick = snapshot.header.tick, .checksum = snapshot.header.checksum,
            .instance_count = snapshot.instances.size(),
            .ui_model_count = frame_input.ui_draw_content->models.size(),
            .particle_count = impl_->last_particle_count,
            .particle_capacity = kParticleCount * std::clamp(impl_->config.particle_percentage, 50u, 100u) / 100u};
        DirectX::XMStoreFloat4x4(&panel.label_view_projection, view * projection);
        devtools_command = DrawDevToolsPanel(panel, preview_edit);
    }
    auto *const imgui_draw_data = show_devtools ? ImGui::GetDrawData() : nullptr;
#endif
    DirectX::XMStoreFloat4x4(&constants->view_projection,
                             DirectX::XMMatrixTranspose(clip_matrix));
    constants->previous_view_projection = (owned_view.temporal_history_valid || owned_view.hzb_history_valid)
        ? owned_view.previous_view_projection : constants->view_projection;
    DirectX::XMFLOAT3 current_temporal_eye{};
    DirectX::XMStoreFloat3(&current_temporal_eye, eye);
    const auto camera_delta = std::hypot(
        double(current_temporal_eye.x) - owned_view.temporal_previous_eye.x,
        double(current_temporal_eye.y) - owned_view.temporal_previous_eye.y,
        double(current_temporal_eye.z) - owned_view.temporal_previous_eye.z);
    if ((owned_view.temporal_history_valid || owned_view.hzb_history_valid) &&
        (camera_delta > std::max(2.0f, camera_distance * 0.25f) ||
         std::abs(vertical_fov - owned_view.temporal_previous_fov) > 1.0f))
    {
        owned_view.temporal_history_valid = false;
        owned_view.hzb_history_valid = false;
    }
    constants->temporal_options = {temporal_enabled ? 1.0f : 0.0f,
                                   owned_view.temporal_history_valid ? 1.0f : 0.0f,
                                   far_plane, near_plane};
    DirectX::XMStoreFloat4x4(&constants->inverse_view_projection,
        DirectX::XMMatrixInverse(nullptr, camera_relative_clip));
    const auto camera_relative_inverse_view_projection = constants->inverse_view_projection;
    DirectX::XMStoreFloat4x4(&constants->current_unjittered_view_projection, view * projection);
    if (owned_view.temporal_history_valid || owned_view.hzb_history_valid)
        constants->previous_unjittered_view_projection = owned_view.previous_unjittered_view_projection;
    else constants->previous_unjittered_view_projection = constants->current_unjittered_view_projection;
    constants->previous_instance_unjittered_view_projection = previous_instance_snapshot
        ? owned_view.previous_unjittered_view_projection : constants->current_unjittered_view_projection;
    constants->surface_view_origin = {current_temporal_eye.x, current_temporal_eye.y,
        current_temporal_eye.z, (owned_view.temporal_history_valid || owned_view.hzb_history_valid) ? 1.0f : 0.0f};
    constants->surface_jitter_uv = {jitter.x * 0.5f, -jitter.y * 0.5f,
        owned_view.temporal_history_valid ? owned_view.previous_jitter_uv.x : jitter.x * 0.5f,
        owned_view.temporal_history_valid ? owned_view.previous_jitter_uv.y : -jitter.y * 0.5f};
    // LOD is measured in output pixels, independent of temporal jitter and
    // internal render scale. View columns provide the world-to-view basis.
    DirectX::XMFLOAT4X4 lod_view{}, lod_projection{};
    DirectX::XMStoreFloat4x4(&lod_view, view);
    DirectX::XMStoreFloat4x4(&lod_projection, projection);
    constants->lod_view_right = {lod_view._11, lod_view._21, lod_view._31, 0};
    constants->lod_view_up = {lod_view._12, lod_view._22, lod_view._32, 0};
    constants->lod_view_forward = {lod_view._13, lod_view._23, lod_view._33, 0};
    const auto lod_shadow_pixels = static_cast<float>(CsmShadowResolution(impl_->config.shadow_resolution));
    const auto shadow_distance = impl_->config.shadow_distance_m;
    const std::array cascade_extents{shadow_distance * kShadowCascadeExtentRatios[0],
                                    shadow_distance * kShadowCascadeExtentRatios[1],
                                    shadow_distance * kShadowCascadeExtentRatios[2]};
    constants->lod_projection = {
        0.5f * std::max(owned_view.width * std::abs(lod_projection._11),
                        owned_view.height * std::abs(lod_projection._22)),
        lod_shadow_pixels / cascade_extents[0], lod_shadow_pixels / cascade_extents[1],
        lod_shadow_pixels / cascade_extents[2]};
    constants->lod_options = {impl_->QualityProfileFor(impl_->config.geometry_quality).geometry_screen_error_px,
                             0.15f, 0.1f, 0.0f};
    if (new_session) ++owned_view.lod_session_epoch;
    constants->lod_clock = {static_cast<UINT>(owned_view.frame_number + 1),
        owned_view.lod_session_epoch,
        (owned_view.temporal_history_valid || owned_view.hzb_history_valid) ? 1u : 0u,
        (impl_->config.grid_floor_probe ? HS_FRAME_GRID_FLOOR_PROBE : 0u) |
            (grid_aa_disabled ? HS_FRAME_GRID_AA_DISABLED : 0u)};
    impl_->FillMaterialFrameConstants(*constants);
    constants->output_size = {static_cast<float>(owned_view.width), static_cast<float>(owned_view.height),
                             1.0f / owned_view.width, 1.0f / owned_view.height};
    constants->post_options = {impl_->config.bloom_strength, 0.0f,
                              impl_->config.color_grading ? 1.0f : 0.0f, impl_->config.sharpening};
    constants->display_options = {owned_view.display_state.hdr_active ? 1.0f : 0.0f,
        owned_view.display_state.paper_white_nits, owned_view.display_state.peak_nits, 0};
#if defined(HS_DEVELOPMENT_TOOLS)
    constants->display_options.w = imgui_draw_data && !impl_->sdk_presentation.IsEnabled() ? 1.0f : 0.0f;
#endif
    DirectX::XMStoreFloat4x4(&constants->inverse_unjittered_view_projection,
                            DirectX::XMMatrixInverse(nullptr, view * projection));
    owned_view.sdk_camera = MakeSdkCamera({.view = view, .projection = projection, .previous = owned_view.sdk_camera,
        .current_unjittered_view_projection = constants->current_unjittered_view_projection,
        .previous_unjittered_view_projection = constants->previous_unjittered_view_projection,
        .position = current_temporal_eye,
        .jitter_pixels = {constants->surface_jitter_uv.x * owned_view.render_width,
                          constants->surface_jitter_uv.y * owned_view.render_height},
        .near_plane = near_plane, .far_plane = far_plane, .vertical_fov_radians = vertical_fov_radians,
        .delta_seconds = view_delta_seconds, .reset_history = !owned_view.temporal_history_valid || new_session});
    if (impl_->native_input_phase == NativeInputPhase::Idle)
        owned_view.sdk_frame_identity = {impl_->active_render_package_id, impl_->active_render_package_id, 0};
    DirectX::XMStoreFloat4(&constants->camera_time, eye);
    constants->camera_time.w =
        static_cast<float>(snapshot.header.simulation_time.count()) / 1'000'000'000.0f;
    const LightView light = primary_sun ? *primary_sun : LightView{{-0.4f, -0.8f, 0.3f}, 0, {1, 1, 1}};
    constants->light_direction_intensity = {light.direction.x, light.direction.y,
                                             light.direction.z, light.quantity / kRgbReferenceLumensPerWatt};
    constants->light_color = {light.color.x, light.color.y, light.color.z, 1.0f};
    constants->screen_size = {
        static_cast<float>(owned_view.render_width), static_cast<float>(owned_view.render_height),
        1.0f / static_cast<float>(owned_view.render_width),
        1.0f / static_cast<float>(owned_view.render_height)};
    DirectX::XMFLOAT3 camera_forward;
    DirectX::XMStoreFloat3(&camera_forward, direction);
    constants->camera_forward_softness = {camera_forward.x, camera_forward.y,
                                          camera_forward.z, 0.35f};
    // Numeric VFX budgets use the current four-tier graphics intent. Individual
    // output min-quality admission remains in the typed command adapters.
    const auto local_vfx_prepare_start = stage_clock.Now();
    const auto vfx_graphics_quality = impl_->last_applied_graphics_request_available
        ? impl_->last_applied_graphics_request.particle_quality : impl_->config.requested_graphics
            ? impl_->config.requested_graphics->particle_quality : impl_->config.vfx_quality == VfxQuality::Low
                ? GraphicsQuality::Low : impl_->config.vfx_quality == VfxQuality::Medium
                    ? GraphicsQuality::Medium : GraphicsQuality::High;
    const auto &vfx_quality_profile = impl_->QualityProfileFor(vfx_graphics_quality);
    const float vfx_tangent_y = std::tan(vertical_fov_radians * .5f);
    const float vfx_tangent_x = vfx_tangent_y * static_cast<float>(owned_view.render_width) / owned_view.render_height;
    const VfxViewCull vfx_cull{
        .view = view,
        .near_plane = near_plane,
        .far_plane = far_plane,
        .tangent_x = vfx_tangent_x,
        .tangent_y = vfx_tangent_y,
        .plane_x_scale = std::sqrt(1.0f + vfx_tangent_x * vfx_tangent_x),
        .plane_y_scale = std::sqrt(1.0f + vfx_tangent_y * vfx_tangent_y),
    };
    AppendVfxLights({
            .cull = vfx_cull,
            .sources = typed_lights,
            .scene_lights = frame_lights,
            .limit = static_cast<UINT>(std::floor(impl_->config.vfx_light_count *
                vfx_quality_profile.vfx_light_fraction)),
            .revision = owned_view.frame_number + 1,
        }, prepared_scene.light_candidates, owned_frame_lights, transient_light_ids);
    if (!owned_frame_lights.empty()) frame_lights = owned_frame_lights;
    const auto distortion_count = WriteVfxDistortions({
            .cull = vfx_cull,
            .sources = typed_distortions,
            .gap_angles = frame_input.vfx.distortion_gap_angles,
            .limit = static_cast<UINT>(std::floor(kMaxDistortions * vfx_quality_profile.vfx_distortion_fraction)),
            .coverage_limit = impl_->config.distortion_coverage * vfx_quality_profile.vfx_distortion_fraction,
            .destination = {reinterpret_cast<GpuDistortion *>(frame.mapped + frame_upload.distortion_data_offset), kMaxDistortions},
            .gaps = ground_gaps,
        }, prepared_scene.distortion_candidates, typed_vfx.gap_write_index);
    constants->vfx_decal_count = {WriteVfxDecals({
            .cull = vfx_cull,
            .sources = typed_decals,
            .limit = static_cast<UINT>(std::floor(kMaxDecals * vfx_quality_profile.vfx_decal_fraction)),
            .destination = {reinterpret_cast<GpuDecal *>(frame.mapped + frame_upload.decal_data_offset), kMaxDecals},
        }), 0, 0, 0};
    cpu_timings.local_vfx_prepare_us = stage_clock.Since(local_vfx_prepare_start);
    bool cascades_prepared = false;
    const auto prepare_cascades = [&] {
        if (cascades_prepared) return;
        const auto base_shadow = CsmShadowResolution(impl_->config.shadow_resolution);
        constants->shadow_atlas_texel_size = {1.0f / float(base_shadow * 2u), 1.0f / float(base_shadow * 2u), float(base_shadow * 2u), float(impl_->QualityProfileFor(impl_->config.shadow_quality).shadow_filter_samples)};
        DirectX::XMFLOAT3 local_target;
        DirectX::XMStoreFloat3(&local_target,target);
        CascadedShadowViewFacts facts;
        (void)PrepareCascadedShadowViewFacts({light.direction.x,light.direction.y,light.direction.z},
            local_target,shadow_distance,base_shadow,facts);
        for (std::size_t cascade = 0; cascade < 3; ++cascade)
        {
            constants->shadow_view_projection[cascade]=facts.projections[cascade];
            constants->shadow_atlas_scale_offset[cascade] = {0.5f, 0.5f, cascade == 1 ? 0.5f : 0.0f, cascade == 2 ? 0.5f : 0.0f};
        }
        cascades_prepared = true;
    };
    for (std::size_t asset = 0; asset < impl_->monster_assets.size(); ++asset)
    {
        const auto &monster = impl_->monster_assets[asset];
        constants->monster_asset_meta[asset] = {monster.skin_offset, monster.bone_count, 0, 0};
        for (std::size_t clip = 0; clip < monster.clip_meta.size(); ++clip)
            constants->monster_clip_meta[asset][clip] = monster.clip_meta[clip];
    }
    ArcherPoseLookup archer_pose{.ordered_source_indices = ordered_source_indices,
        .original_source_ordinals = prepared_scene.original_source_ordinals, .poses_by_source = pose_by_source};
    if (const auto source = std::ranges::find(snapshot.instances, RenderMesh::Archer,
                                             &RenderInstance::mesh);
        source != snapshot.instances.end())
    {
        const auto source_index = static_cast<std::uint32_t>(source - snapshot.instances.begin());
        if (const auto *selected = pose_by_source[source_index]) archer_pose.fallback = *selected;
    }
    const auto palette_prepare_start = stage_clock.Now();
    ArcherPalettes archer_palettes;
    if (auto prepared = PrepareArcherPalettes({
            .clips = impl_->archer_clips, .transforms = impl_->archer_transforms,
            .packed_transforms = impl_->archer_packed_transforms, .parents = impl_->archer_parents,
            .inverse_bind_matrices = impl_->archer_inverse_bind_matrices,
            .upper_body_weights = impl_->archer_upper_body_weights,
            .support_vertices = impl_->archer_support_vertices,
            .compiled_animation = impl_->archer_compiled_animation,
            .named_packed_transforms = impl_->archer_named_packed_transforms,
            .named_animations = impl_->archer_named_animations,
            .bone_count = impl_->archer_bone_count, .ground_offset = impl_->archer_ground_offset,
            .poses = archer_pose, .instances = render_instances,
            .first = archer_range.first, .count = archer_instance_count,
            .destination = {frame.mapped + frame_upload.archer_palette_data_offset, frame_upload.archer_palette_bytes}},
            impl_->prepared_archer_palettes, archer_palettes); !prepared)
        return prepared;
    cpu_timings.palette_prepare_us = stage_clock.Since(palette_prepare_start);
    constants->render_options = {
        static_cast<float>(particle_capacity), impl_->config.bloom ? 1.0f : 0.0f,
        0.0f,
        static_cast<float>(particle_delta_ticks) / 60.0f};
    constants->authored_particle_clock = {static_cast<std::uint32_t>(stateful_target), 0, 0, 0};
    constants->particle_options = {particle_capacity, particle_upload.spawn_count,
                                   particle_upload.particle_count,
                                   impl_->archer_material_count};
    constants->particle_terrain = {std::max(0.0f, impl_->terrain_frame_meadow_upper[frame_slot]), 0.0f, 0.0f,
        std::bit_cast<float>(impl_->terrain_frame_has_meadow[frame_slot] ? impl_->terrain_frame_section_counts[frame_slot] : 0u)};
    const auto monster_begin = instance_ranges[kInstanceMonsterBucketBegin].first;
    const auto grass_contact = WriteGrassContactConstants({
        .player = archer_instance_count ? &render_instances[archer_range.first] : nullptr,
        .monsters = std::span(render_instances).subspan(monster_begin,
            instance_ranges[kInstanceProjectileBucket].first - monster_begin),
        .previous_benders = owned_view.previous_grass_benders, .previous_state = owned_view.previous_grass_state,
        .previous_reset = new_session || view_input.camera_cut || !previous_instance_snapshot ||
            constants->surface_view_origin.w < 0.5f || (static_scene && scene_lease_changed),
        .ripples = snapshot.ripples, .simulation_time = snapshot.header.simulation_time,
        .contact_time = impl_->contact_time, .contact_position = impl_->contact_position,
        .player_ground_offset = impl_->archer_ground_offset,
        .new_session = scene_new_session, .main_view = view_input.id == kMainRenderViewId}, *constants);
    const auto skin_prepare_start = stage_clock.Now();
    constants->skin_cache_options = {};
    SkinVertexRanges skin_vertex_ranges;
    auto *previous_skin_frame = !motion_history_reset && !view_input.camera_cut
        ? owned_view.previous_skin_deformation.get() : nullptr;
    const bool previous_skin_frame_valid = previous_skin_frame && previous_skin_frame->skin_cache_valid &&
        previous_skin_frame->skin_cache_vertices.resource;
    const auto previous_skin_vertex_stride = previous_skin_frame_valid
        ? previous_skin_frame->vertex_stride : SkinVertexRanges::kVertexBytes;
    auto &dynamic_skin = frame.dynamic_skin_scratch;
    const SkinCullInputs skin_cull{.views = canonical_frame.views, .sun_direction = light.direction,
        .shadow_distance = shadow_distance,
        .csm_resolution = CsmShadowResolution(impl_->config.shadow_resolution),
        .local_shadow_consumers = prepared_scene.local_shadow_consumers};
    if (auto prepared = PrepareDynamicSkins({
            .instances = render_instances, .ordered_source_indices = ordered_source_indices,
            .original_source_ordinals = prepared_scene.original_source_ordinals,
            .ordered_lods = ordered_monster_lods, .attachment_ids = prepared_scene.skin_attachment_ids,
            .poses_by_source = pose_by_source, .archer_pose = archer_pose,
            .terrain_sections = prepared_scene.dynamic_terrain,
            .static_terrain_section_count = impl_->static_terrain_source_indices.size(),
            .monster_assets = impl_->monster_assets, .monster_reduced_geometry = impl_->monster_reduced_geometry,
            .archer_geometry = impl_->archer_geometry,
            .environment_variant_radii = impl_->environment_variant_radii,
            .archer_ground_offset = impl_->archer_ground_offset,
            .previous_ranges = previous_skin_frame_valid ? &previous_skin_frame->vertex_ranges : nullptr,
            .previous_vertex_stride = previous_skin_vertex_stride,
            .previous_vertex_bytes = previous_skin_frame_valid
                ? ResourceWidth(previous_skin_frame->skin_cache_vertices) : 0u,
            .history_reset = motion_history_reset,
            .non_view_consumer = !active_hero_volumes.empty() ||
                !prepared_scene.monster_lod_consumers_valid || prepared_scene.vsm_skin_consumer,
            .cull = skin_cull},
            owned_view.skin_history, dynamic_skin, next_draw_instances,
            skin_vertex_ranges); !prepared)
        return prepared;
    cpu_timings.skin_prepare_us = stage_clock.Since(skin_prepare_start);

    const auto scene_reconcile_start = stage_clock.Now();
    auto &dynamic_draw_refs = frame.dynamic_draw_refs_scratch;
    dynamic_draw_refs.resize(instance_count);
    frame.static_input_refs = static_scene && impl_->static_gpu_scene && impl_->static_gpu_scene->refs
        ? impl_->static_gpu_scene->refs->cpu : nullptr;
    frame.dynamic_input_ref_offset = frame_upload.dynamic_ref_data_offset;
    frame.static_input_ref_count = static_cast<std::uint32_t>(static_draw_refs.size());
    frame.dynamic_input_ref_count = static_cast<std::uint32_t>(dynamic_draw_refs.size());
    DynamicSceneReconcile reconcile;
    if (auto reconciled = ReconcileDynamicScene({
            .instances = render_instances, .gpu_instances = next_draw_instances,
            .ordered_source_indices = ordered_source_indices,
            .original_source_ordinals = prepared_scene.original_source_ordinals,
            .entity_surfaces = entity_surface_frame,
            .previous_identities = previous_instance_snapshot
                ? std::span<const InstanceHistory>(previous_instance_snapshot->identities)
                : std::span<const InstanceHistory>{},
            .previous_skin_vertex_stride = previous_skin_vertex_stride,
            .view_skins = frame.mapped + frame_upload.view_skin_data_offset,
            .new_session = scene_new_session},
            impl_->dynamic_scene_slots, dynamic_skin, dynamic_draw_refs, reconcile); !reconciled)
        return reconciled;
    const bool have_skinned_instances = reconcile.have_skinned_instances;
    const bool reads_previous_instance_scene = reconcile.reads_previous_instance_scene;
    std::shared_ptr<Impl::SubmittedInstanceFrame> current_instance_snapshot;
    const auto current_scene_instances = impl_->dynamic_scene_slots.Instances();
    const auto current_scene_metadata = impl_->dynamic_scene_slots.Metadata();
    const auto completed_instances = impl_->graph_queue_executor.Completed();
    auto reusable = std::ranges::find_if(impl_->instance_history_frames,
        [&](const auto &owner) {
            return owner.use_count() == 1 &&
                (!owner->device || owner->device == impl_->device.Get()) &&
                owner->scene.graph_completion.IsSatisfiedBy(completed_instances);
        });
    if (reusable == impl_->instance_history_frames.end())
    {
        current_instance_snapshot = std::make_shared<Impl::SubmittedInstanceFrame>();
        impl_->instance_history_frames.push_back(current_instance_snapshot);
    }
    else current_instance_snapshot = *reusable;
    auto &identities = current_instance_snapshot->identities;
    identities.resize(current_scene_metadata.size());
    for (std::size_t slot = 0; slot < identities.size(); ++slot)
        identities[slot] = {current_scene_metadata[slot].generation,
            slot < current_scene_instances.size() ? current_scene_instances[slot].mesh : 0u, 0};
    for (std::size_t index = 0; index < dynamic_draw_refs.size(); ++index)
        identities[dynamic_draw_refs[index].instance_index].motion_epoch = render_instances[index].motion_epoch;
    auto &dynamic_scene = current_instance_snapshot->scene;
    const bool separate_previous_instance_scene = reads_previous_instance_scene &&
        previous_instance_snapshot != current_instance_snapshot;
    cpu_timings.scene_reconcile_us = stage_clock.Since(scene_reconcile_start);

    const auto scene_gpu_prepare_start = stage_clock.Now();
    auto scene_substage_start = scene_gpu_prepare_start;
    const auto required_slots = impl_->dynamic_scene_slots.SlotCount();
    constexpr std::size_t kSkinBoundStride = sizeof(float) * 4;
    const auto completed_skin = impl_->graph_queue_executor.Completed();
    std::erase_if(impl_->canonical_skin_frames, [&](const auto &lease) {
        return lease.use_count() == 1 && lease->skin_cache_use_completion.IsSatisfiedBy(completed_skin);
    });
    // The pool retains immutable scene deformation snapshots referenced by a
    // owned_view. A reused mutable frame slot gets fresh storage only if still leased.
    const bool leased_skin_slot = std::ranges::any_of(impl_->canonical_skin_frames,
        [&](const auto &lease) {
            return (lease.use_count() > 1 || !lease->skin_cache_use_completion.IsSatisfiedBy(completed_skin)) &&
                lease->skin_cache_vertices.resource.Get() == frame.skin_cache_vertices.resource.Get();
        });
    if (have_skinned_instances)
        impl_->canonical_skin_frames.reserve(impl_->canonical_skin_frames.size() + 1);
    if (have_skinned_instances)
    {
        const auto required_skin_vertices = skin_vertex_ranges.VertexCount();
        if (leased_skin_slot || !frame.skin_cache_vertices.resource ||
            frame.skin_cache_vertex_capacity < required_skin_vertices)
        {
            // Grow only compact live geometry; each new enemy must not reallocate the whole buffer.
            const auto capacity = std::min<std::size_t>(SkinVertexRanges::kMaxVertices,
                required_skin_vertices + std::max<std::size_t>(required_skin_vertices / 4, 256));
            AllocationResource next_skin_buffer;
            D3D12MA::ALLOCATION_DESC allocation{};
            allocation.HeapType = D3D12_HEAP_TYPE_DEFAULT;
            if (auto created = impl_->CreateAllocation(
                    next_skin_buffer, allocation,
                    BufferDescription(capacity * SkinVertexRanges::kVertexBytes,
                                      D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS),
                    D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                !created)
                return created;
            // WaitForFrame covered this allocation's producer and last reader.
            // The replacement starts in UAV state with no submitted history.
            frame.skin_cache_vertices = std::move(next_skin_buffer);
            frame.skin_cache_vertex_capacity = capacity;
            frame.skin_cache_vertex_read = false;
            frame.skin_cache_valid = false;
        }
        if (leased_skin_slot || !frame.skin_cache_bounds.resource ||
            frame.skin_cache_bound_capacity < required_slots)
        {
            const auto capacity = std::max<std::size_t>(required_slots + required_slots / 4, 256);
            AllocationResource next_skin_bounds;
            D3D12MA::ALLOCATION_DESC allocation{};
            allocation.HeapType = D3D12_HEAP_TYPE_DEFAULT;
            if (auto created = impl_->CreateAllocation(
                    next_skin_bounds, allocation,
                    BufferDescription(capacity * kSkinBoundStride,
                                      D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS),
                    D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                !created)
                return created;
            frame.skin_cache_bounds = std::move(next_skin_bounds);
            frame.skin_cache_bound_capacity = capacity;
            frame.skin_cache_bounds_read = false;
            frame.skin_cache_valid = false;
        }
    }
    std::shared_ptr<Impl::CanonicalSkinFrame> staged_current_skin_deformation;
    if (have_skinned_instances)
    {
        // Hold the exact backing and immutable ranges before submission, but keep
        // the candidate invalid and unpublished until Execute accepts the graph.
        staged_current_skin_deformation = std::make_shared<Impl::CanonicalSkinFrame>();
        auto &canonical = *staged_current_skin_deformation;
        canonical.skin_cache_vertices = Impl::RetainViewAllocation(frame.skin_cache_vertices);
        canonical.skin_cache_bounds = Impl::RetainViewAllocation(frame.skin_cache_bounds);
        canonical.skin_cache_vertex_capacity = frame.skin_cache_vertex_capacity;
        canonical.skin_cache_bound_capacity = frame.skin_cache_bound_capacity;
        canonical.vertex_stride = SkinVertexRanges::kVertexBytes;
        canonical.vertex_ranges = std::move(skin_vertex_ranges);
    }
    std::size_t dynamic_scene_capacity =
        std::max<std::size_t>(current_instance_snapshot->capacity, 256);
    while (dynamic_scene_capacity < required_slots)
    {
        if (dynamic_scene_capacity > std::numeric_limits<std::size_t>::max() / 2)
            return Result::Failure(ErrorCode::InvalidArgument, "hs_renderer_d3d12",
                                   "Dynamic instance buffer size overflow.");
        dynamic_scene_capacity *= 2;
    }
    GpuSceneTableLayout dynamic_scene_layout;
    if (!BuildGpuSceneTableLayout(
            dynamic_scene_capacity, required_slots, dynamic_scene_layout, entity_surface_frame.Bytes().size()))
        return Result::Failure(
            ErrorCode::InvalidArgument, "hs_renderer_d3d12",
            "Dynamic split GPU scene table size overflow.");
    constants->scene_table_bounds = {
        static_cast<std::uint32_t>(dynamic_scene_layout.total_bytes), 0u, 0u, 0u};
    if (required_slots > current_instance_snapshot->capacity ||
        !dynamic_scene.resource ||
        ResourceWidth(dynamic_scene) < dynamic_scene_layout.total_bytes)
    {
        AllocationResource next_buffer;
        D3D12MA::ALLOCATION_DESC allocation{};
        allocation.HeapType = D3D12_HEAP_TYPE_DEFAULT;
        if (auto created = impl_->CreateAllocation(
                next_buffer, allocation,
                BufferDescription(dynamic_scene_layout.total_bytes),
                D3D12_RESOURCE_STATE_COPY_DEST);
            !created) return created;
        // A selected pool owner has no logical leases and all native readers completed.
        dynamic_scene = std::move(next_buffer);
        current_instance_snapshot->capacity = dynamic_scene_capacity;
        current_instance_snapshot->device = impl_->device.Get();
        current_instance_snapshot->initialized = false;
        current_instance_snapshot->uploaded_revision = 0;
    }
    if (auto prepared = impl_->PrepareLodStateBuffer(
            owned_view.dynamic_lod_states, dynamic_scene_capacity); !prepared) return prepared;

    struct DynamicSceneCopyRegion
    {
        std::size_t destination_offset{};
        std::size_t byte_count{};
        std::size_t staging_offset{};
    };
    auto &dirty_instance_ranges = frame.scene_dirty_scratch;
    std::vector<DynamicSceneCopyRegion> dynamic_scene_copy_regions;
    const auto dynamic_instance_base =
        dynamic_scene.resource->GetGPUVirtualAddress();
#if defined(HS_DEVELOPMENT_TOOLS)
#endif
    std::size_t dynamic_scene_staging_bytes{};
    const auto persistent_instances = impl_->dynamic_scene_slots.Instances();
    const auto persistent_metadata = impl_->dynamic_scene_slots.Metadata();
    // Plan shadows from all current casters before demand and graph imports.
    cpu_timings.scene_skin_prepare_us = stage_clock.Lap(scene_substage_start);
    VirtualShadowOutputs virtual_shadow_outputs;
    owned_view.virtual_shadows.BeginFramePolicy();
    LocalShadowOutputs local_shadow_outputs;
    decltype(owned_view.previous_shadow_casters) current_shadow_casters;
    std::shared_ptr<StaticShadowCasterBatch> static_shadow_batch;
#if defined(HS_DEVELOPMENT_TOOLS)
    bool static_membership_build_pending{}, static_binding_rebind_pending{};
#endif
    std::bitset<kAuthoredMaterialNames.size()> shadow_opacity_materials;
    std::vector<ShadowBinding> bindings;
    auto &groups = owned_view.scratch_shadow_groups;
    auto &casters = owned_view.scratch_shadow_caster_rows;
    auto &receivers = owned_view.scratch_shadow_receivers;
    auto &dynamic_surface_receivers = owned_view.scratch_shadow_surface_receivers;
    auto &reads = owned_view.scratch_shadow_reads;
    groups.clear(); casters.clear(); receivers.clear();
    dynamic_surface_receivers.clear(); reads.clear();
    VirtualShadowInputs virtual_shadow_inputs;
    VirtualShadowFramePlan shadow_plan;
    bool csm_required = primary_sun != nullptr;
    if ((primary_sun && owned_view.virtual_shadows.AllocatedBytes() != 0) || owned_view.local_shadows.AllocatedBytes() != 0)
    {
        const auto caster_preparation_epoch = BeginShadowCasterPreparation(
            owned_view.scratch_shadow_casters, owned_view.shadow_caster_preparation_epoch);
        current_shadow_casters = std::move(owned_view.scratch_shadow_casters);
        const auto static_caster_generation = impl_->static_gpu_scene ? impl_->static_gpu_scene->instance_generation : 0u;
        // Static groups occupy the retained prefix; dynamic bindings are resolved per frame.
        ShadowGroupTable shadow_groups{.groups = groups, .bindings = bindings};
        for (auto &indices : shadow_groups.indices) indices.fill(UINT32_MAX);
        current_shadow_casters.reserve(dynamic_draw_refs.size());
        casters.reserve(dynamic_draw_refs.size());
        if (!active_hero_volumes.empty())
            for (const auto &hero : active_hero_volumes)
                receivers.push_back({{hero.bounds_min.x, hero.bounds_min.y, hero.bounds_min.z, 0},
                    {hero.bounds_max.x, hero.bounds_max.y, hero.bounds_max.z, 0}});
        if (owned_view.volumetrics.AllocatedBytes() != 0)
        {
            DirectX::XMFLOAT3 minimum{FLT_MAX, FLT_MAX, FLT_MAX}, maximum{-FLT_MAX, -FLT_MAX, -FLT_MAX};
            const auto inverse = DirectX::XMLoadFloat4x4(&camera_relative_inverse_view_projection);
            for (const float z : {0.0f, 1.0f})
                for (const float y : {-1.0f, 1.0f})
                    for (const float x : {-1.0f, 1.0f})
                    {
                        DirectX::XMFLOAT3 corner;
                        DirectX::XMStoreFloat3(&corner, DirectX::XMVector3TransformCoord(
                            DirectX::XMVectorSet(x, y, z, 1), inverse));
                        corner.x += lod_eye.x; corner.y += lod_eye.y; corner.z += lod_eye.z;
                        minimum.x = std::min(minimum.x, corner.x); minimum.y = std::min(minimum.y, corner.y); minimum.z = std::min(minimum.z, corner.z);
                        maximum.x = std::max(maximum.x, corner.x); maximum.y = std::max(maximum.y, corner.y); maximum.z = std::max(maximum.z, corner.z);
                    }
            receivers.push_back({{minimum.x, minimum.y, minimum.z, 0}, {maximum.x, maximum.y, maximum.z, 0}});
            if (volumetric_data)
                receivers.insert(receivers.end(), volumetric_data->receiver_bounds.begin(), volumetric_data->receiver_bounds.end());
        }
        const auto previous_static_batch=owned_view.static_shadow_casters;
        const auto environment_surface_bounds = MergeEnvironmentSurfaceBounds(impl_->environment_meshes);
        auto signature = MakeStaticShadowSignature({
            .scene = static_scene, .generation = static_caster_generation,
            .receiver_hlod_scene = hlod_static_instances.empty() ? nullptr : impl_->hlod_runtime->scene,
            .density = static_draws.foliage_density, .wind_radius = grass_contact.visibility_radius,
            .mesh_shader = impl_->mesh_shader_enabled,
            .environment_ranges = static_environment_ranges, .ground_range = static_ground_range,
            .pages = bucket_pages, .static_passes = static_geometry_passes, .ground_pass = ground_geometry_passes[1],
            .procedural = impl_->procedural_geometry, .environment_bounds = environment_surface_bounds});
        const bool static_same_members=!new_session && previous_static_batch &&
            previous_static_batch->source==signature.source && previous_static_batch->generation==signature.generation &&
            previous_static_batch->density==signature.density;
        const bool static_same_receiver_bounds=static_same_members &&
            previous_static_batch->wind_radius==signature.wind_radius &&
            previous_static_batch->receiver_bounds==signature.receiver_bounds &&
            previous_static_batch->receiver_hlod_scene==signature.receiver_hlod_scene;
        const bool static_same_bounds=static_same_receiver_bounds &&
            previous_static_batch->caster_spheres==signature.caster_spheres;
        const bool static_warm=static_same_bounds &&
            previous_static_batch->mesh_shader==signature.mesh_shader &&
            previous_static_batch->geometry==signature.geometry &&
            previous_static_batch->passes==signature.passes;
        const bool static_rebind=static_same_members && !static_warm;
        if(static_warm) static_shadow_batch=previous_static_batch;
        else if (static_rebind)
        {
#if defined(HS_DEVELOPMENT_TOOLS)
            static_binding_rebind_pending = true;
#endif
            static_shadow_batch=std::make_shared<StaticShadowCasterBatch>(*previous_static_batch);
            static_shadow_batch->mesh_shader=signature.mesh_shader;
            static_shadow_batch->geometry=signature.geometry;
            static_shadow_batch->caster_spheres=signature.caster_spheres;
            static_shadow_batch->receiver_bounds=signature.receiver_bounds;
            static_shadow_batch->receiver_hlod_scene=signature.receiver_hlod_scene;
            static_shadow_batch->wind_radius=signature.wind_radius;
            static_shadow_batch->passes=signature.passes;
            static_shadow_batch->bindings.clear();
            static_shadow_batch->settled=false;
            if(owned_view.static_shadow_caster_revision>UINT64_MAX-2) throw std::runtime_error("Static shadow caster revision exhausted");
            static_shadow_batch->revision=++owned_view.static_shadow_caster_revision;
        }
        else
        {
#if defined(HS_DEVELOPMENT_TOOLS)
            static_membership_build_pending = true;
#endif
            static_shadow_batch=std::make_shared<StaticShadowCasterBatch>(std::move(signature));
            if(owned_view.static_shadow_caster_revision>UINT64_MAX-2) throw std::runtime_error("Static shadow caster revision exhausted");
            static_shadow_batch->revision=++owned_view.static_shadow_caster_revision;
        }
        std::array<ShadowGroupTemplate, kGpuVisibilityBucketCount + 1> shadow_group_templates{};
        for (std::size_t bucket = 0; bucket < kGpuVisibilityBucketCount; ++bucket)
            if (const auto *page = bucket_pages[bucket])
            {
                auto *pipeline = bucket < kEnvironmentVisibilityBucketCount
                    ? environment_pipeline(bucket, true) : impl_->hero_shadow_pipeline.Get();
                shadow_group_templates[bucket] = {pipeline, impl_->GeometryUsesMesh(pipeline, *page, 1)
                    ? VirtualShadowFrontend::Mesh : VirtualShadowFrontend::Indexed};
            }
        shadow_group_templates.back() = {impl_->shadow_pipeline.Get(),
            impl_->GeometryUsesMesh(impl_->shadow_pipeline.Get(), impl_->procedural_geometry, 1)
                ? VirtualShadowFrontend::Mesh : VirtualShadowFrontend::Indexed};
        const ShadowCasterGeometryInputs caster_geometry{
            .pages = bucket_pages, .group_templates = shadow_group_templates,
            .static_passes = static_geometry_passes, .dynamic_passes = dynamic_geometry_passes,
            .ground_pass = ground_geometry_passes[1], .dynamic_terrain_pass = dynamic_terrain_geometry_passes[1],
            .procedural_pass = procedural_geometry_passes[1], .procedural = impl_->procedural_geometry,
            .material_parameter_bases = impl_->material_parameter_bases};
        const ShadowSurfaceInputs shadow_surfaces{
            .environment_bounds = environment_surface_bounds, .material_domains = impl_->geometry_material_domains,
            .archer_palettes = archer_palettes, .prepared_archer_palettes = impl_->prepared_archer_palettes,
            .archer_bounds = impl_->archer_geometry.metadata.bounds, .archer_bone_count = impl_->archer_bone_count,
            .monster_assets = impl_->monster_assets, .dynamic_skin = dynamic_skin,
            .ordered_monster_lods = ordered_monster_lods,
            .projectile_bounds = impl_->gel_projectile_geometry.metadata.bounds,
            .procedural_bounds = impl_->procedural_geometry.metadata.bounds,
            .wind_radius = grass_contact.visibility_radius};
        const auto static_instances = static_scene ? std::span<const RenderInstance>(static_scene->instances)
            : std::span<const RenderInstance>{};
        const auto static_leaf_refs = std::span<const GpuStaticDrawRef>(static_draw_refs).first(static_leaf_ref_count);
        const StaticShadowSurfaceInputs static_surfaces{
            .surfaces = shadow_surfaces, .instances = static_instances, .leaf_refs = static_leaf_refs,
            .hlod_instances = hlod_static_instances,
            .hlod_proxies = hlod_static_instances.empty() ? nullptr : &impl_->hlod_runtime->scene->Value().proxies};
        std::vector<VirtualShadowCaster> removed_static_casters;
        // Static groups form a stable prefix; fluctuating enemy families cannot renumber them.
        if(static_warm)
        {
            for(const auto &binding:static_shadow_batch->bindings)
            {
                groups.push_back({binding.key,binding.frontend,binding.page->index_count,0,0,
                    binding.page->meshlet_count});
                bindings.push_back({binding.page,binding.pipeline,binding.material,true,binding.source_material});
            }
        }
        else if (static_rebind)
        {
            // Native allocation changes do not change the receiver enclosure.
            if (!static_same_receiver_bounds)
                if (auto prepared = CollectStaticShadowSurfaces(static_surfaces, *static_shadow_batch); !prepared) return prepared;
            if (auto rebound = RebindStaticShadowCasters({.geometry = caster_geometry, .instances = static_instances,
                    .refs = static_draw_refs, .previous = *previous_static_batch,
                    .wind_radius = grass_contact.visibility_radius},
                    static_draws.shadow_bases, shadow_groups, *static_shadow_batch); !rebound) return rebound;
        }
        else
        {
            if (auto prepared = CollectStaticShadowSurfaces(static_surfaces, *static_shadow_batch); !prepared) return prepared;
            if (auto collected = CollectStaticShadowCasters({.geometry = caster_geometry, .instances = static_instances,
                    .leaf_refs = static_leaf_refs, .keys = static_draws.shadow_keys,
                    .previous = new_session ? nullptr : previous_static_batch.get(),
                    .wind_radius = grass_contact.visibility_radius},
                    static_draws.shadow_bases, shadow_groups, *static_shadow_batch, removed_static_casters); !collected)
                return collected;
        }
        if (!static_warm)
        {
            for (std::size_t i = 0; i < bindings.size(); ++i)
                static_shadow_batch->bindings.push_back({bindings[i].page, bindings[i].pipeline, bindings[i].material,
                    groups[i].frontend, groups[i].binding_key, bindings[i].source_material});
            auto &sway_casters = static_shadow_batch->sway_casters;
            sway_casters.clear();
            for (std::size_t index = 0; index < static_shadow_batch->records.size(); ++index)
                if (const auto &record = static_shadow_batch->records[index]; record.wind)
                    sway_casters.push_back({record.current_bounds.x, record.current_bounds.z,
                        static_cast<std::uint32_t>(index), record.grass});
            std::ranges::sort(sway_casters, {}, &ShadowSwayCaster::x);
        }
        {
            DirectX::XMFLOAT3 center{};
            DirectX::XMStoreFloat3(&center, target);
            const float cover_radius = cascade_extents[0] * 0.375f, grass_radius = std::min(cover_radius, 3.75f);
            const auto &last = owned_view.shadow_sway;
            const float mx = center.x - last.x, mz = center.z - last.y;
            const bool moved = mx * mx + mz * mz >= 1.0f || last.z != cover_radius || last.w != grass_radius;
            virtual_shadow_inputs.sway = moved ? DirectX::XMFLOAT4{center.x, center.z, cover_radius, grass_radius} : last;
            if (moved || !static_warm)
            {
                PrepareShadowSway(static_shadow_batch->sway_casters, last, virtual_shadow_inputs.sway,
                    owned_view.swaying_casters, owned_view.scratch_sway_changes);
                virtual_shadow_inputs.sway_changed = owned_view.scratch_sway_changes;
            }
            virtual_shadow_inputs.swaying = owned_view.swaying_casters;
        }
        receivers.insert(receivers.end(), static_shadow_batch->receivers.begin(), static_shadow_batch->receivers.end());
        shadow_opacity_materials |= static_shadow_batch->opacity_materials;
        dynamic_surface_receivers.reserve(dynamic_draw_refs.size());
        if (auto collected = CollectDynamicShadowCasters({.geometry = caster_geometry, .surfaces = shadow_surfaces,
                .instances = render_instances, .refs = dynamic_draw_refs, .scene_instances = persistent_instances,
                .scene_slots = impl_->dynamic_scene_slots, .previous = owned_view.previous_shadow_casters,
                .preparation_epoch = caster_preparation_epoch, .new_session = new_session},
                shadow_groups, {.current = current_shadow_casters, .casters = casters,
                .surface_receivers = dynamic_surface_receivers, .receivers = receivers,
                .opacity_materials = shadow_opacity_materials}); !collected)
            return collected;
        casters.insert(casters.end(), removed_static_casters.begin(), removed_static_casters.end());
        virtual_shadow_inputs.view_id = view_input.id;
        virtual_shadow_inputs.surface_receivers={static_shadow_batch->surface_receivers,dynamic_surface_receivers,
            static_shadow_batch->surface_aggregate?std::span<const ShadowSurfaceReceiver>(&*static_shadow_batch->surface_aggregate,1):
                std::span<const ShadowSurfaceReceiver>{}};
        if (primary_sun) virtual_shadow_inputs.light = *primary_sun;
        virtual_shadow_inputs.view_origin = lod_eye;
        virtual_shadow_inputs.inverse_view_projection = camera_relative_inverse_view_projection;
        virtual_shadow_inputs.coverage_extents = VirtualShadowClipmapExtents(shadow_distance, far_plane);
        virtual_shadow_inputs.depth_span = virtual_shadow_inputs.coverage_extents.back() * 2;
        virtual_shadow_inputs.render_active = owned_view.state.render_active;
        virtual_shadow_inputs.frame_slot = frame_slot;
        virtual_shadow_inputs.rendered_frame_id = owned_view.frame_number;
        virtual_shadow_inputs.completed = impl_->graph_queue_executor.Completed();
        virtual_shadow_inputs.casters = ShadowCasterRange{static_shadow_batch->records,casters};
        virtual_shadow_inputs.stable_caster_revision=static_shadow_batch->revision;
        virtual_shadow_inputs.stable_draw_group_count=static_cast<std::uint32_t>(static_shadow_batch->bindings.size());
        virtual_shadow_inputs.receivers = receivers; virtual_shadow_inputs.draw_groups = groups;
        if (primary_sun && owned_view.virtual_shadows.AllocatedBytes() != 0)
        {
            if (auto prepared = owned_view.virtual_shadows.PrepareFrame(virtual_shadow_inputs, shadow_plan); !prepared) return prepared;
            csm_required = false;
        }
    }
    if (csm_required) prepare_cascades();
    cpu_timings.scene_shadow_prepare_us = stage_clock.Lap(scene_substage_start);
    StreamingDemandViews demand_views;
    if (auto built = BuildStreamingDemandViews(*constants, view * projection, lod_view,
            csm_required ? kGpuVisibilityViewCount : 1u, demand_views); !built) return built;
#if defined(HS_DEVELOPMENT_TOOLS)
    frame.visibility_active_views = demand_views.count;
#endif
    {
        auto *hlod_view = impl_->ActiveHlodView();
        WriteClusterDemandViews(demand_views, *constants, impl_->material_parameter_bases,
            impl_->mesh_shader_enabled, cluster_inputs,
            hlod_view && hlod_view->frames[frame_slot].enabled
                ? std::span<GpuHlodView>(hlod_view->frames[frame_slot].views) : std::span<GpuHlodView>{});
    }
    if (auto prepared = impl_->PrepareClusterFrame(owned_view, frame_slot, *constants, cluster_inputs); !prepared) return prepared;
    cpu_timings.scene_cluster_prepare_us = stage_clock.Lap(scene_substage_start);
    const StaticStreamingSource static_source{
        .instances = static_scene ? static_scene->instances : std::span<const RenderInstance>{},
        .cells = static_draws.geometry_demand_cells, .environment_ranges = static_draws.ranges,
        .foliage_density = static_draws.foliage_density, .ground_present = static_draws.ground_range.second != 0};
    if (auto updated = UpdatePreferredTextures(impl_->preferred_textures, static_scene, static_source, render_instances,
            impl_->material_texture_stream_ids, impl_->texture_streaming); !updated) return updated;
    const auto geometry_demand = AccumulateEnvironmentGeometryDemand({
        .views = demand_views, .constants = *constants, .camera_view = lod_view, .instances = render_instances,
        .static_source = static_source, .cluster_active = cluster_active,
        .variant_radii = impl_->environment_variant_radii, .meshes = impl_->environment_meshes,
        .wind_radius = grass_contact.visibility_radius, .virtual_shadow_pages = primary_sun && !csm_required});
    for (std::uint32_t ordinal = 0; ordinal < geometry_demand.error.size(); ++ordinal)
        if (geometry_demand.error[ordinal] > constants->lod_options.x || geometry_demand.shadow_page[ordinal])
            if (auto requested = impl_->DemandEnvironmentGeometry(ordinal,
                    HsEncodeStreamingPriority(HS_STREAMING_PRIORITY_REFINEMENT,
                        geometry_demand.error[ordinal] / constants->lod_options.x));
                !requested) return requested;
    cpu_timings.scene_geometry_demand_us = stage_clock.Lap(scene_substage_start);
    DirectX::XMFLOAT3 eye_position{};
    DirectX::XMStoreFloat3(&eye_position, eye);
    DemandMaterialTextures({
        .views = demand_views, .geometry = geometry_demand, .constants = *constants, .instances = render_instances,
        .static_source = static_source, .variant_radii = impl_->environment_variant_radii,
        .material_texture_ids = impl_->material_texture_stream_ids,
        .shadow_opacity_textures = impl_->shadow_opacity_textures,
        .shadow_opacity_materials = shadow_opacity_materials, .eye = eye_position,
        .render_width = owned_view.render_width, .render_height = owned_view.render_height,
        .package = impl_->active_render_package_id, .wind_radius = grass_contact.visibility_radius,
        .grid_floor_probe = impl_->config.grid_floor_probe,
        .environment_textures_ready = impl_->environment_textures[0].resource != nullptr,
        .terrain_preferred = impl_->preferred_textures.materials[kTerrainMaterialOrdinal]},
        impl_->texture_streaming);
    impl_->DemandTerrainPages(canonical_frame.views, impl_->active_render_package_id);
    if (auto result = impl_->texture_streaming.Pump(impl_->active_render_package_id, completed_streaming,
            impl_->asset_io, impl_->streaming, impl_->residency); !result) return result;
    if (impl_->texture_streaming.HasPendingUploads())
    {
        auto &uploads = impl_->texture_upload_graph;
        uploads.Reset();
        if (auto added = impl_->texture_streaming.AddUploadPass(uploads,
                impl_->graph_queue_executor.NativeQueue(QueueHint::Copy), kTextureStreamingFirstPass); !added)
            return added;
        GraphExecutionStats *upload_prepare_capture{};
#if defined(HS_DEVELOPMENT_TOOLS)
        if (impl_->config.capture_timing_stream) upload_prepare_capture = &texture_prepare_cpu;
#endif
        if (auto prepared = uploads.Prepare(transient_pool, upload_prepare_capture); !prepared)
            return prepared;
        GraphExecutionOptions upload_options;
        upload_options.task_system = impl_->config.task_system;
#if defined(HS_DEVELOPMENT_TOOLS)
        if (full_timing_capture)
        {
            CalibrateQueueClocks(impl_->graph_queue_executor, full_timing_capture, frame.timing_clock_before);
            auto &timing = frame.texture_upload_timing;
            const auto frequency = impl_->graph_queue_executor.TimestampFrequency(QueueHint::Copy);
            timing.count = uploads.PassCount();
            for (std::uint32_t index = 0; index < timing.count; ++index)
            {
                timing.passes[index] = {uploads.CompiledPassId(index), std::string(uploads.CompiledPassName(index)),
                    RenderQueue::Copy, 0, impl_->copy_queue_timestamp_queries_supported && frequency != 0};
                timing.passes[index].timestamp_frequency = frequency;
            }
            if (impl_->copy_queue_timestamp_queries_supported)
            {
                if (auto prepared = impl_->PrepareTextureUploadTimestamps(frame); !prepared) return prepared;
                const auto copy = static_cast<std::size_t>(QueueHint::Copy);
                upload_options.timestamp_query_heaps[copy] = timing.heap.Get();
                upload_options.timestamp_readbacks[copy] = timing.readback.resource.Get();
            }
            upload_options.cpu_pass_timings = timing.passes.data();
            upload_options.cpu_pass_timing_count = timing.count;
        }
#endif
        if (auto marked = impl_->sdk_presentation.Marker(owned_view.sdk_frame_identity,
                SdkLatencyMarker::RenderSubmitStart); !marked) return marked;
        render_submit_started = true;
        const auto uploaded = impl_->graph_queue_executor.Execute(uploads, kFrameCount + frame_slot,
            impl_->enhanced ? BarrierMode::Enhanced : BarrierMode::Legacy,
            texture_upload_completion, &upload_options);
        frame.completion.Merge(texture_upload_completion);
#if defined(HS_DEVELOPMENT_TOOLS)
        texture_upload_stats = impl_->graph_queue_executor.LastExecutionStats();
        impl_->last_frame_graph_stats = texture_upload_stats;
#endif
        if (!uploaded)
        {
            if (texture_upload_completion.direct || texture_upload_completion.compute ||
                texture_upload_completion.copy || impl_->texture_streaming.HasStartedWork())
                impl_->frame_submission_faulted = true;
            return uploaded;
        }
        // Accepted transfers survive every later Main preparation/Present failure.
        impl_->texture_streaming.MarkSubmitted(texture_upload_completion, impl_->streaming);
#if defined(HS_DEVELOPMENT_TOOLS)
        frame.texture_upload_timing.recorded = full_timing_capture;
#endif
    }
    impl_->PublishEnvironmentMaterialTextures(frame_slot);
    if (auto result = impl_->PublishTerrainStreaming(frame_slot); !result) return result;
    const auto terrain_feedback_planes = impl_->terrain_static_pages_current
        ? std::span<const TextureStreamId>(impl_->terrain_plane_stream_ids)
        : std::span<const TextureStreamId>{};
    if (auto result = impl_->texture_feedback.PrepareFrame(frame_slot, completed_streaming,
            impl_->material_texture_stream_ids, terrain_feedback_planes,
            impl_->texture_streaming, impl_->residency, impl_->config.anisotropic_filtering); !result) return result;
    auto feedback_cpu = impl_->srv_cpu_heap->GetCPUDescriptorHandleForHeapStart();
    feedback_cpu.ptr += (static_cast<SIZE_T>(frame_slot) * kTextureDescriptorCount +
        kTextureFeedbackDescriptorOffset) * impl_->srv_stride;
    auto feedback_gpu = impl_->srv_heap->GetGPUDescriptorHandleForHeapStart();
    feedback_gpu.ptr += (static_cast<UINT64>(frame_slot) * kTextureDescriptorCount +
        kTextureFeedbackDescriptorOffset) * impl_->srv_stride;
    auto terrain_feedback_cpu = impl_->srv_cpu_heap->GetCPUDescriptorHandleForHeapStart();
    terrain_feedback_cpu.ptr += (static_cast<SIZE_T>(frame_slot) * kTextureDescriptorCount +
        kTerrainPageDescriptorOffset + HS_TERRAIN_REQUEST_DESCRIPTOR) * impl_->srv_stride;
    if (auto result = impl_->texture_feedback.WriteDescriptors(frame_slot, impl_->srv_heap.Get(),
            feedback_cpu, feedback_gpu, terrain_feedback_cpu, impl_->srv_stride); !result) return result;
    cpu_timings.scene_texture_prepare_us = stage_clock.Lap(scene_substage_start);
    const bool upload_dynamic_header =
        !current_instance_snapshot->initialized ||
        required_slots != current_instance_snapshot->slot_count;
    if (upload_dynamic_header)
    {
        std::memcpy(frame.mapped + kInstanceDataOffset,
                    &dynamic_scene_layout.header,
                    sizeof(dynamic_scene_layout.header));
        dynamic_scene_copy_regions.push_back(
            {0, sizeof(dynamic_scene_layout.header), 0});
        dynamic_scene_staging_bytes = sizeof(dynamic_scene_layout.header);
    }
    auto &serialized = frame.scene_serialization_scratch;
    serialized.resize(required_slots);
    const auto uploaded_scene_revision = current_instance_snapshot->uploaded_revision;
    impl_->dynamic_scene_slots.CollectDirtyRangesSince(
        uploaded_scene_revision, dirty_instance_ranges, frame.scene_channel_dirty_scratch);
    for (const auto &range : dirty_instance_ranges)
    {
        for (std::size_t index = 0; index < range.count; ++index)
        {
            const auto slot = range.begin + index;
            serialized[slot] = SerializeGpuSceneSlot(
                static_cast<std::uint32_t>(slot),
                persistent_instances[slot], persistent_metadata[slot]);
        }
    }
    const auto append_entries =
        [&](GpuSceneChannel channel, std::size_t destination_base, std::size_t stride, auto member) {
            const auto &ranges = frame.scene_channel_dirty_scratch[static_cast<std::size_t>(channel)];
            for (const auto &range : ranges)
            {
                const auto staging_offset = dynamic_scene_staging_bytes;
                for (std::size_t index = 0; index < range.count; ++index)
                {
                    const auto &entry = serialized[range.begin + index].*member;
                    std::memcpy(
                        frame.mapped + kInstanceDataOffset +
                            dynamic_scene_staging_bytes,
                        &entry, stride);
                    dynamic_scene_staging_bytes += stride;
                }
                dynamic_scene_copy_regions.push_back(
                    {destination_base + range.begin * stride,
                     range.count * stride, staging_offset});
#if defined(HS_DEVELOPMENT_TOOLS)
#endif
            }
        };
    const auto &header = dynamic_scene_layout.header;
    append_entries(GpuSceneChannel::Instance, header.instance_offset, sizeof(GpuSceneInstanceEntry),
                       &GpuSceneSerializedSlot::instance);
    append_entries(GpuSceneChannel::Transform, header.transform_offset, sizeof(GpuSceneTransformEntry),
                       &GpuSceneSerializedSlot::transform);
    append_entries(GpuSceneChannel::Mesh, header.mesh_offset, sizeof(GpuSceneMeshEntry),
                       &GpuSceneSerializedSlot::mesh);
    append_entries(GpuSceneChannel::Material, header.material_offset, sizeof(GpuSceneMaterialEntry),
                       &GpuSceneSerializedSlot::material);
    append_entries(GpuSceneChannel::Bounds, header.bounds_offset, sizeof(GpuSceneBoundsEntry),
                       &GpuSceneSerializedSlot::bounds);
    append_entries(GpuSceneChannel::Skin, header.skin_offset, sizeof(GpuSceneSkinEntry),
                       &GpuSceneSerializedSlot::skin);
    const bool upload_entity_surface_data = !entity_surface_frame.Bytes().empty();
    if (upload_entity_surface_data)
    {
        const auto bytes = entity_surface_frame.Bytes();
        std::memcpy(frame.mapped + kInstanceDataOffset + dynamic_scene_staging_bytes,
                    bytes.data(), bytes.size());
        dynamic_scene_copy_regions.push_back(
            {dynamic_scene_layout.entity_surface_offset, bytes.size(), dynamic_scene_staging_bytes});
        dynamic_scene_staging_bytes += bytes.size();
    }
    if (dynamic_scene_staging_bytes > frame_upload.dynamic_scene_staging_capacity)
        return Result::Failure(
            ErrorCode::InvalidState, "hs_renderer_d3d12",
            "Dynamic split GPU scene staging exceeded its reserved frame-upload range.");
    if (!dynamic_draw_refs.empty())
        std::memcpy(frame.mapped + frame_upload.dynamic_ref_data_offset, dynamic_draw_refs.data(),
                    dynamic_draw_refs.size() * sizeof(GpuStaticDrawRef));

    cpu_timings.scene_upload_plan_us = stage_clock.Lap(scene_substage_start);
    cpu_timings.scene_gpu_prepare_us = stage_clock.Since(scene_gpu_prepare_start);
    const bool upload_static_scene = static_scene && impl_->static_gpu_scene &&
                                      !impl_->static_gpu_scene->submitted;
    const bool upload_static_refs = static_scene && impl_->static_gpu_scene &&
        impl_->static_gpu_scene->refs && !impl_->static_gpu_scene->refs->submitted;
    const bool upload_dynamic_scene =
        upload_dynamic_header || !dirty_instance_ranges.empty() || upload_entity_surface_data;
    const bool upload_environment_geometry =
        std::ranges::any_of(impl_->environment_geometry_streams,
                           [](const auto &stream) { return stream.upload_pending; });
    auto &ui_texture = owned_view.ui.textures[frame_slot];

    const D3D12_VIEWPORT viewport{0.0f, 0.0f, static_cast<float>(owned_view.render_width),
                                  static_cast<float>(owned_view.render_height), 0.0f, 1.0f};
    const D3D12_RECT scissor{0, 0, static_cast<LONG>(owned_view.render_width),
                             static_cast<LONG>(owned_view.render_height)};
    const D3D12_VIEWPORT output_viewport{0.0f, 0.0f, static_cast<float>(owned_view.width),
                                         static_cast<float>(owned_view.height), 0.0f, 1.0f};
    const D3D12_RECT output_scissor{0, 0, static_cast<LONG>(owned_view.width),
                                    static_cast<LONG>(owned_view.height)};
    const auto rtv_start = impl_->rtv_heap->GetCPUDescriptorHandleForHeapStart();
    const auto rtv_at = [&](std::uint32_t index) {
        return D3D12_CPU_DESCRIPTOR_HANDLE{
            rtv_start.ptr + static_cast<SIZE_T>(kFrameCount + frame_slot * kRtvBankStride + index) * impl_->rtv_stride};
    };
    const D3D12_CPU_DESCRIPTOR_HANDLE rtv{
        rtv_start.ptr + static_cast<SIZE_T>(output_index) * impl_->rtv_stride};
    const auto gbuffer_base_rtv = rtv_at(0);
    const auto gbuffer_normal_rtv = rtv_at(1);
    const auto gbuffer_metadata_rtv = rtv_at(2);
    const auto hdr_rtv = rtv_at(3);
    const auto oit_accumulation_rtv = rtv_at(4);
    const auto oit_revealage_rtv = rtv_at(5);
    const auto post_a_rtv = rtv_at(6);
    const auto post_b_rtv = rtv_at(7);
    const auto display_linear_rtv = rtv_at(kViewRtvOffset + 1);
    const auto composite_hdr_rtv = rtv_at(kViewRtvOffset);
    const auto gbuffer_material_rtv = rtv_at(8);
    const auto gbuffer_motion_rtv = rtv_at(9);
    const auto gbuffer_surface_history_rtv = rtv_at(kSurfaceHistoryRtvOffset);
    const std::array<D3D12_CPU_DESCRIPTOR_HANDLE, 8> surface_rtvs{
        gbuffer_base_rtv, gbuffer_normal_rtv, gbuffer_metadata_rtv, gbuffer_material_rtv,
        gbuffer_motion_rtv, gbuffer_surface_history_rtv,
        rtv_at(kMaterialSidecarRtvOffset), rtv_at(kMaterialSidecarRtvOffset + 1)};
    const auto surface_target_count = 6u + impl_->material_sidecar_layout.plane_count;
    const auto distortion_rtv = rtv_at(kDistortionRtvOffset);
    const auto bloom_half_rtv = rtv_at(kBloomRtvOffset);
    const auto bloom_quarter_rtv = rtv_at(kBloomRtvOffset + 1);
    const auto bloom_half_combined_rtv = rtv_at(kBloomRtvOffset + 2);
    const auto temporal_read_index = owned_view.temporal_read_index;
    const auto temporal_write_index = temporal_read_index ^ 1u;
    const auto temporal_write_rtv = rtv_at(kTemporalRtvOffset + temporal_write_index);
    impl_->WriteViewDescriptors(owned_view, frame_slot, temporal_read_index);
    const ViewDescriptorHeaps view_heaps{
        .device = impl_->device.Get(),
        .srv_heap = impl_->srv_heap.Get(),
        .srv_cpu_heap = impl_->srv_cpu_heap.Get(),
        .sampler_heap = impl_->sampler_heap.Get(),
        .srv_stride = impl_->srv_stride,
        .sampler_stride = impl_->sampler_stride,
        .frame_slot = frame_slot,
    };
    static_assert(kDisabledVolumetricConstantsOffset >= sizeof(FrameConstants));
    static_assert(kDisabledVolumetricConstantsOffset + kDisabledVolumetricConstantsSize <= kInstanceDataOffset);
    std::memset(frame.mapped + kDisabledVolumetricConstantsOffset, 0, kDisabledVolumetricConstantsSize);
    const auto upload_address = frame.upload.resource->GetGPUVirtualAddress();
    const D3D12_CONSTANT_BUFFER_VIEW_DESC disabled_volumetric_cbv{
        upload_address + kDisabledVolumetricConstantsOffset,
        kDisabledVolumetricConstantsSize};
    const auto volumetric_cbv = FrameCpuDescriptor(view_heaps, kVolumetricDescriptorOffset);
    impl_->device->CreateConstantBufferView(&disabled_volumetric_cbv, volumetric_cbv);
    const bool initialize_temporal_targets = owned_view.targets.temporal_history[0].resource &&
        !owned_view.temporal_targets_initialized;
    auto dsv = owned_view.depth_heap->GetCPUDescriptorHandleForHeapStart();
    auto readonly_dsv = dsv;
    readonly_dsv.ptr += 2 * impl_->dsv_stride;
    const auto &previous_scene = reads_previous_instance_scene
        ? previous_instance_snapshot->scene : dynamic_scene;
    const ViewRootBindings view_bindings{
        .root_signature = impl_->root_signature.Get(),
        .tables = WriteViewDescriptorTables(view_heaps, {
            .previous_scene = {previous_scene.resource.Get(), 0, ResourceWidth(previous_scene)},
            .view_skins = {frame.upload.resource.Get(), frame_upload.view_skin_data_offset,
                frame_upload.view_skin_slot_capacity * sizeof(GpuSceneSkinEntry)},
            .contact_map = {impl_->contact_map.resource.Get(), 0, ResourceWidth(impl_->contact_map)},
            .ribbon_history = {impl_->ribbon_history.resource.Get(), 0,
                impl_->ribbon_history.resource ? ResourceWidth(impl_->ribbon_history) : 4u},
            .temporal_read = owned_view.temporal_history_valid
                ? owned_view.targets.temporal_history[temporal_read_index].resource.Get() : nullptr,
            .temporal_write = owned_view.targets.temporal_history[temporal_write_index].resource.Get(),
        }),
        .frame_constants = upload_address,
        .ground_gaps = upload_address + frame_upload.ground_gap_offset,
        .decals = upload_address + frame_upload.decal_data_offset,
        .rest_vertices = impl_->archer_geometry.storage.resource->GetGPUVirtualAddress(),
        .previous_skin_vertices = previous_skin_frame_valid
            ? previous_skin_frame->skin_cache_vertices.resource->GetGPUVirtualAddress() : 0,
        .skin_vertices = have_skinned_instances
            ? frame.skin_cache_vertices.resource->GetGPUVirtualAddress() : 0,
        .viewport = viewport,
        .scissor = scissor,
    };
    const auto &texture_table = view_bindings.tables.texture;
    auto tone_map_input = texture_table;
    if (!impl_->config.bloom)
        tone_map_input = WriteAlternateTextureTable(view_heaps, kToneMapInputDescriptorOffset,
            owned_view.targets.temporal_history[temporal_write_index].resource.Get());
    const auto fxaa_input = WriteAlternateTextureTable(view_heaps, kFxaaInputDescriptorOffset,
        owned_view.targets.post_a.resource.Get());

    ID3D12Resource *static_ref_resource = static_scene && impl_->static_gpu_scene &&
        impl_->static_gpu_scene->refs
        ? impl_->static_gpu_scene->refs->storage.resource.Get() : frame.upload.resource.Get();
    if (use_visibility)
        if (auto result = impl_->WriteVisibilityDescriptors(owned_view, frame_slot,
                static_scene && impl_->static_gpu_scene
                    ? impl_->static_gpu_scene->instances.resource.Get()
                    : dynamic_scene.resource.Get(),
                dynamic_scene.resource.Get(), static_ref_resource, 0,
                static_cast<std::uint32_t>(static_draw_refs.size()), frame_upload.dynamic_ref_data_offset,
                static_cast<std::uint32_t>(dynamic_draw_refs.size())); !result) return result;
    cpu_timings.prepare_render_data_us = stage_clock.Stage();
    auto graph_substage_start = stage_clock.Now();
    auto graph_resource_detail_start = stage_clock.Now();
    const auto hero_active = owned_view.state.render_active;
    const renderer_detail::TranslucencyCoverageProjection hero_projection{hero_active.width, hero_active.height,
        lod_projection._11, lod_projection._22, jitter.x, jitter.y, near_plane, far_plane};
#if defined(HS_DEVELOPMENT_TOOLS)
    const bool capture_translucency_diagnostics = impl_->config.capture_translucency_diagnostics;
#else
    constexpr bool capture_translucency_diagnostics = false;
#endif
    const auto translucency_coverage = ResolveTranslucencyCoverage({
        .draws = translucency_draws,
        .static_instances = static_scene ? static_scene->instances : std::span<const RenderInstance>{},
        .static_refs = static_draw_refs,
        .environment_radii = impl_->environment_variant_radii,
        .dynamic_instances = next_draw_instances,
        .dynamic_instance_count = render_instances.size(),
        .cooked_skin_bounds = dynamic_skin.cooked_bounds,
        .projection = hero_projection,
        .projection_valid = hero_active.width == owned_view.render_width &&
            hero_active.height == owned_view.render_height && hero_projection.Valid(),
        .view = view,
        .keep_outside_contributors = capture_translucency_diagnostics,
    });
    const bool has_water_contributors = translucency_coverage.has_water;
    const bool has_slime_contributors = translucency_coverage.has_slime;
    const auto draw_translucency_geometry = [&](ID3D12GraphicsCommandList *list, ID3D12PipelineState *pipeline,
            bool filter_water, bool want_water) {
        int bound_source = -1;
        for (const auto &draw : translucency_draws)
        {
            if (filter_water && IsWaterBucket(draw.bucket) != want_water) continue;
            if (!translucency_coverage.source_visible[draw.immutable][coverage_bucket(draw.bucket)] &&
                !capture_translucency_diagnostics) continue;
            const auto &passes = draw.immutable ? static_geometry_passes : dynamic_geometry_passes;
            const auto &arguments = draw.immutable ? frame.static_draw_args : frame.dynamic_draw_args;
            if (filter_water && !want_water)
            {
                // MLAB nodes address instance * triangles + primitive of one draw in 28 bits.
                const auto &record = frame.geometry_draw_records_cpu[passes[draw.bucket][0] >> 2];
                if (draw.immutable || record.index_count < 3u ||
                    std::uint64_t{record.instance_count} * (record.index_count / 3u) > (1ull << 28) ||
                    (record.flags & render_data::kGeometryMeshEligible) != 0)
                    throw std::runtime_error("Translucency MLAB draw exceeds its node identity range.");
            }
            if (bound_source != draw.immutable)
            {
                list->SetGraphicsRootShaderResourceView(34, draw.immutable
                    ? impl_->static_gpu_scene->instances.resource->GetGPUVirtualAddress() : dynamic_instance_base);
                list->SetGraphicsRootShaderResourceView(35, draw.immutable
                    ? frame.static_visible_refs.resource->GetGPUVirtualAddress()
                    : frame.dynamic_visible_refs.resource->GetGPUVirtualAddress());
                bound_source = draw.immutable;
            }
            if (auto drawn = impl_->DrawGeometry(list, frame_slot, pipeline, *bucket_pages[draw.bucket],
                    passes[draw.bucket][0], arguments.resource.Get(), draw.bucket * kGeometryArgumentStride); !drawn)
                throw std::runtime_error(std::string(drawn.Message()));
        }
    };
    const bool have_hero_contributors = has_water_contributors || has_slime_contributors;
    const bool has_distortion = distortion_count != 0;
    const auto translucency_diagnostics_contributor_count = capture_translucency_diagnostics
        ? translucency_draws.size() : std::size_t{};
    std::array<std::uint64_t, (kGpuVisibilityBucketCount * 2 + 63) / 64> translucency_diagnostics_sources{};
    if (capture_translucency_diagnostics)
        for (const auto &draw : translucency_draws)
        {
            const auto source = draw.bucket * 2 + draw.immutable;
            translucency_diagnostics_sources[source / 64] |= std::uint64_t{1} << (source % 64);
        }
    const bool composite_gradient_read = flash_add_count || typed_vfx.ground_add_count ||
        std::ranges::any_of(ribbon_outputs, [](const GpuRibbonOutput &output) {
            return (output.metadata[3] & 1u) == 0;
        });
    const auto screen_intensity = impl_->config.screen_overlay_intensity;
    const bool fxaa_identity = constants->temporal_options.x > 0.5f ||
        (constants->lod_clock.w & HS_FRAME_GRID_AA_DISABLED) != 0;
    const bool has_static_authored_material_draw = static_scene && impl_->static_gpu_scene->has_authored_material;
    const bool has_static_masked_material_draw = static_scene && impl_->static_gpu_scene->has_masked_material;
    const bool has_authored_material_draw = has_static_authored_material_draw ||
        std::ranges::any_of(render_instances, authored_source);
    const bool has_masked_material_draw = has_static_masked_material_draw ||
        std::ranges::any_of(render_instances, masked_source);
    const auto cluster_record = impl_->PrepareClusterFrameRecordData(frame_slot, use_visibility);
    const auto ao_csm_adaptive_status = owned_view.adaptive_shading.Status();
    const bool overlap_ao_csm =
        !impl_->mesh_shader_enabled && !use_visibility && impl_->enhanced &&
        active_features.ao_mode == GraphicsAoMode::GTAO &&
        active_features.gi_mode == GraphicsGiMode::Probe &&
        active_features.reflection_mode == GraphicsReflectionMode::ScreenSpace &&
        active_features.shadow_mode == GraphicsShadowMode::Raster &&
        active_features.adaptive_compute_enabled && ao_csm_adaptive_status.compute_ready &&
        ao_csm_adaptive_status.usable && owned_view.ambient_occlusion.AdaptiveComputeApplied() &&
        !(owned_view.reconstruction_provider && owned_view.reconstruction_provider->Initialized()) &&
        !impl_->sdk_presentation.IsEnabled() &&
        impl_->sdk_presentation.LatencyOwner() == SdkLatencyOwner::None;
    if (constants->vfx_decal_count.x && !owned_view.decal_surface.AllocatedBytes())
    {
        DecalSurfaceCandidate candidate;
        if (auto prepared = impl_->PrepareDecalSurface(impl_->config,
                owned_view.state.render_capacity, true, candidate); !prepared) return prepared;
#if defined(HS_DEVELOPMENT_TOOLS)
        if (const auto &budget = impl_->residency.Budget(); impl_->config.capture_timing_stream && budget.valid)
            impl_->diagnostics.ObserveTransition(budget.local_usage);
#endif
        if (auto committed = owned_view.decal_surface.Commit(std::move(candidate),
                impl_->graph_queue_executor.Completed()); !committed) return committed;
    }
    if (!typed_screen.empty() && screen_intensity > 0 && !owned_view.screen_overlay.AllocatedBytes())
    {
        ScreenOverlayCandidate candidate;
        if (auto prepared = impl_->PrepareScreenOverlay(impl_->config,
                owned_view.state.render_capacity, candidate); !prepared) return prepared;
        if (auto committed = owned_view.screen_overlay.Commit(std::move(candidate),
                impl_->graph_queue_executor.Completed()); !committed) return committed;
    }
    bool devtools_ui_hook{};
#if defined(HS_DEVELOPMENT_TOOLS)
    devtools_ui_hook = imgui_draw_data && !impl_->sdk_presentation.IsEnabled();
#endif
    cpu_timings.graph_resource_pre_shadow_us += stage_clock.Lap(graph_resource_detail_start);
    LocalShadowFramePlan local_shadow_plan;
    const bool local_shadow_planned = owned_view.local_shadows.AllocatedBytes() != 0;
    const bool output_dependency_interval = dynamic_resolution_active && !full_timing_capture;
    const bool source_output_ready = full_timing_capture || impl_->sdk_presentation.IsEnabled();
    const FrameGraphLayout::EarlyKey early_key{
        frame_slot, owned_view.render_width, owned_view.render_height, owned_view.width, owned_view.height,
        impl_->material_sidecar_layout.plane_count,
        use_visibility, impl_->enhanced, have_skinned_instances,
        previous_skin_frame_valid, static_scene != nullptr,
        !owned_view.exposure_initialized, redraw_ui,
        initialize_temporal_targets,
        upload_static_scene, upload_static_refs, upload_dynamic_scene,
        upload_environment_geometry, separate_previous_instance_scene,
        !frame.geometry_draw_records_cpu.empty(),
        have_hero_contributors ? has_water_contributors : false,
        have_hero_contributors ? has_slime_contributors : false,
        has_distortion, capture_translucency_diagnostics,
        composite_gradient_read,
        owned_view.dynamic_lod_states.initialized,
        impl_->static_gpu_scene && impl_->static_gpu_scene->lod_states.initialized,
        static_cast<bool>(owned_view.dynamic_lod_states.prefix_source.resource),
        impl_->static_gpu_scene && static_cast<bool>(impl_->static_gpu_scene->lod_states.prefix_source.resource),
        use_visibility && !owned_view.visibility_targets_initialized, csm_required,
        has_authored_material_draw, has_masked_material_draw,
        has_static_authored_material_draw, has_static_masked_material_draw,
        use_native_reconstruction, impl_->config.bloom,
        fxaa_identity, !owned_view.view_targets_initialized,
        !typed_screen.empty() && screen_intensity > 0, !entity_surface_frame.Bytes().empty(),
        constants->vfx_decal_count.x != 0,
        impl_->config.motion_blur != GraphicsMotionBlur::Off, impl_->config.depth_of_field,
        impl_->config.color_grading, impl_->sdk_presentation.IsEnabled(),
        devtools_ui_hook,
        output_dependency_interval, source_output_ready,
        impl_->config.contact_shadows,
        active_features.adaptive_raster_enabled, active_features.adaptive_compute_enabled,
        overlap_ao_csm,
        active_features.ao_mode, active_features.gi_mode,
        active_features.reflection_mode, active_features.shadow_mode,
        static_cast<std::uint32_t>(std::ranges::count_if(impl_->environment_geometry_streams,
            [](const auto &stream) { return stream.upload_pending; })),
        translucency_diagnostics_sources,
        impl_->terrain_static_pages_current ? impl_->terrain_plane_needed : std::bitset<kTerrainPagePlaneCapacity>{}};
    std::vector<std::uint32_t> geometry_page_slots;
    std::array<bool, kClusterGeometryPageBegin> geometry_page_seen{};
    for (const auto &record : frame.geometry_draw_records_cpu)
    {
        if (record.page_slot >= geometry_page_seen.size() || !record.geometry_generation ||
            geometry_page_seen[record.page_slot]) continue;
        geometry_page_seen[record.page_slot] = true;
        geometry_page_slots.push_back(record.page_slot);
    }
    std::ranges::sort(geometry_page_slots);
    Result local_shadow_prepare_result = Result::Success();
    if (local_shadow_planned)
    {
        LocalShadowInputs local_shadow_input;
        if (!static_shadow_batch)
            return Result::Failure(ErrorCode::InvalidState, "hs_renderer_d3d12",
                "Local shadows have no prepared caster batch.");
        local_shadow_input.lights = frame_lights;
        local_shadow_input.camera_position = lod_eye;
        local_shadow_input.rendered_frame_id = owned_view.frame_number;
        local_shadow_input.opacity_owner = impl_->resident_generation_lease;
        const bool has_local_shadow_request = std::ranges::any_of(frame_lights, [](const auto &light) {
            return light.type != LightType::Directional && (light.shadow_flags & kLightShadowRequested) != 0;
        });
        if (has_local_shadow_request)
        {
            for (const auto &texture : impl_->shadow_opacity_textures)
            {
                if ((texture.materials & shadow_opacity_materials).none()) continue;
                const auto opacity_view = impl_->texture_streaming.View(texture.id);
                local_shadow_input.opacity_bindings.push_back({opacity_view.resource, opacity_view.revision, texture.id.value,
                    opacity_view.first_mip, opacity_view.resident_min_mip});
            }
            local_shadow_input.temporal_opacity_groups.reserve(bindings.size());
            for (const auto &binding : bindings)
            {
                const auto material = binding.source_material;
                local_shadow_input.temporal_opacity_groups.push_back(static_cast<std::uint8_t>(
                    material >= impl_->environment_material_variants.size() ||
                    impl_->environment_material_variants[material] == render_data::EnvironmentMaterialVariant::MaskedTwoSided));
            }
        }
        local_shadow_input.frame_slot = frame_slot;
        local_shadow_input.completed = impl_->graph_queue_executor.Completed();
        local_shadow_input.reset_cache = new_session;
        local_shadow_input.casters = ShadowCasterRange{static_shadow_batch->records, casters};
        local_shadow_input.stable_caster_owner = static_shadow_batch;
        local_shadow_input.stable_caster_revision = static_shadow_batch->revision;
        local_shadow_input.stable_draw_group_count = static_cast<std::uint32_t>(static_shadow_batch->bindings.size());
        local_shadow_input.draw_groups = groups;
        local_shadow_prepare_result = owned_view.local_shadows.PrepareFrameRecordData(
            std::move(local_shadow_input), local_shadow_plan);
    }
    cpu_timings.graph_local_shadow_prepare_us += stage_clock.Lap(graph_resource_detail_start);
    if (!local_shadow_prepare_result)
        return local_shadow_prepare_result;
    bool direct_contract_failed{};
    const auto shape_of = [&](AllocationResource *resource) {
        FrameGraphLayout::ResourceShape shape;
        if (resource && resource->resource)
        {
            if (resource->allocation)
                if (auto certified = resource->EnsureNativeContract(impl_->device.Get()); !certified)
                    direct_contract_failed = true;
            const auto *contract = resource->NativeContract();
            const auto desc = contract ? contract->description : resource->resource->GetDesc();
            shape.dimension = desc.Dimension; shape.format = desc.Format;
            shape.width = desc.Width; shape.height = desc.Height;
            shape.depth_or_array = desc.DepthOrArraySize; shape.mip_levels = desc.MipLevels;
            shape.sample_count = desc.SampleDesc.Count; shape.sample_quality = desc.SampleDesc.Quality;
            shape.layout = desc.Layout; shape.flags = desc.Flags;
            if (desc.Dimension == D3D12_RESOURCE_DIMENSION_BUFFER)
                shape.buffer_heap = contract ? contract->buffer_heap : D3D12_HEAP_TYPE_DEFAULT;
        }
        return shape;
    };
    const auto visit_direct_imports = [&](const auto &append_shape) {
    for (auto *resource : {&frame.upload, &frame.ui_upload, &frame.geometry_draw_records,
            &frame.skin_cache_vertices, &frame.skin_cache_bounds, &frame.static_visible_refs,
            &frame.static_draw_args, &frame.static_rejected_refs, &frame.static_rejected_args,
            &frame.static_retest_refs, &frame.static_retest_args, &frame.dynamic_visible_refs,
            &frame.dynamic_draw_args, &frame.ribbon_arguments}) append_shape(resource);
    append_shape(previous_skin_frame ? &previous_skin_frame->skin_cache_vertices : nullptr);
    for (auto *resource : {&impl_->environment_brdf_lut, &impl_->material_parameters,
            &impl_->mesh_material_bindings_gpu, &owned_view.dynamic_lod_states.states,
            &owned_view.dynamic_lod_states.prefix_source, &impl_->ribbon_history,
            &impl_->ribbon_previous, &impl_->particles, &impl_->particle_dead,
            &impl_->particle_counters, &impl_->contact_map, &impl_->indirect_arguments, &dynamic_scene,
            &owned_view.targets.depth, &owned_view.shadow_atlas, &owned_view.targets.gbuffer_base, &owned_view.targets.gbuffer_normal,
            &owned_view.targets.gbuffer_metadata, &owned_view.targets.gbuffer_material, &owned_view.targets.gbuffer_motion,
            &owned_view.targets.gbuffer_surface_history, &owned_view.targets.hdr_color, &owned_view.targets.subsurface_diffuse,
            &owned_view.targets.environment_specular,
            &owned_view.targets.oit_accumulation, &owned_view.targets.oit_revealage, &owned_view.targets.post_a, &owned_view.targets.post_b,
            &owned_view.targets.display_linear, &owned_view.targets.composite_hdr,
            &owned_view.exposure_value, &owned_view.initial_exposure,
            &owned_view.targets.visibility_ids, &owned_view.targets.visibility_front_face, &owned_view.targets.visibility_pixels,
            &owned_view.targets.visibility_counts, &owned_view.targets.visibility_dispatch_args,
            &impl_->vfx_gradient, &impl_->vfx_noise_volume, &impl_->vfx_stbn_scalar,
            &impl_->vfx_fracture_decals, &impl_->vfx_organic_decals,
            &impl_->archer_diffuse, &impl_->archer_normal, &impl_->monster_basecolor,
            &impl_->monster_emissive, &impl_->monster_ram, &impl_->family_diffuse,
            &impl_->family_normal}) append_shape(resource);
    if (separate_previous_instance_scene)
        append_shape(&previous_instance_snapshot->scene);
    for (auto &resource : impl_->particle_alive) append_shape(&resource);
    for (auto &resource : owned_view.targets.material_sidecars) append_shape(&resource);
    for (auto &resource : owned_view.targets.temporal_history) append_shape(&resource);
    for (auto &resource : owned_view.targets.hzb_history) append_shape(&resource);
    for (auto &resource : owned_view.ui.textures) append_shape(&resource);
    if (redraw_ui)
        for (auto &page : owned_view.ui.atlas) append_shape(&page.buffer);
    append_shape(&impl_->terrain_frame_sections[frame_slot]);
    append_shape(&impl_->terrain_frame_mips[frame_slot]);
    append_shape(&visibility_frame.raster_records);
    append_shape(static_scene && impl_->static_gpu_scene ? &impl_->static_gpu_scene->instances : nullptr);
    append_shape(static_scene && impl_->static_gpu_scene && impl_->static_gpu_scene->refs
        ? &impl_->static_gpu_scene->refs->storage : nullptr);
    append_shape(impl_->static_gpu_scene ? &impl_->static_gpu_scene->lod_states.states : nullptr);
    append_shape(impl_->static_gpu_scene ? &impl_->static_gpu_scene->lod_states.prefix_source : nullptr);
    for (auto &stream : impl_->environment_geometry_streams)
        if (stream.upload_pending) append_shape(&stream.candidate.storage);
    for (const auto page_slot : geometry_page_slots)
        if (const auto *page = impl_->FindGeometryPage(page_slot))
            append_shape(&const_cast<GeometryPageGpu *>(page)->storage);
    };
    bool direct_shapes_ready{};
    const auto collect_direct_shapes = [&] {
        auto &shapes = impl_->graph_direct_shapes_scratch;
        auto &aliases = impl_->graph_alias_scratch;
        shapes.clear();
        aliases.clear();
        visit_direct_imports([&](AllocationResource *resource) {
            aliases.push_back({resource ? resource->resource.Get() : nullptr,
                static_cast<std::uint32_t>(shapes.size()), 0u});
            shapes.push_back(shape_of(resource));
        });
        render_graph::CanonicalizeResourceAliases(aliases);
        for (const auto &alias : aliases) shapes[alias.index].alias_group = alias.group;
        aliases.clear();
        direct_shapes_ready = true;
    };
    const auto matches_direct_shapes = [&](const std::vector<FrameGraphLayout::ResourceShape> &saved) {
        if (!direct_shapes_ready) collect_direct_shapes();
        return saved == impl_->graph_direct_shapes_scratch && !direct_contract_failed;
    };
    // A value-only first gate precedes the stateful GI and probe record
    // preparation. Later guide and import checks must also qualify a restore.
    const bool previous_view_valid = owned_view.temporal_history_valid || owned_view.hzb_history_valid;
    AmbientOcclusionConstants ambient_constants;
    DirectX::XMStoreFloat4x4(&ambient_constants.world_to_view,
        camera_relative_view);
    DirectX::XMStoreFloat4x4(&ambient_constants.projection,
        projection * jitter_translation);
    DirectX::XMFLOAT4X4 ao_inverse_projection;
    DirectX::XMStoreFloat4x4(&ao_inverse_projection,
        DirectX::XMMatrixInverse(nullptr, DirectX::XMLoadFloat4x4(&ambient_constants.projection)));
    ambient_constants.view_xy = {ao_inverse_projection._11, ao_inverse_projection._22,
        ao_inverse_projection._41, ao_inverse_projection._42};
    ambient_constants.view_depth = {ao_inverse_projection._33, ao_inverse_projection._43,
        ao_inverse_projection._34, ao_inverse_projection._44};
    ambient_constants.previous_depth_parameters = previous_view_valid
        ? owned_view.previous_projection_depth
        : DirectX::XMFLOAT4{lod_projection._33, lod_projection._34, lod_projection._43, lod_projection._44};
    ambient_constants.jitter_uv = constants->surface_jitter_uv;
    ambient_constants.toward_light = primary_sun
        ? DirectX::XMFLOAT4{-primary_sun->direction.x, -primary_sun->direction.y, -primary_sun->direction.z, 0}
        : DirectX::XMFLOAT4{0, 0, 0, 0};
    const auto matches_target_shapes = [&](const FrameGraphLayout &saved) {
        if (!owned_view.adaptive_shading.MatchesShape(saved.adaptive)) return false;
        if (!owned_view.ambient_occlusion.MatchesShape(saved.ambient,
                !(owned_view.temporal_history_valid || owned_view.hzb_history_valid) || new_session,
                overlap_ao_csm ? QueueHint::Compute : QueueHint::Direct,
                owned_view.state.render_active, ambient_constants.view_depth)) return false;
        if (!owned_view.subsurface.MatchesShape(saved.subsurface)) return false;

        if (!owned_view.screen_reflections.MatchesShape(saved.reflections,
                !(owned_view.temporal_history_valid || owned_view.hzb_history_valid) || new_session,
                owned_view.frame_number, saved.ambient.ao, impl_->material_sidecar_layout.plane_count)) return false;

        if (constants->vfx_decal_count.x)
        {
            if (!owned_view.decal_surface.MatchesShape(saved.decal_surface, true)) return false;
        }
        if (!typed_screen.empty() && screen_intensity > 0)
        {
            const bool active = std::ranges::any_of(typed_screen,
                [](const auto &command) { return command.alpha != 0; });
            if (!owned_view.screen_overlay.MatchesShape(saved.screen_overlay, active)) return false;
        }
        const bool pre_bloom = impl_->config.motion_blur != GraphicsMotionBlur::Off ||
            impl_->config.depth_of_field;
        const bool pre_tone_map = impl_->config.color_grading;
        if (!MatchesPostSubgraphShape(impl_->config.bloom, fxaa_identity,
                !owned_view.view_targets_initialized, pre_bloom, pre_tone_map,
                devtools_ui_hook, saved.post)) return false;
        const bool transparent_guide_state = have_hero_contributors &&
            owned_view.translucency.AllocatedBytes() != 0;
        if (pre_bloom)
        {
            if (!owned_view.hdr_post.MatchesMotionShape(saved.hdr_motion, transparent_guide_state)) return false;
        }
        if (pre_tone_map)
        {
            if (!owned_view.hdr_post.MatchesGradeShape(saved.hdr_grade, pre_bloom)) return false;
        }
        if (use_native_reconstruction)
        {
            const bool screen_overlay_active = screen_intensity != 0 && std::ranges::any_of(typed_screen,
                [](const auto &command) { return command.alpha != 0; });
            if (!owned_view.reconstruction_guides.MatchesShape(saved.reconstruction_guides,
                    owned_view.reconstruction_provider->UsesExternalQueue(),
                    owned_view.reconstruction_plan.effective_provider.value,
                    transparent_guide_state, screen_overlay_active)) return false;
        }
        if (impl_->sdk_presentation.IsEnabled())
        {
            const bool presentation_transparent = !use_native_reconstruction && transparent_guide_state;
            if (!impl_->presentation_guides.MatchesShape(saved.presentation_guides, 900, 901, 902,
                    presentation_transparent) ||
                !impl_->presentation_guides.MatchesTagShape(saved.presentation_tag, 904)) return false;
        }
        return true;
    };
    LocalProbeRuntimeFrameInputs local_probe_inputs;
    LocalProbeRuntimeFramePlan local_probe_plan;
    local_probe_inputs.scene = static_scene;
    local_probe_inputs.static_instance_generation = impl_->static_gpu_scene
        ? impl_->static_gpu_scene->instance_generation : 0;
    local_probe_inputs.foliage_density = foliage_density;
    local_probe_inputs.frame_constants = constants;
    std::array<LocalProbePageRevision, kEnvironmentMaterialNames.size() + 1> page_revisions;
    if (impl_->local_probes.AllocatedBytes() && static_scene && impl_->static_gpu_scene)
    {
        for (std::size_t material = 0; material < page_revisions.size(); ++material)
        {
            const auto &page = material == kEnvironmentMaterialNames.size()
                ? impl_->procedural_geometry : *bucket_pages[material * 3];
            page_revisions[material] = {page.page_slot,page.generation,page.index_count,
                page.source_digest,page.metadata.bounds};
        }
        local_probe_inputs.page_revisions = page_revisions;
    }
    if (auto prepared = impl_->local_probes.PrepareFrameRecordData(
            local_probe_inputs, local_probe_plan); !prepared) return prepared;
    const bool volumetric_reset_history = !previous_view_valid || new_session;
    VolumetricCamera retained_volumetric_camera;
    retained_volumetric_camera.inverse_view_projection = camera_relative_inverse_view_projection;
    DirectX::XMStoreFloat4x4(&retained_volumetric_camera.view_projection, camera_relative_clip);
    DirectX::XMStoreFloat4x4(&retained_volumetric_camera.world_to_view,
        camera_relative_view);
    retained_volumetric_camera.origin = lod_eye;
    retained_volumetric_camera.near_plane = near_plane;
    retained_volumetric_camera.far_plane = far_plane;
    const auto retained_volumetric_previous_camera = owned_view.previous_volumetric_camera.near_plane > 0
        ? owned_view.previous_volumetric_camera : retained_volumetric_camera;
    VolumetricRevisions retained_volumetric_revisions{};
    const bool projected_volumetric_shadows = primary_sun &&
        owned_view.virtual_shadows.AllocatedBytes() != 0;
    if (impl_->config.volumetric_quality != GraphicsOptionalQuality::Off)
    {
        retained_volumetric_revisions.scene = local_probe_plan.revisions.static_layout;
        retained_volumetric_revisions.probe_material = local_probe_plan.revisions.material;
        retained_volumetric_revisions.probe_environment = local_probe_plan.revisions.environment;
        retained_volumetric_revisions.dynamic_scene = impl_->dynamic_scene_slots.ContentRevision();
        retained_volumetric_revisions.light = local_probe_plan.revisions.light;
        const auto mix_volumetric_revision = [](std::uint64_t &hash, std::uint64_t value) {
            hash = (hash ^ value) * 1099511628211ull;
        };
        for (const auto &source : frame_lights)
        {
            mix_volumetric_revision(retained_volumetric_revisions.light, source.stable_id);
            mix_volumetric_revision(retained_volumetric_revisions.light, source.generation);
            mix_volumetric_revision(retained_volumetric_revisions.light, source.revision);
            for (const auto value : {source.direction.x, source.direction.y, source.direction.z,
                    source.color.x, source.color.y, source.color.z, source.position.x, source.position.y,
                    source.position.z, source.quantity, source.range,
                    source.emitter_radius, source.inner_cone_radians, source.outer_cone_radians})
                mix_volumetric_revision(retained_volumetric_revisions.light, std::bit_cast<UINT>(value));
            mix_volumetric_revision(retained_volumetric_revisions.light, static_cast<UINT>(source.type));
            mix_volumetric_revision(retained_volumetric_revisions.light, static_cast<UINT>(source.unit));
            mix_volumetric_revision(retained_volumetric_revisions.light, source.shadow_flags);
        }
        retained_volumetric_revisions.volume = volumetric_revision;
    }
    VolumetricShapeInput projected_volumetric_shape{};
    if (impl_->config.volumetric_quality != GraphicsOptionalQuality::Off)
    {
        projected_volumetric_shape.frame_slot = frame_slot;
        projected_volumetric_shape.volume_count = volumetric_media.size();
        if (!active_hero_volumes.empty())
        {
            projected_volumetric_shape.hero_volumes = canonical_frame.hero_volumes;
            projected_volumetric_shape.hero_blue_noise = impl_->vfx_stbn_scalar.resource.Get();
            projected_volumetric_shape.hero_gradient = impl_->vfx_gradient.resource.Get();
            projected_volumetric_shape.hero_noise_volume = impl_->vfx_noise_volume.resource.Get();
        }
        projected_volumetric_shape.reset_history = volumetric_reset_history;
        projected_volumetric_shape.frame_index = owned_view.frame_number;
        projected_volumetric_shape.revisions = retained_volumetric_revisions;
        projected_volumetric_shape.previous_camera = &retained_volumetric_previous_camera;
        projected_volumetric_shape.compact_shadow = csm_required;
    }
    projected_volumetric_shape.shadows = projected_volumetric_shadows;
    projected_volumetric_shape.local_shadows = local_shadow_planned;
    const auto matches_volumetric_layout = [&](const FrameGraphLayout &saved) {
        return owned_view.volumetrics.MatchesShape(projected_volumetric_shape,
            saved.volumetrics,saved.local_probe.service.published);
    };
    FrameGraphLayout *source_candidate{};
    std::array<FrameGraphLayout *, RenderGraphBuilder::RetainedPlanCapacity> source_candidates;
    std::size_t source_candidate_count{};
    for (auto &saved : impl_->graph_layouts)
    {
        if (!saved.handle || !saved.certified_imports || saved.early != early_key ||
            saved.geometry_page_slots != geometry_page_slots)
            continue;
        // Newest compatible wins; stable insertion preserves the original tie order.
        auto insert_at = source_candidate_count;
        while (insert_at > 0 && source_candidates[insert_at - 1]->last_used < saved.last_used)
        {
            source_candidates[insert_at] = source_candidates[insert_at - 1];
            --insert_at;
        }
        source_candidates[insert_at] = &saved;
        ++source_candidate_count;
    }
    const bool light_grid_clustered = std::ranges::any_of(frame_lights,
        [](const LightView &light) { return light.type != LightType::Directional; });
    for (std::size_t candidate_index = 0; candidate_index < source_candidate_count; ++candidate_index)
    {
        auto &saved = *source_candidates[candidate_index];
        if (!matches_direct_shapes(saved.direct_import_shapes) ||
            !impl_->texture_streaming.MatchesLayout(saved.texture_streaming) ||
            !impl_->texture_feedback.MatchesLayout(frame_slot, saved.texture_feedback) ||
            !owned_view.light_list.MatchesLayout(saved.light_list, frame_slot, frame_lights.size(), light_grid_clustered) ||
            !impl_->lighting_probe.MatchesLayout(saved.probe) ||
            !impl_->cluster_runtime || cluster_record != saved.cluster.record ||
            !matches_target_shapes(saved))
            continue;
        if (primary_sun && owned_view.virtual_shadows.AllocatedBytes() != 0)
        {
            if (!owned_view.virtual_shadows.MatchesShape(shadow_plan, true,
                    saved.virtual_shadows))
            {
                continue;
            }
        }
        else if (saved.virtual_shadows.target_generation)
        {
            continue;
        }
        if (local_shadow_planned)
        {
            if (!owned_view.local_shadows.MatchesShape(local_shadow_plan, true,
                    saved.local_shadows))
            {
                continue;
            }
        }
        else if (saved.local_shadows.storage_generation)
        {
            continue;
        }
        if (have_hero_contributors && owned_view.translucency.AllocatedBytes() != 0)
        {
            if (!saved.hero.target_generation)
            {
                continue;
            }
            if (!owned_view.translucency.MatchesShape(saved.hero, has_water_contributors,
                    has_slime_contributors, translucency_diagnostics_contributor_count))
            {
                continue;
            }
        }
        else if (saved.hero.target_generation)
        {
            continue;
        }
        if (impl_->config.volumetric_quality != GraphicsOptionalQuality::Off)
        {
            if (!matches_volumetric_layout(saved))
            {
                continue;
            }
        }
        else if (saved.volumetrics.storage_generation)
        {
            continue;
        }
        source_candidate = &saved;
        break;
    }
    HlodRuntimeFrameRecordData hlod_record;
    if (auto prepared = impl_->PrepareHlodFrameRecordData(view_input, frame_slot,
            demand_views.ActiveMask(),
            source_candidate ? source_candidate->hlod_input_geometry_records : ResourceVersion{},
            source_candidate ? source_candidate->hlod_input_static_instances : ResourceVersion{},
            source_candidate ? source_candidate->hlod.selection.guides[2] : ResourceVersion{},
            hlod_record); !prepared) return prepared;
    if (source_candidate && !impl_->MatchesHlodFrameLayout(hlod_record, source_candidate->hlod))
    {
        source_candidate = nullptr;
    }
    cpu_timings.graph_resource_scene_hlod_us += stage_clock.Lap(graph_resource_detail_start);
    if (source_candidate)
    {
        local_probe_inputs.completed = impl_->graph_queue_executor.Completed();
        if (!impl_->local_probes.MatchesLayout(local_probe_inputs,
                local_probe_plan, source_candidate->local_probe))
            source_candidate = nullptr;
    }
    // GetBuffer publishes a DXGI-owned swapchain surface. Its owner guarantees
    // that it is independent of application placed heaps; retain only value
    // metadata while back_buffers owns the COM lifetime.
    auto *native_back_buffer = frame_output.Get();
    if (!native_back_buffer)
        return Result::Failure(ErrorCode::InvalidState, "hs_renderer_d3d12",
            "Current swapchain buffer is missing.");
    if (back_buffer_contract.native_resource != native_back_buffer ||
        back_buffer_contract_device != impl_->device.Get() ||
        back_buffer_contract.description.Width != owned_view.width ||
        back_buffer_contract.description.Height != owned_view.height ||
        back_buffer_contract.description.Format != owned_view.display_state.format)
    {
        ComPtr<IUnknown> resource_identity, owner_identity;
        if (FAILED(native_back_buffer->QueryInterface(IID_PPV_ARGS(&resource_identity))))
            return Result::Failure(ErrorCode::InvalidState, "hs_renderer_d3d12",
                "Cannot certify the current swapchain buffer owner.");
        ComPtr<IUnknown> renderer_device_identity;
        if (FAILED(impl_->device->QueryInterface(IID_PPV_ARGS(&renderer_device_identity))))
            return Result::Failure(ErrorCode::InvalidState, "hs_renderer_d3d12",
                "Cannot identify the renderer device for the output contract.");
        if (impl_->sdk_presentation.PresentationOwner() == SdkPresentationOwner::None)
            // Native DXGI buffers come from the swapchain created with our owned presentation queue.
            owner_identity = renderer_device_identity;
        else if (FAILED(native_back_buffer->GetDevice(IID_PPV_ARGS(&owner_identity))) ||
            renderer_device_identity.Get() != owner_identity.Get())
            return Result::Failure(ErrorCode::InvalidState, "hs_renderer_d3d12",
                "Output buffer belongs to a different device.");
        auto &generation = back_buffer_contract_generation;
        if (++generation == 0) ++generation;
        back_buffer_contract = {};
        back_buffer_contract.native_resource = native_back_buffer;
        back_buffer_contract.resource_identity = resource_identity.Get();
        back_buffer_contract.device_identity = owner_identity.Get();
        back_buffer_contract.description = native_back_buffer->GetDesc();
        back_buffer_contract.generation = generation;
        back_buffer_contract.backing = NativeBackingKind::DxgiSwapchain;
        back_buffer_contract_device = impl_->device.Get();
    }
    const bool restored_graph = source_candidate &&
        impl_->graph.RestorePlan(source_candidate->handle);
    if (!restored_graph) impl_->graph.Reset();
    cpu_timings.graph_frontend_reused = restored_graph;
    std::optional<FrameGraphLayout> cold_graph_layout;
    FrameGraphLayout &pending_graph_layout = restored_graph
        ? *source_candidate : cold_graph_layout.emplace();
    if (!restored_graph)
    {
        pending_graph_layout.early = early_key;
        pending_graph_layout.geometry_page_slots = geometry_page_slots;
        // Provider preparation may have replaced direct resources after a rejected candidate.
        collect_direct_shapes();
        pending_graph_layout.direct_import_shapes = impl_->graph_direct_shapes_scratch;
        if (direct_contract_failed)
            return Result::Failure(ErrorCode::InvalidState, "hs_renderer_d3d12",
                "Current allocation owner could not certify its native import shape.");
    }
    std::vector<TextureStreamingGraphBinding> texture_bindings;

    const auto streaming_result = restored_graph
        ? impl_->texture_streaming.BindRetained(impl_->graph, pending_graph_layout.texture_streaming, texture_bindings)
        : impl_->texture_streaming.ImportViews(impl_->graph, texture_bindings, &pending_graph_layout.texture_streaming);
    if (!streaming_result) return streaming_result;
    alignas(std::max_align_t) std::array<std::byte, 16 * 1024> graph_resource_scratch;
    std::pmr::monotonic_buffer_resource graph_resource_arena{
        graph_resource_scratch.data(), graph_resource_scratch.size()};
    std::pmr::unordered_map<ID3D12Resource *, ResourceHandle> canonical_textures{
        &graph_resource_arena};
    canonical_textures.reserve(texture_bindings.size());
    for (const auto &binding : texture_bindings)
        if (binding.sampled.resource)
            canonical_textures.emplace(impl_->texture_streaming.View(binding.texture).resource, binding.sampled.resource);
    ResourceVersion texture_metadata;
    auto &feedback_layout = pending_graph_layout.texture_feedback;
    const auto imported_feedback = impl_->texture_feedback.ImportMetadata(impl_->graph, frame_slot,
        feedback_layout, restored_graph, texture_metadata);
    if (!imported_feedback) return imported_feedback;
    ResourceVersion feedback_requests;
    const auto clear_feedback = impl_->texture_feedback.AddClearPass(impl_->graph, frame_slot,
        feedback_layout, restored_graph, feedback_requests);
    if (!clear_feedback) return clear_feedback;
    ResourceVersion terrain_section_version;
    std::vector<const TextureStreamingGraphBinding *> material_texture_bindings, terrain_texture_bindings;
    material_texture_bindings.reserve(texture_bindings.size());
    terrain_texture_bindings.reserve(impl_->terrain_plane_stream_ids.size());
    std::pmr::vector<std::uint8_t> texture_sampling_domains(texture_bindings.size(), 0, &graph_resource_arena);
    for (std::size_t plane = 0; plane < impl_->terrain_plane_stream_ids.size(); ++plane)
        texture_sampling_domains[impl_->terrain_plane_stream_ids[plane].value - 1u] =
            impl_->terrain_static_pages_current && impl_->terrain_plane_needed[plane] ? 2u : 1u;
    for (const auto &binding : texture_bindings)
    {
        if (!binding.sampled.resource) continue;
        const auto domain = texture_sampling_domains[binding.texture.value - 1u];
        if (domain == 0u)
            material_texture_bindings.push_back(&binding);
        else if (domain == 2u)
            terrain_texture_bindings.push_back(&binding);
    }
    FrameGraphImports imports{.graph = impl_->graph, .device = impl_->device.Get(),
        .slots = pending_graph_layout.imports, .canonical_textures = canonical_textures,
        .imported = decltype(FrameGraphImports::imported){&graph_resource_arena}, .restored = restored_graph};
    imports.imported.reserve(128);
    if (impl_->terrain_frame_sections[frame_slot].resource)
        terrain_section_version = impl_->graph.Version(imports.Buffer(impl_->terrain_frame_sections[frame_slot],
            Access::ShaderRead, "TerrainSurfaceSections"));
    MaterialSamplingReads material_sampling{.material_textures = material_texture_bindings,
        .terrain_textures = terrain_texture_bindings, .terrain_sections = terrain_section_version,
        .texture_metadata = texture_metadata, .feedback_requests = restored_graph ? nullptr : &feedback_requests};
    if (impl_->terrain_frame_mips[frame_slot].resource)
        material_sampling.terrain_mips = impl_->graph.Version(imports.Buffer(impl_->terrain_frame_mips[frame_slot],
            Access::ShaderRead, "TerrainSurfaceMipMetadata"));
    const auto environment_brdf_lut = imports.Texture(
        impl_->environment_brdf_lut, Access::ShaderRead, "EnvironmentBrdfLut");
    const auto material_parameter_buffer = imports.Buffer(
        impl_->material_parameters, Access::ShaderRead, "MaterialParameters");
    const auto material_parameter_version = impl_->graph.Version(material_parameter_buffer);
    const auto hero_binding_buffer = imports.Buffer(impl_->mesh_material_bindings_gpu, Access::AllShaderRead,
        "MeshMaterialBindings");
    const auto hero_binding_version = impl_->graph.Version(hero_binding_buffer);
    if (!entity_surface_frame.Bytes().empty())
    {
        material_sampling.entity_surface_noise = impl_->graph.Version(imports.Texture(
            impl_->vfx_noise_volume, Access::AllShaderRead, "EntitySurfaceNoiseVolume"));
        material_sampling.entity_surface_gradient = impl_->graph.Version(imports.Texture(
            impl_->vfx_gradient, Access::AllShaderRead, "EntitySurfaceGradient"));
        material_sampling.entity_surface_stbn = impl_->graph.Version(imports.Texture(
            impl_->vfx_stbn_scalar, Access::AllShaderRead, "EntitySurfaceStbn"));
    }
    auto &dynamic_lod_state = owned_view.dynamic_lod_states;
    auto *static_lod_state = static_scene && impl_->static_gpu_scene
        ? &impl_->static_gpu_scene->lod_states : nullptr;
    const auto dynamic_lod_buffer = imports.Buffer(dynamic_lod_state.states,
        dynamic_lod_state.initialized ? Access::UnorderedWrite : Access::CopyDest, "DynamicLodStates");
    BufferHandle static_lod_buffer{}, dynamic_lod_prefix{}, static_lod_prefix{};
    if (static_lod_state)
        static_lod_buffer = imports.Buffer(static_lod_state->states,
            static_lod_state->initialized ? Access::UnorderedWrite : Access::CopyDest, "StaticLodStates");
    if (dynamic_lod_state.prefix_source.resource)
        dynamic_lod_prefix = imports.Buffer(dynamic_lod_state.prefix_source, Access::UnorderedWrite,
            "DynamicLodPrefix");
    if (static_lod_state && static_lod_state->prefix_source.resource)
        static_lod_prefix = imports.Buffer(static_lod_state->prefix_source, Access::UnorderedWrite,
            "StaticLodPrefix");
    auto dynamic_lod_version = impl_->graph.Version(dynamic_lod_buffer);
    auto static_lod_version = impl_->graph.Version(static_lod_buffer);
    const bool initialize_dynamic_lod = !dynamic_lod_state.initialized;
    const bool initialize_static_lod = static_lod_state && !static_lod_state->initialized;
    struct GeometryStreamUploadGraph
    {
        Impl::EnvironmentGeometryStream *stream{};
        BufferHandle buffer{};
        ResourceVersion version{};
    };
    std::vector<GeometryStreamUploadGraph> environment_geometry_uploads;
    for (auto &stream : impl_->environment_geometry_streams)
    {
        if (!stream.upload_pending) continue;
        GeometryStreamUploadGraph upload{&stream};
        auto &candidate = stream.candidate;
        upload.buffer = imports.Buffer(candidate.storage, Access::CopyDest, "GeometryStreamPage");
        upload.version = impl_->graph.Version(upload.buffer);
        environment_geometry_uploads.push_back(upload);
    }
    const TextureHandle distortion_vectors = has_distortion
        ? (restored_graph ? pending_graph_layout.distortion : impl_->graph.CreateTexture(
              {owned_view.render_width, owned_view.render_height, DXGI_FORMAT_R16G16B16A16_FLOAT,
               D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET}, "VFX Distortion Vectors"))
        : TextureHandle{};
    if (!restored_graph) pending_graph_layout.distortion = distortion_vectors;
    const auto ribbon_history = imports.Buffer(impl_->ribbon_history, Access::UnorderedWrite, "RibbonHistory");
    const auto ribbon_previous = imports.Buffer(impl_->ribbon_previous, Access::UnorderedWrite, "RibbonPrevious");
    const auto ribbon_arguments = imports.Buffer(frame.ribbon_arguments, Access::UnorderedWrite, "RibbonArguments");
    const auto contact_map = imports.Buffer(impl_->contact_map, Access::UnorderedWrite, "ContactMap");
    const RibbonDrawPass ribbon_draws{
        .oit_pipeline = impl_->ribbon_oit_pipeline.Get(),
        .additive_pipeline = impl_->ribbon_add_pipeline.Get(),
        .signature = impl_->ribbon_draw_signature.Get(),
        .arguments = frame.ribbon_arguments.resource.Get(),
        .outputs = upload_address + frame_upload.ribbon_output_offset,
        .previous = impl_->ribbon_previous.resource->GetGPUVirtualAddress(),
        .skin_table = view_bindings.tables.ribbon_skin,
        .additive_count = static_cast<std::uint32_t>(std::ranges::find_if(ribbon_outputs,
            [](const GpuRibbonOutput &output) { return (output.metadata[3] & 1u) != 0; }) - ribbon_outputs.begin()),
        .total_count = static_cast<std::uint32_t>(ribbon_outputs.size()),
    };
    const auto particles = imports.Buffer(impl_->particles, Access::UnorderedWrite, "Particles");
    const auto particle_input_index = impl_->particle_input_is_a ? 0u : 1u;
    const auto particle_output_index = particle_input_index ^ 1u;
    const auto particle_alive_input = imports.Buffer(impl_->particle_alive[particle_input_index], Access::UnorderedWrite, "ParticleAliveInput");
    const auto particle_alive_output = imports.Buffer(impl_->particle_alive[particle_output_index], Access::UnorderedWrite, "ParticleAliveOutput");
    const auto particle_dead = imports.Buffer(impl_->particle_dead, Access::UnorderedWrite, "ParticleDead");
    const auto particle_counters = imports.Buffer(impl_->particle_counters, Access::UnorderedWrite, "ParticleCounters");
    const auto indirect_arguments = imports.Buffer(impl_->indirect_arguments, Access::UnorderedWrite, "IndirectArguments");
    const auto dynamic_instances_buffer = imports.Buffer(dynamic_scene,
        current_instance_snapshot->initialized ? Access::ShaderRead : Access::CopyDest,
        "DynamicSceneInstances");
    BufferHandle previous_instance_snapshot_buffer{};
    ResourceVersion previous_instance_snapshot_version{};
    if (separate_previous_instance_scene)
    {
        previous_instance_snapshot_buffer = imports.Buffer(previous_instance_snapshot->scene,
            Access::CopyDest, "PreviousInstanceSnapshot");
        previous_instance_snapshot_version = impl_->graph.Version(previous_instance_snapshot_buffer);
    }
    const auto geometry_records = imports.Buffer(frame.geometry_draw_records, Access::CopyDest,
                                                "GeometryDrawRecords");
    std::vector<GeometryPageGraph> geometry_pages;
    geometry_pages.reserve(geometry_page_slots.size());
    for (const auto page_slot : geometry_page_slots)
    {
        const auto *page = impl_->FindGeometryPage(page_slot);
        if (!page)
            return Result::Failure(ErrorCode::InvalidState, "hs_renderer_d3d12",
                                   "Geometry graph has no page for a prepared draw record.");
        GeometryPageGraph entry{page};
        entry.version = impl_->graph.Version(imports.Buffer(
            const_cast<AllocationResource &>(page->storage), Access::VertexShaderRead, "GeometryPage"));
        geometry_pages.push_back(entry);
    }
    BufferHandle skin_cache_buffer{};
    if (have_skinned_instances)
        skin_cache_buffer = imports.Buffer(frame.skin_cache_vertices, frame.skin_cache_vertex_read ? Access::ShaderRead : Access::UnorderedWrite, "SkinCacheVertices");
    BufferHandle skin_bounds_buffer{};
    if (have_skinned_instances)
        skin_bounds_buffer = imports.Buffer(frame.skin_cache_bounds,
            frame.skin_cache_bounds_read ? Access::ShaderRead : Access::UnorderedWrite,
            "SkinCacheBounds");
    BufferHandle previous_skin_cache_buffer{};
    if (have_skinned_instances && previous_skin_frame_valid)
        previous_skin_cache_buffer = imports.Buffer(previous_skin_frame->skin_cache_vertices, Access::ShaderRead, "PreviousSkinCacheVertices");
    BufferHandle static_instances_buffer{};
    if (static_scene && impl_->static_gpu_scene)
        static_instances_buffer = imports.Buffer(impl_->static_gpu_scene->instances, impl_->static_gpu_scene->submitted ? Access::ShaderRead : Access::CopyDest, "StaticSceneInstances");
    BufferHandle static_refs_buffer{};
    if (static_scene && impl_->static_gpu_scene && impl_->static_gpu_scene->refs)
        static_refs_buffer = imports.Buffer(impl_->static_gpu_scene->refs->storage,
            upload_static_refs ? Access::CopyDest : Access::AllShaderRead, "StaticSceneDrawRefs");
    const auto static_visible_refs = imports.Buffer(frame.static_visible_refs, Access::UnorderedWrite, "StaticVisibleRefs");
    const auto static_draw_args = imports.Buffer(frame.static_draw_args, Access::UnorderedWrite, "StaticDrawArguments");
    const auto dynamic_visible_refs = imports.Buffer(frame.dynamic_visible_refs, Access::UnorderedWrite, "DynamicVisibleRefs");
    const auto dynamic_draw_args = imports.Buffer(frame.dynamic_draw_args, Access::UnorderedWrite, "DynamicDrawArguments");
    const auto static_rejected_refs = imports.Buffer(frame.static_rejected_refs, Access::UnorderedWrite, "StaticRejectedRefs");
    const auto static_rejected_args = imports.Buffer(frame.static_rejected_args, Access::UnorderedWrite, "StaticRejectedArguments");
    const auto static_retest_refs = imports.Buffer(frame.static_retest_refs, Access::UnorderedWrite, "StaticRetestRefs");
    const auto static_retest_args = imports.Buffer(frame.static_retest_args, Access::UnorderedWrite, "StaticRetestArguments");
    const auto hzb_write_index = owned_view.hzb_read_index ^ 1u;
    const auto previous_hzb = imports.Buffer(owned_view.targets.hzb_history[owned_view.hzb_read_index], Access::ComputeRead, "PreviousHZB");
    const auto current_hzb = imports.Buffer(owned_view.targets.hzb_history[hzb_write_index], Access::ComputeRead, "CurrentHZB");
    const auto initial_depth_access =
        owned_view.transient_textures_common ? Access::Common : Access::DepthWrite;
    const auto initial_color_access =
        owned_view.transient_textures_common ? Access::Common : Access::ShaderRead;
    TextureHandle shadow{};
    const auto depth =
        imports.Texture(owned_view.targets.depth, initial_depth_access, "Depth");
    const auto gbuffer_base = imports.Texture(owned_view.targets.gbuffer_base, initial_color_access, "GBufferBase");
    const auto gbuffer_normal = imports.Texture(owned_view.targets.gbuffer_normal, initial_color_access, "GBufferNormal");
    const auto gbuffer_metadata = imports.Texture(owned_view.targets.gbuffer_metadata, initial_color_access, "GBufferMetadata");
    const auto hdr = imports.Texture(owned_view.targets.hdr_color, initial_color_access, "HdrColor");
    const auto subsurface_diffuse = owned_view.targets.subsurface_diffuse.resource
        ? imports.Texture(owned_view.targets.subsurface_diffuse, initial_color_access, "SubsurfaceDiffuse") : TextureHandle{};
    const auto environment_specular = owned_view.targets.environment_specular.resource
        ? imports.Texture(owned_view.targets.environment_specular, initial_color_access, "EnvironmentSpecular") : TextureHandle{};
    const auto oit_accumulation = imports.Texture(owned_view.targets.oit_accumulation, initial_color_access, "OitAccumulation");
    const auto oit_revealage = imports.Texture(owned_view.targets.oit_revealage, initial_color_access, "OitRevealage");
    const auto post_a = imports.Texture(owned_view.targets.post_a, initial_color_access, "PostA");
    const auto gbuffer_material = imports.Texture(owned_view.targets.gbuffer_material, initial_color_access, "GBufferMaterial");
    const auto gbuffer_motion = imports.Texture(owned_view.targets.gbuffer_motion, initial_color_access, "GBufferMotion");
    const auto gbuffer_surface_history = imports.Texture(owned_view.targets.gbuffer_surface_history,
        initial_color_access, "SurfaceHistory");
    std::array<ResourceVersion, 2> material_sidecar_versions{};
    constexpr std::array<std::string_view, 2> kSidecarNames{"MaterialSidecar0", "MaterialSidecar1"};
    for (std::uint32_t plane = 0; plane < impl_->material_sidecar_layout.plane_count; ++plane)
    {
        const auto access = !owned_view.material_sidecars_initialized && impl_->enhanced
            ? Access::Common : Access::ShaderRead;
        const auto handle = imports.Texture(owned_view.targets.material_sidecars[plane], access,
                                           kSidecarNames[plane]);
        material_sidecar_versions[plane] = impl_->graph.Version(handle);
    }
    const auto post_b = owned_view.targets.post_b.resource
        ? imports.Texture(owned_view.targets.post_b, initial_color_access, "PostB") : TextureHandle{};
    const auto temporal_initial_access = owned_view.temporal_targets_initialized
        ? Access::ShaderRead
        : (impl_->enhanced ? Access::Common : Access::ShaderRead);
    const auto temporal_read = owned_view.targets.temporal_history[temporal_read_index].resource ? imports.Texture(
        owned_view.targets.temporal_history[temporal_read_index], temporal_initial_access,
        "TemporalHistoryRead") : TextureHandle{};
    const auto temporal_write = owned_view.targets.temporal_history[temporal_write_index].resource ? imports.Texture(
        owned_view.targets.temporal_history[temporal_write_index], temporal_initial_access,
        "TemporalHistoryWrite") : TextureHandle{};
    const auto view_initial_access = !owned_view.view_targets_initialized && impl_->enhanced
        ? Access::Common : Access::ShaderRead;
    const auto display_linear = imports.Texture(owned_view.targets.display_linear, view_initial_access, "DisplayLinear");
    const auto composite_hdr = imports.Texture(owned_view.targets.composite_hdr, view_initial_access, "CompositeHdr");
    const auto exposure_read = imports.Buffer(owned_view.exposure_value,
        owned_view.exposure_initialized ? Access::AllShaderRead : Access::CopyDest, "ExposureCurrent");
    TextureHandle bloom_half{};
    TextureHandle bloom_quarter{};
    TextureHandle bloom_half_combined{};
    const auto half_width = owned_view.width / 2 + owned_view.width % 2;
    const auto half_height = owned_view.height / 2 + owned_view.height % 2;
    const auto quarter_width = half_width / 2 + half_width % 2;
    const auto quarter_height = half_height / 2 + half_height % 2;
    if (impl_->config.bloom)
    {
        constexpr auto format = DXGI_FORMAT_R16G16B16A16_FLOAT;
        constexpr auto flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
        if (restored_graph)
        {
            bloom_half = pending_graph_layout.bloom_half;
            bloom_quarter = pending_graph_layout.bloom_quarter;
            bloom_half_combined = pending_graph_layout.bloom_combined;
        }
        else
        {
            bloom_half = impl_->graph.CreateTexture({half_width, half_height, format, flags}, "BloomHalf");
            bloom_quarter = impl_->graph.CreateTexture({quarter_width, quarter_height, format, flags}, "BloomQuarter");
            bloom_half_combined = impl_->graph.CreateTexture({half_width, half_height, format, flags}, "BloomHalfCombined");
        }
    }
    if (!restored_graph)
    {
        pending_graph_layout.bloom_half = bloom_half;
        pending_graph_layout.bloom_quarter = bloom_quarter;
        pending_graph_layout.bloom_combined = bloom_half_combined;
    }
    const auto ui = imports.Texture(ui_texture,
        owned_view.ui_draw_content[frame_slot] ? Access::ShaderRead : Access::Common, "UiTexture");
    const auto back_buffer = restored_graph ? pending_graph_layout.back_buffer : impl_->graph.ImportTexture(
        {frame_output.Get(),
         output_completion, QueueHint::Direct, {},
         &back_buffer_contract}, Access::Present, "BackBuffer");
    if (restored_graph)
        imports.binding_failed |= !impl_->graph.BindTexture(back_buffer,
            {frame_output.Get(),
             output_completion, QueueHint::Direct, {},
             &back_buffer_contract}, Access::Present);
    else
        pending_graph_layout.back_buffer = back_buffer;

    // Keep physical handles for descriptors/callbacks; declarations below carry
    // the contents version consumed or produced by each pass.
    auto particles_version = impl_->graph.Version(particles);
    auto particle_alive_input_version = impl_->graph.Version(particle_alive_input);
    auto particle_alive_output_version = impl_->graph.Version(particle_alive_output);
    auto particle_dead_version = impl_->graph.Version(particle_dead);
    auto particle_counters_version = impl_->graph.Version(particle_counters);
    auto indirect_arguments_version = impl_->graph.Version(indirect_arguments);
    auto dynamic_instances_version = impl_->graph.Version(dynamic_instances_buffer);
    auto geometry_records_version = impl_->graph.Version(geometry_records);
    ResourceVersion skin_cache_version{};
    if (have_skinned_instances) skin_cache_version = impl_->graph.Version(skin_cache_buffer);
    ResourceVersion skin_bounds_version{};
    if (have_skinned_instances) skin_bounds_version = impl_->graph.Version(skin_bounds_buffer);
    ResourceVersion previous_skin_cache_version{};
    if (have_skinned_instances && previous_skin_frame_valid)
        previous_skin_cache_version = impl_->graph.Version(previous_skin_cache_buffer);
    auto static_instances_version = impl_->graph.Version(static_instances_buffer);
    auto static_refs_version = impl_->graph.Version(static_refs_buffer);
    auto static_visible_refs_version = impl_->graph.Version(static_visible_refs);
    auto static_draw_args_version = impl_->graph.Version(static_draw_args);
    auto dynamic_visible_refs_version = impl_->graph.Version(dynamic_visible_refs);
    auto dynamic_draw_args_version = impl_->graph.Version(dynamic_draw_args);
    auto static_rejected_refs_version = impl_->graph.Version(static_rejected_refs);
    auto static_rejected_args_version = impl_->graph.Version(static_rejected_args);
    auto static_retest_refs_version = impl_->graph.Version(static_retest_refs);
    auto static_retest_args_version = impl_->graph.Version(static_retest_args);
    auto previous_hzb_version = impl_->graph.Version(previous_hzb);
    auto current_hzb_version = impl_->graph.Version(current_hzb);
    auto ribbon_history_version = impl_->graph.Version(ribbon_history);
    auto ribbon_previous_version = impl_->graph.Version(ribbon_previous);
    auto ribbon_arguments_version = impl_->graph.Version(ribbon_arguments);
    auto contact_map_version = impl_->graph.Version(contact_map);
    ResourceVersion shadow_version{};
    auto depth_version = impl_->graph.Version(depth);
    auto gbuffer_base_version = impl_->graph.Version(gbuffer_base);
    auto gbuffer_normal_version = impl_->graph.Version(gbuffer_normal);
    auto gbuffer_metadata_version = impl_->graph.Version(gbuffer_metadata);
    auto gbuffer_material_version = impl_->graph.Version(gbuffer_material);
    auto gbuffer_motion_version = impl_->graph.Version(gbuffer_motion);
    auto gbuffer_surface_history_version = impl_->graph.Version(gbuffer_surface_history);
    TextureHandle visibility_ids{}, visibility_front_face{};
    BufferHandle raster_records{}, visibility_pixels{}, visibility_counts{}, visibility_args{};
    ResourceVersion visibility_ids_version{}, visibility_face_version{}, raster_records_version{};
    ResourceVersion visibility_pixels_version{}, visibility_counts_version{}, visibility_args_version{};
    if (use_visibility)
    {
        visibility_ids = imports.Texture(owned_view.targets.visibility_ids, Access::UnorderedWrite, "VisibilityIds");
        visibility_front_face = imports.Texture(owned_view.targets.visibility_front_face, Access::UnorderedWrite, "VisibilityFrontFace");
        raster_records = imports.Buffer(visibility_frame.raster_records, Access::CopyDest, "RasterDrawRecords");
        visibility_pixels = imports.Buffer(owned_view.targets.visibility_pixels, Access::CopyDest, "ClassifiedPixels");
        visibility_counts = imports.Buffer(owned_view.targets.visibility_counts, Access::CopyDest, "MaterialVariantCounts");
        visibility_args = imports.Buffer(owned_view.targets.visibility_dispatch_args, Access::CopyDest, "MaterialDispatchArgs");
        visibility_ids_version = impl_->graph.Version(visibility_ids);
        visibility_face_version = impl_->graph.Version(visibility_front_face);
        raster_records_version = impl_->graph.Version(raster_records);
        visibility_pixels_version = impl_->graph.Version(visibility_pixels);
        visibility_counts_version = impl_->graph.Version(visibility_counts);
        visibility_args_version = impl_->graph.Version(visibility_args);
    }
    auto hdr_version = impl_->graph.Version(hdr);
    auto *opaque_hdr_resource = owned_view.targets.hdr_color.resource.Get();
    auto subsurface_diffuse_version = impl_->graph.Version(subsurface_diffuse);
    auto environment_specular_version = impl_->graph.Version(environment_specular);
    auto distortion_vectors_version = has_distortion ? impl_->graph.Version(distortion_vectors) : ResourceVersion{};
    auto oit_accumulation_version = impl_->graph.Version(oit_accumulation);
    auto oit_revealage_version = impl_->graph.Version(oit_revealage);
    auto post_a_version = impl_->graph.Version(post_a);
    auto post_b_version = impl_->graph.Version(post_b);
    auto temporal_read_version = impl_->graph.Version(temporal_read);
    auto temporal_write_version = impl_->graph.Version(temporal_write);
    auto display_linear_version = impl_->graph.Version(display_linear);
    auto composite_hdr_version = impl_->graph.Version(composite_hdr);
    auto *composite_hdr_resource = owned_view.targets.composite_hdr.resource.Get();
    auto exposure_read_version = impl_->graph.Version(exposure_read);
    auto bloom_half_version = impl_->graph.Version(bloom_half);
    auto bloom_quarter_version = impl_->graph.Version(bloom_quarter);
    auto bloom_half_combined_version = impl_->graph.Version(bloom_half_combined);
    auto ui_version = impl_->graph.Version(ui);
    auto back_buffer_version = impl_->graph.Version(back_buffer);

    const SurfaceVersionRefs surface_versions{.visibility_ids = visibility_ids_version,
        .visibility_face = visibility_face_version, .visibility_counts = visibility_counts_version,
        .base = gbuffer_base_version, .normal = gbuffer_normal_version, .metadata = gbuffer_metadata_version,
        .material = gbuffer_material_version, .motion = gbuffer_motion_version,
        .surface_history = gbuffer_surface_history_version, .depth = depth_version,
        .sidecars = std::span(material_sidecar_versions).first(impl_->material_sidecar_layout.plane_count)};

    cpu_timings.graph_resource_layout_remainder_us += stage_clock.Lap(graph_resource_detail_start);
    cpu_timings.graph_resources_us = stage_clock.Lap(graph_substage_start);
    if (!owned_view.exposure_initialized)
    {
        const auto exposure_upload = imports.Buffer(owned_view.initial_exposure, Access::CopySource, "InitialExposure");
        auto &layout = pending_graph_layout.initial.exposure;
        auto initialize = FramePass(impl_->graph, restored_graph, layout.pass_index, 32, "ExposureInitialization",
            QueueHint::Copy);
        if (!initialize) return Result::Failure(ErrorCode::InvalidState, "hs_renderer_d3d12",
            "Exposure initialization does not match the retained graph plan.");
        if (!restored_graph)
        {
            initialize->Read(impl_->graph.Version(exposure_upload), Access::CopySource);
            layout.output = initialize->Write(exposure_read_version, Access::CopyDest);
        }
        exposure_read_version = layout.output;
        initialize->SetExecute([&](RenderPassContext &context) {
            auto *list = static_cast<ID3D12GraphicsCommandList *>(context.NativeCommandList());
            list->CopyBufferRegion(owned_view.exposure_value.resource.Get(), 0, owned_view.initial_exposure.resource.Get(), 0, 2 * sizeof(float));
        });
    }

    if (redraw_ui)
    {
        const auto geometry = imports.Buffer(frame.ui_upload, Access::ShaderRead, "UiQuads");
        auto &layout = pending_graph_layout.initial.ui;
        auto draw = FramePass(impl_->graph, restored_graph, layout.pass_index, 23, kRenderPassNames[23],
            QueueHint::Direct);
        if (!draw) return Result::Failure(ErrorCode::InvalidState, "hs_renderer_d3d12",
            "UI draw does not match the retained graph plan.");
        if (!restored_graph)
        {
            draw->Read(impl_->graph.Version(geometry), Access::ShaderRead);
            layout.output = draw->Write(ui_version, Access::RenderTarget);
        }
        ui_version = layout.output;
        for (auto &page : owned_view.ui.atlas)
        {
            const auto buffer = imports.Buffer(page.buffer, Access::ShaderRead, "UiGlyphAtlas");
            if (!restored_graph) draw->Read(impl_->graph.Version(buffer), Access::ShaderRead);
        }
        const auto ui_rtv = rtv_at(kUiRtvOffset);
        impl_->device->CreateRenderTargetView(ui_texture.resource.Get(), nullptr, ui_rtv);
        draw->SetExecute([&, ui_rtv](RenderPassContext &context) {
            auto *list = static_cast<ID3D12GraphicsCommandList *>(context.NativeCommandList());
            const float transparent[4]{};
            list->ClearRenderTargetView(ui_rtv, transparent, 0, nullptr);
            list->OMSetRenderTargets(1, &ui_rtv, FALSE, nullptr);
            list->RSSetViewports(1, &output_viewport);
            list->RSSetScissorRects(1, &output_scissor);
            list->SetGraphicsRootSignature(impl_->ui_draw_root.Get());
            list->SetPipelineState(impl_->ui_draw_pipeline.Get());
            list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
            const float extent[]{output_viewport.Width, output_viewport.Height};
            static_assert(std::size(extent) == kUiDrawParameters[UiRootExtent].Constants.Num32BitValues);
            list->SetGraphicsRoot32BitConstants(UiRootExtent, static_cast<UINT>(std::size(extent)), extent, 0);
            const auto quad_address = frame.ui_upload.resource->GetGPUVirtualAddress();
            for (const auto &batch : owned_view.ui.batches)
            {
                list->SetGraphicsRootShaderResourceView(UiRootQuads, quad_address + batch.first * sizeof(UiQuad));
                const auto atlas = owned_view.ui.atlas.empty() ? quad_address :
                    owned_view.ui.atlas[batch.page].buffer.resource->GetGPUVirtualAddress();
                list->SetGraphicsRootShaderResourceView(UiRootAtlas, atlas);
                list->DrawInstanced(4, batch.count, 0, 0);
            }
        });
    }

    if (initialize_temporal_targets)
    {
        auto &layout = pending_graph_layout.initial;
        auto initialize_pass = FramePass(impl_->graph, restored_graph, layout.temporal_pass_index, 24,
            kRenderPassNames[24], QueueHint::Direct);
        if (!initialize_pass) return Result::Failure(ErrorCode::InvalidState, "hs_renderer_d3d12",
            "Temporal initialization does not match the retained graph plan.");
        if (!restored_graph)
            layout.temporal = {initialize_pass->Write(temporal_read_version, Access::RenderTarget),
                initialize_pass->Write(temporal_write_version, Access::RenderTarget)};
        temporal_read_version = layout.temporal[0];
        temporal_write_version = layout.temporal[1];
        initialize_pass->SetExecute([&](RenderPassContext &context) {
            auto *list = static_cast<ID3D12GraphicsCommandList *>(context.NativeCommandList());
            // Discard initializes newly allocated render-target metadata after
            // the graph's transition; the clear defines every history pixel.
            list->DiscardResource(owned_view.targets.temporal_history[0].resource.Get(), nullptr);
            list->DiscardResource(owned_view.targets.temporal_history[1].resource.Get(), nullptr);
            constexpr float clear[] = {0, 0, 0, 0};
            list->ClearRenderTargetView(rtv_at(kTemporalRtvOffset), clear, 0, nullptr);
            list->ClearRenderTargetView(rtv_at(kTemporalRtvOffset + 1), clear, 0, nullptr);
        });
    }

    const bool has_geometry_draw_records = !frame.geometry_draw_records_cpu.empty();
    const bool needs_scene_upload_pass = has_geometry_draw_records || upload_dynamic_scene ||
        upload_static_scene || upload_static_refs ||
        upload_environment_geometry || initialize_dynamic_lod || initialize_static_lod ||
        dynamic_lod_prefix || static_lod_prefix;
    if (needs_scene_upload_pass)
    {
        auto &upload_layout = pending_graph_layout.upload;
        auto upload_pass = FramePass(impl_->graph, restored_graph, upload_layout.pass_index, 0, kRenderPassNames[0],
            QueueHint::Direct);
        if (!upload_pass ||
            (restored_graph && upload_layout.geometry_streams.size() != environment_geometry_uploads.size()))
            return Result::Failure(ErrorCode::InvalidState, "hs_renderer_d3d12",
                "Frame upload does not match the retained graph plan.");
        if (restored_graph)
        {
            dynamic_lod_version = upload_layout.dynamic_lod;
            static_lod_version = upload_layout.static_lod;
            geometry_records_version = upload_layout.geometry_records;
            dynamic_instances_version = upload_layout.dynamic_instances;
            static_instances_version = upload_layout.static_instances;
            static_refs_version = upload_layout.static_refs;
            for (std::size_t index = 0; index < environment_geometry_uploads.size(); ++index)
                environment_geometry_uploads[index].version = upload_layout.geometry_streams[index];
        }
        else
        {
            if (initialize_dynamic_lod)
                dynamic_lod_version = upload_pass->Write(dynamic_lod_version, Access::CopyDest);
            if (initialize_static_lod)
                static_lod_version = upload_pass->Write(static_lod_version, Access::CopyDest);
            if (dynamic_lod_prefix)
                upload_pass->Read(impl_->graph.Version(dynamic_lod_prefix), Access::CopySource);
            if (static_lod_prefix)
                upload_pass->Read(impl_->graph.Version(static_lod_prefix), Access::CopySource);
            if (has_geometry_draw_records)
                geometry_records_version = upload_pass->Write(geometry_records_version, Access::CopyDest);
            if (upload_dynamic_scene)
                dynamic_instances_version = upload_pass->ReadWrite(dynamic_instances_version, Access::CopyDest);
            if (upload_static_scene)
                static_instances_version = upload_pass->Write(static_instances_version, Access::CopyDest);
            if (upload_static_refs)
                static_refs_version = upload_pass->Write(static_refs_version, Access::CopyDest);
            upload_layout.dynamic_lod = dynamic_lod_version;
            upload_layout.static_lod = static_lod_version;
            upload_layout.geometry_records = geometry_records_version;
            upload_layout.dynamic_instances = dynamic_instances_version;
            upload_layout.static_instances = static_instances_version;
            upload_layout.static_refs = static_refs_version;
        }
        upload_pass->SetExecute([&](RenderPassContext &context) {
            auto *list = static_cast<ID3D12GraphicsCommandList *>(context.NativeCommandList());
            const auto initialize_lod = [&](GpuLodStateBuffer &state) {
                list->CopyBufferRegion(state.states.resource.Get(), 0, state.zero_upload.resource.Get(),
                    0, state.capacity * kGpuLodStateBytesPerSlot);
                if (state.prefix_source.resource)
                    list->CopyBufferRegion(state.states.resource.Get(), 0, state.prefix_source.resource.Get(),
                        0, state.prefix_bytes);
            };
            if (initialize_dynamic_lod) initialize_lod(dynamic_lod_state);
            if (initialize_static_lod) initialize_lod(*static_lod_state);
            if (has_geometry_draw_records)
                if (auto result = impl_->UploadGeometryDrawRecords(list, frame_slot); !result)
                    throw std::runtime_error(std::string(result.Message()));
            if (upload_static_scene)
            {
                const auto bytes = impl_->static_gpu_scene->layout.total_bytes;
                if (bytes != 0)
                    list->CopyBufferRegion(
                        impl_->static_gpu_scene->instances.resource.Get(), 0,
                        impl_->static_gpu_scene->upload.resource.Get(), 0, bytes);
            }
            if (upload_static_refs)
            {
                const auto &refs = *impl_->static_gpu_scene->refs;
                list->CopyBufferRegion(refs.storage.resource.Get(), 0,
                    refs.upload.resource.Get(), 0,
                    std::max<std::size_t>(sizeof(GpuStaticDrawRef),
                        refs.cpu->size() * sizeof(GpuStaticDrawRef)));
            }
            for (const auto &region : dynamic_scene_copy_regions)
            {
                list->CopyBufferRegion(
                    dynamic_scene.resource.Get(),
                    region.destination_offset,
                    frame.upload.resource.Get(),
                    kInstanceDataOffset + region.staging_offset,
                    region.byte_count);
            }
        });
        if (upload_environment_geometry)
        {
            auto geometry_pass = FramePass(impl_->graph, restored_graph, upload_layout.geometry_pass_index,
                kGeometryStreamUploadPassId, "GeometryStreamUpload", QueueHint::Copy);
            if (!geometry_pass)
                return Result::Failure(ErrorCode::InvalidState, "hs_renderer_d3d12",
                    "Geometry stream upload does not match the retained graph plan.");
            if (!restored_graph)
                for (auto &upload : environment_geometry_uploads)
                    upload.version = geometry_pass->Write(upload.version, Access::CopyDest);
            geometry_pass->SetExecute([&](RenderPassContext &context) {
                auto *list = static_cast<ID3D12GraphicsCommandList *>(context.NativeCommandList());
                for (const auto &upload : environment_geometry_uploads)
                {
                    const auto &stream = *upload.stream;
                    impl_->RecordGeometryPageUpload(list, stream.candidate, stream.upload);
                }
            });
        }
        if (!restored_graph)
            for (const auto &upload : environment_geometry_uploads)
                upload_layout.geometry_streams.push_back(upload.version);
    }
    auto particle_pass = FramePass(impl_->graph, restored_graph, pending_graph_layout.particle.pass_index, 1,
        kRenderPassNames[1], QueueHint::Compute);
    if (!particle_pass)
        return Result::Failure(ErrorCode::InvalidState, "hs_renderer_d3d12",
            "Particle pass does not match the retained graph plan.");
    if (!restored_graph && terrain_section_version.resource)
        particle_pass->Read(terrain_section_version, Access::ComputeRead);
    std::array<ResourceVersion *, 9> particle_outputs{
        &particles_version, &particle_alive_input_version, &particle_alive_output_version,
        &particle_dead_version, &particle_counters_version, &indirect_arguments_version,
        &ribbon_history_version, &ribbon_previous_version, &ribbon_arguments_version};
    for (std::size_t index = 0; index < particle_outputs.size(); ++index)
    {
        if (!restored_graph)
            pending_graph_layout.particle.outputs[index] =
                particle_pass->ReadWrite(*particle_outputs[index], Access::UnorderedWrite);
        *particle_outputs[index] = pending_graph_layout.particle.outputs[index];
    }
    const auto initialize_particles = !impl_->particles_initialized;
    particle_pass->SetExecute([&](RenderPassContext &context) {
        auto *list = static_cast<ID3D12GraphicsCommandList *>(context.NativeCommandList());
        BindCompute(list, view_bindings);
        list->SetComputeRootDescriptorTable(13, view_bindings.tables.character);
        list->SetPipelineState(impl_->particle_compute_pipeline.Get());
        list->SetComputeRootShaderResourceView(16, impl_->vfx_mesh_atlas.resource->GetGPUVirtualAddress());
        list->SetComputeRootUnorderedAccessView(
            3, impl_->particles.resource->GetGPUVirtualAddress());
        list->SetComputeRootUnorderedAccessView(
            4, impl_->indirect_arguments.resource->GetGPUVirtualAddress());
        list->SetComputeRootUnorderedAccessView(
            7, impl_->particle_alive[particle_input_index].resource->GetGPUVirtualAddress());
        list->SetComputeRootUnorderedAccessView(
            8, impl_->particle_alive[particle_output_index].resource->GetGPUVirtualAddress());
        list->SetComputeRootUnorderedAccessView(
            9, impl_->particle_dead.resource->GetGPUVirtualAddress());
        list->SetComputeRootUnorderedAccessView(
            10, impl_->particle_counters.resource->GetGPUVirtualAddress());
        list->SetComputeRootShaderResourceView(
            11, upload_address + frame_upload.particle_spawn_data_offset);
        list->SetComputeRootShaderResourceView(
            14, upload_address + frame_upload.particle_owner_data_offset);

        const auto dispatch_phase = [&](std::uint32_t phase, std::uint32_t item_count) {
            list->SetComputeRoot32BitConstant(6, phase, 0);
            list->Dispatch((std::max(item_count, 1u) + 255) / 256, 1, 1);
        };
        const auto synchronize_particle_state = [&] {
            context.UavBarriers({particles, particle_alive_output, particle_dead, particle_counters});
        };

        if (initialize_particles)
        {
            dispatch_phase(0, particle_capacity);
            context.UavBarriers({particle_dead, particle_counters});
        }
        dispatch_phase(1, 1);
        context.UavBarrier(particle_counters);
        dispatch_phase(2, particle_capacity);
        synchronize_particle_state();
        if (particle_upload.particle_count != 0)
        {
            dispatch_phase(3, particle_upload.particle_count);
            synchronize_particle_state();
        }
        dispatch_phase(5, 1);
        context.UavBarriers({particle_counters, indirect_arguments});
        list->SetComputeRootShaderResourceView(17, upload_address + frame_upload.ribbon_update_offset);
        list->SetComputeRootShaderResourceView(18, upload_address + frame_upload.ribbon_output_offset);
        list->SetComputeRootUnorderedAccessView(21, impl_->ribbon_history.resource->GetGPUVirtualAddress());
        list->SetComputeRootUnorderedAccessView(22, impl_->ribbon_previous.resource->GetGPUVirtualAddress());
        list->SetComputeRootUnorderedAccessView(23, frame.ribbon_arguments.resource->GetGPUVirtualAddress());
        if (!ribbon_updates.empty())
        {
            list->SetPipelineState(impl_->ribbon_update_pipeline.Get());
            list->Dispatch(static_cast<UINT>(ribbon_updates.size()), 1, 1);
            context.UavBarriers({ribbon_history, ribbon_previous});
        }
        if (!ribbon_outputs.empty())
        {
            list->SetPipelineState(impl_->ribbon_args_pipeline.Get());
            list->Dispatch(static_cast<UINT>(ribbon_outputs.size()), 1, 1);
        }
    });

    struct SkinDispatch
    {
        UINT64 source, palette, output, bounds;
        UINT vertex_count;
        std::array<UINT, 2> constants;
        bool reduce_bounds;
    };
    std::vector<SkinDispatch> skin_dispatches;
    UINT64 contact_body_vertices{};
    if (have_skinned_instances)
    {
        skin_dispatches.reserve(owned_view.skin_history.ActiveCount());
        for (std::size_t index = 0; index < render_instances.size(); ++index)
        {
            const auto slot = dynamic_skin.slots[index];
            if (slot == std::numeric_limits<std::uint32_t>::max()) continue;
            const auto mesh = render_instances[index].mesh;
            const auto archer = mesh == RenderMesh::Archer;
            const auto asset = static_cast<std::size_t>(static_cast<std::uint32_t>(mesh) -
                static_cast<std::uint32_t>(RenderMesh::MonsterMelee));
            if (!archer && asset >= impl_->monster_assets.size())
                return Result::Failure(ErrorCode::InvalidState, "hs_renderer_d3d12",
                    "Skinned instance has no monster geometry asset.");
            if (index >= ordered_monster_lods.size() || ordered_monster_lods[index] >= 3)
                return Result::Failure(ErrorCode::InvalidState, "hs_renderer_d3d12",
                    "Skinned instance LOD order is invalid.");
            const auto lod = ordered_monster_lods[index];
            const GeometryPageGpu &geometry = archer ? impl_->archer_geometry
                : lod == 0 ? static_cast<const GeometryPageGpu &>(impl_->monster_assets[asset])
                : impl_->monster_reduced_geometry[asset][lod - 1u];
            const auto vertex_count = dynamic_skin.vertex_counts[index];
            if (!geometry.storage.resource || vertex_count == 0 || vertex_count != geometry.vertex_count ||
                dynamic_skin.geometry_ids[index] !=
                    ((std::uint64_t(geometry.generation) << 32u) | geometry.page_slot))
                return Result::Failure(ErrorCode::InvalidState, "hs_renderer_d3d12",
                    "Skinned instance has no complete geometry source.");
            if (index == archer_range.first)
                contact_body_vertices = static_cast<UINT64>(dynamic_skin.offsets[index]) * SkinVertexRanges::kVertexBytes;
            const auto clip = (dynamic_skin.pose_flags[index] >> kInstanceMeshVariantShift) & 0x0fu;
            const auto palette = archer
                ? upload_address + frame_upload.archer_palette_data_offset +
                    static_cast<UINT64>(archer_palettes.slots[index]) * frame_upload.archer_palette_stride
                : impl_->monster_skin_matrices.resource->GetGPUVirtualAddress();
            skin_dispatches.push_back({geometry.storage.resource->GetGPUVirtualAddress(), palette,
                static_cast<UINT64>(dynamic_skin.offsets[index]) * SkinVertexRanges::kVertexBytes,
                static_cast<UINT64>(slot) * kSkinBoundStride, vertex_count,
                {static_cast<UINT>(static_cast<std::uint32_t>(mesh) & 0xffu) |
                    static_cast<UINT>(clip << 8u) | static_cast<UINT>(vertex_count << 12u),
                    std::bit_cast<UINT>(dynamic_skin.pose_times[index])},
                dynamic_skin.cooked_bounds[index] == 0});
        }
        auto &layout = pending_graph_layout.skin;
        auto skin_cache_pass = FramePass(impl_->graph, restored_graph, layout.pass_index, 22, kRenderPassNames[22],
            QueueHint::Compute);
        if (!skin_cache_pass) return Result::Failure(ErrorCode::InvalidState, "hs_renderer_d3d12",
            "Skin cache does not match the retained graph plan.");
        if (!restored_graph)
        {
            DeclareGeometryPageReads(*skin_cache_pass, geometry_pages, true);
            layout.vertices = skin_cache_pass->Write(skin_cache_version, Access::UnorderedWrite);
            layout.bounds = skin_cache_pass->Write(skin_bounds_version, Access::UnorderedWrite);
            layout.contact_map = skin_cache_pass->ReadWrite(contact_map_version, Access::UnorderedWrite);
        }
        skin_cache_version = layout.vertices;
        skin_bounds_version = layout.bounds;
        contact_map_version = layout.contact_map;
        skin_cache_pass->SetExecute([&](RenderPassContext &context) {
            auto *list =
                static_cast<ID3D12GraphicsCommandList *>(context.NativeCommandList());
            BindCompute(list, view_bindings);
            list->SetPipelineState(impl_->skin_cache_pipeline.Get());
            const auto skin_vertices_base = frame.skin_cache_vertices.resource
                ? frame.skin_cache_vertices.resource->GetGPUVirtualAddress() : D3D12_GPU_VIRTUAL_ADDRESS{};
            bool skin_roots_bound = false;
            D3D12_GPU_VIRTUAL_ADDRESS bound_source{}, bound_palette{};
            for (const auto &dispatch : skin_dispatches)
            {
                if (!skin_roots_bound || dispatch.source != bound_source)
                    list->SetComputeRootShaderResourceView(16, bound_source = dispatch.source);
                if (!skin_roots_bound || dispatch.palette != bound_palette)
                    list->SetComputeRootShaderResourceView(17, bound_palette = dispatch.palette);
                skin_roots_bound = true;
                list->SetComputeRootUnorderedAccessView(
                    3, skin_vertices_base + dispatch.output);
                list->SetComputeRoot32BitConstants(
                    6, static_cast<UINT>(dispatch.constants.size()), dispatch.constants.data(), 0);
                list->Dispatch((dispatch.vertex_count + 63u) / 64u, 1, 1);
            }
            // All current deformation must be visible before the per-instance
            // reduction reads it back through the same UAV root binding.
            context.UavBarrier(skin_cache_buffer);
            list->SetPipelineState(impl_->skin_bounds_pipeline.Get());
            const auto skin_bounds_base = frame.skin_cache_bounds.resource
                ? frame.skin_cache_bounds.resource->GetGPUVirtualAddress() : D3D12_GPU_VIRTUAL_ADDRESS{};
            for (const auto &dispatch : skin_dispatches)
            {
                if (!dispatch.reduce_bounds) continue;
                list->SetComputeRootUnorderedAccessView(3, skin_vertices_base + dispatch.output);
                list->SetComputeRootUnorderedAccessView(21, skin_bounds_base + dispatch.bounds);
                list->SetComputeRoot32BitConstants(
                    6, static_cast<UINT>(dispatch.constants.size()),
                    dispatch.constants.data(), 0);
                list->Dispatch(1, 1, 1);
            }
            if (!grass_contact.advance_contact) return;
            const auto &body = impl_->archer_geometry;
            list->SetComputeRootShaderResourceView(16, body.index_view.BufferLocation);
            list->SetComputeRootUnorderedAccessView(3, skin_vertices_base + contact_body_vertices);
            list->SetComputeRootUnorderedAccessView(22, impl_->contact_map.resource->GetGPUVirtualAddress());
            const std::uint32_t first_word = grass_contact.contact_restart ? 0u : Impl::kContactBodyFirstWord;
            list->SetPipelineState(impl_->contact_clear_pipeline.Get());
            list->SetComputeRoot32BitConstant(6, first_word, 0);
            list->Dispatch((Impl::kContactMapWords - first_word) / 256u, 1, 1);
            context.UavBarrier(contact_map);
            list->SetPipelineState(impl_->contact_project_pipeline.Get());
            const auto triangles = body.index_count / 3u;
            list->SetComputeRoot32BitConstant(6, triangles, 0);
            list->Dispatch((triangles + 63u) / 64u, 1, 1);
            context.UavBarrier(contact_map);
            list->SetPipelineState(impl_->contact_soil_pipeline.Get());
            list->Dispatch(32, 32, 1);
            list->SetPipelineState(impl_->contact_grass_pipeline.Get());
            list->Dispatch(64, 64, 1);
        });
    }

    const auto draw_character_instances = [&](ID3D12GraphicsCommandList *list, bool shadow_draw, std::uint32_t cascade = 0) {
        const auto base = dynamic_instance_base;
        auto *generic_pipeline = shadow_draw ? impl_->shadow_pipeline.Get()
            : (use_visibility ? impl_->visibility_pipeline.Get() : impl_->scene_pipeline.Get());
        auto *hero_pipeline = shadow_draw ? impl_->hero_shadow_pipeline.Get()
            : (use_visibility ? impl_->hero_visibility_pipeline.Get() : impl_->hero_scene_pipeline.Get());
        list->SetPipelineState(generic_pipeline);
        const auto bind_dynamic_draws = [&](std::size_t begin) {
            list->SetGraphicsRootShaderResourceView(34, base);
            list->SetGraphicsRootShaderResourceView(
                35, upload_address +
                        frame_upload.dynamic_ref_data_offset + begin * sizeof(GpuStaticDrawRef));
            BindSceneDeformationRoots(list, view_bindings, true, !shadow_draw);
            list->SetGraphicsRoot32BitConstant(
                6, kDefaultSceneDrawMaterial | 1u, 1);
        };
        bind_dynamic_draws(0);
        const auto set_environment_material = [&](std::size_t asset, UINT static_mode) {
            list->SetGraphicsRoot32BitConstant(
                6, (impl_->material_parameter_bases[render_data::EnvironmentGeometryMaterialOrdinal(static_cast<std::uint32_t>(asset / 3))] << 1) | static_mode, 1);
        };
        const auto visibility_view = shadow_draw ? cascade + 1u : 0u;
        const auto bind_visible_draws = [&] {
            bind_dynamic_draws(0);
            list->SetGraphicsRootShaderResourceView(
                35, frame.dynamic_visible_refs.resource->GetGPUVirtualAddress());
        };
        const auto draw_bucket = [&](std::size_t bucket, bool static_draw,
                                      ID3D12PipelineState *pipeline) {
            const auto &passes = static_draw ? static_geometry_passes : dynamic_geometry_passes;
            auto *arguments = static_draw ? frame.static_draw_args.resource.Get()
                                          : frame.dynamic_draw_args.resource.Get();
            if (auto result = impl_->DrawGeometry(list, frame_slot, pipeline,
                    *bucket_pages[bucket], passes[bucket][visibility_view], arguments,
                    (visibility_view * kGpuVisibilityBucketCount + bucket) *
                        kGeometryArgumentStride); !result)
                throw std::runtime_error(std::string(result.Message()));
        };
        bool visible_draws_bound = false;
        if (archer_range.second != 0 &&
            (shadow_draw || impl_->geometry_material_domains[kArcherVisibilityBucket].opaque))
        {
            bind_visible_draws();
            visible_draws_bound = true;
            draw_bucket(kArcherVisibilityBucket, false, hero_pipeline);
        }
        for (std::size_t asset = 0; asset < monster_bucket_ranges.size(); ++asset)
        {
            const auto [begin, count] = monster_bucket_ranges[asset];
            if (count == 0 || (!shadow_draw && !impl_->geometry_material_domains[kMonsterVisibilityBucketBegin + asset].opaque)) continue;
            if (!visible_draws_bound) bind_visible_draws();
            else list->SetGraphicsRoot32BitConstant(6, kDefaultSceneDrawMaterial | 1u, 1);
            visible_draws_bound = true;
            draw_bucket(kMonsterVisibilityBucketBegin + asset, false, hero_pipeline);
        }
        for (std::size_t asset = 0; asset < environment_ranges.size(); ++asset)
        {
            const auto [begin, count] = environment_ranges[asset];
            if (count == 0 || !impl_->geometry_material_domains[asset].opaque) continue;
            set_environment_material(asset, 1);
            if (!visible_draws_bound)
            {
                list->SetGraphicsRootShaderResourceView(34, base);
                list->SetGraphicsRootShaderResourceView(
                    35, frame.dynamic_visible_refs.resource->GetGPUVirtualAddress());
                visible_draws_bound = true;
            }
            draw_bucket(asset, false, environment_pipeline(asset, shadow_draw));
        }
        list->SetPipelineState(generic_pipeline);
        if (!static_draw_refs.empty())
        {
            const auto ref_base = static_ref_resource->GetGPUVirtualAddress();
            list->SetGraphicsRootShaderResourceView(
                34, impl_->static_gpu_scene->instances.resource->GetGPUVirtualAddress());
            list->SetGraphicsRoot32BitConstant(6, kDefaultSceneDrawMaterial | 1u, 1);
            bool static_refs_bound = false;
            for (std::size_t asset = 0; asset < static_environment_ranges.size(); ++asset)
            {
                const auto [begin, count] = static_environment_ranges[asset];
                if (count == 0 || visibility_ranges[asset].count == 0 || !impl_->geometry_material_domains[asset].opaque) continue;
                set_environment_material(asset, 1);
                if (!static_refs_bound)
                    list->SetGraphicsRootShaderResourceView(
                        35, frame.static_visible_refs.resource->GetGPUVirtualAddress());
                static_refs_bound = true;
                draw_bucket(asset, true, environment_pipeline(asset, shadow_draw));
            }
            list->SetPipelineState(generic_pipeline);
            if (static_ground_range.second != 0)
            {
                list->SetGraphicsRoot32BitConstant(
                    6, kDefaultSceneDrawMaterial | 1u, 1);
                list->SetGraphicsRootShaderResourceView(
                    35, ref_base);
                list->SetGraphicsRoot32BitConstant(6, terrain_draw_material, 1);
                auto *ground_pipeline = shadow_draw ? generic_pipeline : terrain_pipeline;
                if (auto result = impl_->DrawGeometry(list, frame_slot, ground_pipeline,
                        impl_->procedural_geometry, ground_geometry_passes[visibility_view]); !result)
                    throw std::runtime_error(std::string(result.Message()));
            }
        }
        if (dynamic_terrain_count != 0)
        {
            bind_dynamic_draws(0);
            list->SetGraphicsRoot32BitConstant(6, terrain_draw_material, 1);
            auto *ground_pipeline = shadow_draw ? generic_pipeline : terrain_pipeline;
            if (auto result = impl_->DrawGeometry(list, frame_slot, ground_pipeline,
                    impl_->procedural_geometry, dynamic_terrain_geometry_passes[visibility_view]); !result)
                throw std::runtime_error(std::string(result.Message()));
        }
        if (procedural_count != 0)
        {
            bind_dynamic_draws(0);
            if (auto result = impl_->DrawGeometry(list, frame_slot, generic_pipeline,
                    impl_->procedural_geometry, procedural_geometry_passes[visibility_view]); !result)
                throw std::runtime_error(std::string(result.Message()));
        }
    };
    const auto bind_scene_roots = [&](ID3D12GraphicsCommandList *list,
        bool cached_skin_enabled = true, bool history_enabled = true) {
        BindSceneDeformationRoots(list, view_bindings, cached_skin_enabled, history_enabled);
        list->SetGraphicsRootShaderResourceView(
            34, static_scene && impl_->static_gpu_scene
                    ? impl_->static_gpu_scene->instances.resource->GetGPUVirtualAddress()
                    : dynamic_instance_base);
        list->SetGraphicsRootShaderResourceView(
            35, static_ref_resource->GetGPUVirtualAddress());
    };
    HlodFrameGraph hlod_graph;
    struct PendingHlodFrame
    {
        Impl &renderer;
        FrameContext &frame;
        HlodFrameGraph &state;
        bool completed{};
        ~PendingHlodFrame()
        {
            if (completed || !state.registered || !renderer.hlod_runtime) return;
            CompletionSet completion;
            for (const auto version : {state.outputs.leaf_masks, state.outputs.proxy_selection,
                state.outputs.indexed_commands, state.outputs.mesh_commands, state.outputs.command_counts,
                state.outputs.page_demand, state.outputs.status})
                completion.Merge(renderer.graph.ResourceCompletion(version.resource));
            completion.Merge(renderer.graph.ResourceCompletion(state.refs));
            completion.Merge(renderer.graph.ResourceCompletion(state.readback));
            frame.completion.Merge(completion);
            (void)state.view->system.CompleteSubmission(renderer.graph, completion, false);
            renderer.frame_submission_faulted = true;
        }
    } pending_hlod{*impl_, frame, hlod_graph};
    if (!restored_graph)
    {
        pending_graph_layout.hlod_input_geometry_records = geometry_records_version;
        pending_graph_layout.hlod_input_static_instances = static_instances_version;
    }
    if (auto prepared = impl_->AddHlodFramePasses(frame_slot,
        demand_views.ActiveMask(), geometry_records_version,
        static_instances_version, static_refs_version, hlod_graph,
        restored_graph ? nullptr : &pending_graph_layout.hlod, hlod_record,
        restored_graph ? &pending_graph_layout.hlod : nullptr); !prepared) return prepared;
    auto &visibility_layout = pending_graph_layout.visibility;
    auto visibility_pass = FramePass(impl_->graph, restored_graph, visibility_layout.pass_index, 3,
        kRenderPassNames[3], QueueHint::Compute);
    if (!visibility_pass) return Result::Failure(ErrorCode::InvalidState, "hs_renderer_d3d12",
        "Visibility does not match the retained graph plan.");
    if (!restored_graph)
    {
        impl_->ReadHlodFrame(*visibility_pass, hlod_graph, false);
        visibility_layout.outputs = DeclareVisibilityPass(*visibility_pass, {
            .dynamic_lod = dynamic_lod_version, .static_lod = static_lod_version,
            .geometry_records = geometry_records_version, .dynamic_instances = dynamic_instances_version,
            .skin_bounds = skin_bounds_version, .static_instances = static_instances_version,
            .static_refs = static_refs_version, .previous_hzb = previous_hzb_version,
            .static_visible_refs = static_visible_refs_version, .static_draw_args = static_draw_args_version,
            .dynamic_visible_refs = dynamic_visible_refs_version, .dynamic_draw_args = dynamic_draw_args_version,
            .static_rejected_refs = static_rejected_refs_version, .static_rejected_args = static_rejected_args_version,
            .static_lod_state = static_lod_state != nullptr, .skinned_instances = have_skinned_instances,
            .static_instances_buffer = static_cast<bool>(static_instances_buffer),
            .static_refs_buffer = static_cast<bool>(static_refs_buffer)});
    }
    const auto &visibility_outputs = visibility_layout.outputs;
    dynamic_lod_version = visibility_outputs.dynamic_lod;
    static_lod_version = visibility_outputs.static_lod;
    geometry_records_version = visibility_outputs.geometry_records;
    static_visible_refs_version = visibility_outputs.static_visible_refs;
    static_draw_args_version = visibility_outputs.static_draw_args;
    dynamic_visible_refs_version = visibility_outputs.dynamic_visible_refs;
    dynamic_draw_args_version = visibility_outputs.dynamic_draw_args;
    static_rejected_refs_version = visibility_outputs.static_rejected_refs;
    static_rejected_args_version = visibility_outputs.static_rejected_args;
    visibility_pass->SetExecute([&](RenderPassContext &context) {
        auto *list = static_cast<ID3D12GraphicsCommandList *>(context.NativeCommandList());
        BindCompute(list, view_bindings);
        list->SetComputeRootUnorderedAccessView(22,
            (static_lod_state ? static_lod_state->states : dynamic_lod_state.states).resource->GetGPUVirtualAddress());
        list->SetComputeRootUnorderedAccessView(21, frame.geometry_draw_records.resource->GetGPUVirtualAddress());
        list->SetComputeRootUnorderedAccessView(23, frame.static_visibility_chunks.resource->GetGPUVirtualAddress());
        const std::array<UINT, 3> visibility_constants{
            static_cast<UINT>(visible_ref_stride),
            std::bit_cast<UINT>(EncodeGrassDeformationRadius(
                grass_contact.visibility_radius, owned_view.hzb_history_valid
                    ? OcclusionMode::Enabled : OcclusionMode::Disabled)),
            static_chunk_groups};
        list->SetComputeRoot32BitConstants(
            6, static_cast<UINT>(visibility_constants.size()), visibility_constants.data(), 0);
        list->SetComputeRootShaderResourceView(
            16, upload_address + frame_upload.visibility_range_offset);
        list->SetComputeRootShaderResourceView(
            17, owned_view.targets.hzb_history[owned_view.hzb_read_index].resource->GetGPUVirtualAddress());
        list->SetComputeRootShaderResourceView(
            18, have_skinned_instances
                    ? frame.skin_cache_bounds.resource->GetGPUVirtualAddress()
                    : upload_address);
        list->SetComputeRootShaderResourceView(
            34, static_scene && impl_->static_gpu_scene
                ? impl_->static_gpu_scene->instances.resource->GetGPUVirtualAddress()
                : dynamic_instance_base);
        list->SetComputeRootShaderResourceView(
            35, static_ref_resource->GetGPUVirtualAddress());
        list->SetComputeRootUnorderedAccessView(
            3, frame.static_visible_refs.resource->GetGPUVirtualAddress());
        list->SetComputeRootUnorderedAccessView(
            4, frame.static_draw_args.resource->GetGPUVirtualAddress());
        list->SetComputeRootUnorderedAccessView(
            7, frame.static_rejected_refs.resource->GetGPUVirtualAddress());
        list->SetComputeRootUnorderedAccessView(
            8, frame.static_rejected_args.resource->GetGPUVirtualAddress());
        D3D12_RESOURCE_BARRIER chunk_barrier{};
        chunk_barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
        const auto cull = [&](UINT chunks) {
            list->SetPipelineState(impl_->static_visibility_pipeline.Get());
            list->Dispatch(kGpuVisibilityBucketCount, chunks, demand_views.count);
            list->ResourceBarrier(1, &chunk_barrier);
            list->SetPipelineState(impl_->static_visibility_write_pipeline.Get());
            list->Dispatch(kGpuVisibilityBucketCount, chunks, demand_views.count);
        };
        cull(static_chunk_groups);
        // Empty ranges clear the frame bank's previous indirect arguments too.
        {
            list->ResourceBarrier(1, &chunk_barrier);
            list->SetComputeRootUnorderedAccessView(22, dynamic_lod_state.states.resource->GetGPUVirtualAddress());
            const std::array<UINT, 3> dynamic_constants{
                static_cast<UINT>(dynamic_visible_ref_stride),
                std::bit_cast<UINT>(EncodeGrassDeformationRadius(
                    grass_contact.visibility_radius, OcclusionMode::Disabled)),
                dynamic_chunk_groups};
            list->SetComputeRoot32BitConstants(
                6, static_cast<UINT>(dynamic_constants.size()),
                dynamic_constants.data(), 0);
            list->SetComputeRootShaderResourceView(
                16, upload_address +
                        frame_upload.dynamic_visibility_range_offset);
            list->SetComputeRootShaderResourceView(
                34, dynamic_instance_base);
            list->SetComputeRootShaderResourceView(
                35, upload_address +
                        frame_upload.dynamic_ref_data_offset);
            list->SetComputeRootUnorderedAccessView(
                3, frame.dynamic_visible_refs.resource->GetGPUVirtualAddress());
            list->SetComputeRootUnorderedAccessView(
                4, frame.dynamic_draw_args.resource->GetGPUVirtualAddress());
            cull(dynamic_chunk_groups);
        }
    });

    ClusterFrameGraph cluster_graph;
    if (auto prepared = impl_->AddClusterFramePasses(frame_slot, geometry_records_version,
            use_visibility ? &raster_records_version : nullptr, static_instances_version, cluster_graph,
            cluster_record, restored_graph ? nullptr : &pending_graph_layout.cluster,
            restored_graph ? &pending_graph_layout.cluster : nullptr); !prepared)
        return prepared;
    if (auto prepared = impl_->AddClusterOcclusionPass(owned_view, frame_slot, cluster_graph,
            previous_hzb_version, false, restored_graph ? nullptr : &pending_graph_layout.cluster,
            restored_graph ? &pending_graph_layout.cluster : nullptr); !prepared) return prepared;
    if (use_visibility)
    {
        // D3D12 render-target allocations must be initialized by an API discard,
        // clear or copy before shader writes. Keep this Direct operation in the
        // graph so Compute clear waits for initialization after create/resize.
        if (!owned_view.visibility_targets_initialized)
        {
            auto &layout = pending_graph_layout.visibility_discard;
            auto initialize = FramePass(impl_->graph, restored_graph, layout.pass_index, 31, "VisibilityDiscard",
                QueueHint::Direct);
            if (!initialize || (restored_graph && !RestoreSurfaceVersions(layout, surface_versions)))
                return Result::Failure(ErrorCode::InvalidState, "hs_renderer_d3d12",
                    "Visibility discard does not match the retained graph plan.");
            if (!restored_graph)
            {
                visibility_ids_version = initialize->Write(visibility_ids_version, Access::RenderTarget);
                visibility_face_version = initialize->Write(visibility_face_version, Access::RenderTarget);
                DeclareSurfacePlaneWrites(*initialize, surface_versions, Access::RenderTarget, false);
                CaptureSurfaceVersions(surface_versions, layout);
            }
            initialize->SetExecute([&](RenderPassContext &context) {
                auto *list = static_cast<ID3D12GraphicsCommandList *>(context.NativeCommandList());
                for (auto *resource : {owned_view.targets.visibility_ids.resource.Get(),
                        owned_view.targets.visibility_front_face.resource.Get(), owned_view.targets.gbuffer_base.resource.Get(),
                        owned_view.targets.gbuffer_normal.resource.Get(), owned_view.targets.gbuffer_metadata.resource.Get(),
                        owned_view.targets.gbuffer_material.resource.Get(), owned_view.targets.gbuffer_motion.resource.Get(),
                        owned_view.targets.gbuffer_surface_history.resource.Get()})
                    list->DiscardResource(resource, nullptr);
                for (std::uint32_t plane = 0; plane < impl_->material_sidecar_layout.plane_count; ++plane)
                    list->DiscardResource(owned_view.targets.material_sidecars[plane].resource.Get(), nullptr);
            });
        }
        auto &layout = pending_graph_layout.visibility_clear;
        auto clear = FramePass(impl_->graph, restored_graph, layout.pass_index, 25, "VisibilityClear",
            QueueHint::Direct);
        if (!clear || (restored_graph && !RestoreSurfaceVersions(layout, surface_versions)))
            return Result::Failure(ErrorCode::InvalidState, "hs_renderer_d3d12",
                "Visibility clear does not match the retained graph plan.");
        if (!restored_graph)
        {
            visibility_ids_version = clear->Write(visibility_ids_version, Access::UnorderedWrite);
            visibility_face_version = clear->Write(visibility_face_version, Access::UnorderedWrite);
            visibility_counts_version = clear->Write(visibility_counts_version, Access::UnorderedWrite);
            // G-buffer planes are cleared only under uncovered pixels, by MaterialScatter.
            CaptureSurfaceVersions(surface_versions, layout);
        }
        clear->SetExecute([&](RenderPassContext &context) {
            auto *list = static_cast<ID3D12GraphicsCommandList *>(context.NativeCommandList());
            BindCompute(list, view_bindings);
            list->SetPipelineState(impl_->visibility_clear_pipeline.Get());
            list->Dispatch((owned_view.render_width + 7) / 8, (owned_view.render_height + 7) / 8, 1);
        });
    }
    auto &gbuffer_layout = pending_graph_layout.gbuffer;
    auto gbuffer_pass = FramePass(impl_->graph, restored_graph, gbuffer_layout.pass_index, 4, kRenderPassNames[4],
        QueueHint::Direct);
    if (!gbuffer_pass || (restored_graph && !RestoreSurfaceVersions(gbuffer_layout, surface_versions)))
        return Result::Failure(ErrorCode::InvalidState, "hs_renderer_d3d12",
            "G-buffer does not match the retained graph plan.");
    if (!restored_graph)
    {
        DeclareMaterialSampling(*gbuffer_pass, material_sampling,
            use_visibility ? has_masked_material_draw : has_authored_material_draw,
            use_visibility ? MaterialSampling::Opacity : MaterialSampling::Surface);
        impl_->ReadClusterFrame(*gbuffer_pass, cluster_graph, true);
        impl_->ReadHlodFrame(*gbuffer_pass, hlod_graph, true);
        gbuffer_pass->Read(geometry_records_version, Access::ShaderRead);
        gbuffer_pass->Read(material_parameter_version, Access::ShaderRead);
        gbuffer_pass->Read(hero_binding_version, Access::ShaderRead);
        DeclareGeometryPageReads(*gbuffer_pass, geometry_pages);
        gbuffer_pass->Read(dynamic_instances_version, Access::ShaderRead);
        if (!use_visibility && separate_previous_instance_scene)
            gbuffer_pass->Read(previous_instance_snapshot_version, Access::VertexShaderRead);
        if (have_skinned_instances)
            gbuffer_pass->Read(skin_cache_version, Access::ShaderRead);
        gbuffer_pass->Read(contact_map_version, Access::ShaderRead);
        if (!use_visibility && have_skinned_instances && previous_skin_frame_valid)
            gbuffer_pass->Read(previous_skin_cache_version, Access::ShaderRead);
        if (static_instances_buffer) gbuffer_pass->Read(static_instances_version, Access::ShaderRead);
        if (static_refs_buffer) gbuffer_pass->Read(static_refs_version, Access::ShaderRead);
        gbuffer_pass->Read(static_visible_refs_version, Access::ShaderRead);
        gbuffer_pass->Read(static_draw_args_version, Access::IndirectArgs);
        gbuffer_pass->Read(dynamic_visible_refs_version, Access::ShaderRead);
        gbuffer_pass->Read(dynamic_draw_args_version, Access::IndirectArgs);
        DeclareGBufferTargetWrites(*gbuffer_pass, surface_versions, use_visibility, false);
        CaptureSurfaceVersions(surface_versions, gbuffer_layout);
    }
    gbuffer_pass->SetExecuteChecked([&](RenderPassContext &context) -> Result {
        auto *list = static_cast<ID3D12GraphicsCommandList *>(context.NativeCommandList());
        BindGraphics(list, view_bindings);
        bind_scene_roots(list);
        list->ClearDepthStencilView(dsv, D3D12_CLEAR_FLAG_DEPTH, 0.0f, 0, 0, nullptr);
        if (use_visibility)
        {
            const D3D12_CPU_DESCRIPTOR_HANDLE targets[]{rtv_at(kVisibilityRtvOffset),
                rtv_at(kVisibilityRtvOffset + 1)};
            list->OMSetRenderTargets(2, targets, FALSE, &dsv);
            draw_character_instances(list, false);
            if (auto drawn = impl_->DrawClusterGeometry(list, frame_slot, 0); !drawn) return drawn;
            return impl_->DrawHlodGeometry(list, frame_slot, 0);
        }
        constexpr float clear_base[] = {0, 0, 0, 0};
        constexpr float clear_normal[] = {0, 0, 0, 0};
        constexpr float clear_metadata[] = {0, 0, 0, 0};
        list->ClearRenderTargetView(gbuffer_base_rtv, clear_base, 0, nullptr);
        list->ClearRenderTargetView(gbuffer_material_rtv, clear_base, 0, nullptr);
        list->ClearRenderTargetView(gbuffer_motion_rtv, clear_base, 0, nullptr);
        list->ClearRenderTargetView(gbuffer_surface_history_rtv, clear_base, 0, nullptr);
        for (std::uint32_t plane = 0; plane < impl_->material_sidecar_layout.plane_count; ++plane)
            list->ClearRenderTargetView(surface_rtvs[6 + plane], clear_base, 0, nullptr);
        list->ClearRenderTargetView(gbuffer_normal_rtv, clear_normal, 0, nullptr);
        list->ClearRenderTargetView(gbuffer_metadata_rtv, clear_metadata, 0,
                                                   nullptr);
        list->OMSetRenderTargets(surface_target_count, surface_rtvs.data(), FALSE, &dsv);
        list->SetPipelineState(impl_->scene_pipeline.Get());
        list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        draw_character_instances(list, false);
        if (auto drawn = impl_->DrawClusterGeometry(list, frame_slot, 0); !drawn) return drawn;
        return impl_->DrawHlodGeometry(list, frame_slot, 0);
    });

    const auto record_depth_pyramid = [&](RenderPassContext &context) {
        auto *list = static_cast<ID3D12GraphicsCommandList *>(context.NativeCommandList());
        BindCompute(list, view_bindings);
        list->SetComputeRootUnorderedAccessView(
            3, owned_view.targets.hzb_history[hzb_write_index].resource->GetGPUVirtualAddress());
        list->SetPipelineState(impl_->depth_pyramid_reduce_pipeline.Get());
        // Each dispatch folds up to 4 levels through groupshared memory; the
        // first one also copies level 0 from depth.
        constexpr std::uint32_t kLevelsPerDispatch = 4u;
        for (std::uint32_t level = 0; level < owned_view.targets.hzb_layout.count; level += kLevelsPerDispatch)
        {
            const auto &destination = owned_view.targets.hzb_layout.levels[level];
            const std::array<UINT, 2> constants{level, std::min(kLevelsPerDispatch, owned_view.targets.hzb_layout.count - level)};
            list->SetComputeRoot32BitConstants(
                6, static_cast<UINT>(constants.size()), constants.data(), 0);
            list->Dispatch((destination.width + 7u) / 8u,
                                         (destination.height + 7u) / 8u, 1);
            context.UavBarrier(current_hzb);
        }
    };

    auto &depth_layout = pending_graph_layout.depth_pyramid;
    auto depth_pyramid_pass = FramePass(impl_->graph, restored_graph, depth_layout.pass_index, 18,
        kRenderPassNames[18], QueueHint::Direct);
    if (!depth_pyramid_pass) return Result::Failure(ErrorCode::InvalidState, "hs_renderer_d3d12",
        "Depth pyramid does not match the retained graph plan.");
    if (!restored_graph)
    {
        depth_pyramid_pass->Read(depth_version, Access::ComputeRead);
        depth_layout.output = depth_pyramid_pass->Write(current_hzb_version, Access::UnorderedWrite);
    }
    current_hzb_version = depth_layout.output;
    depth_pyramid_pass->SetExecute(
        [&](RenderPassContext &context) { record_depth_pyramid(context); });

    if (auto prepared = impl_->AddClusterOcclusionPass(owned_view, frame_slot, cluster_graph,
            current_hzb_version, true, restored_graph ? nullptr : &pending_graph_layout.cluster,
            restored_graph ? &pending_graph_layout.cluster : nullptr); !prepared) return prepared;
    auto &retest_layout = pending_graph_layout.retest;
    auto retest_pass = FramePass(impl_->graph, restored_graph, retest_layout.pass_index, 19,
        kRenderPassNames[19], QueueHint::Direct);
    if (!retest_pass) return Result::Failure(ErrorCode::InvalidState, "hs_renderer_d3d12",
        "Visibility retest does not match the retained graph plan.");
    if (!restored_graph)
    {
        const auto retest = DeclareVisibilityRetestPass(*retest_pass, {
            .static_instances = static_instances_version, .static_refs = static_refs_version,
            .static_rejected_refs = static_rejected_refs_version, .static_rejected_args = static_rejected_args_version,
            .geometry_records = geometry_records_version, .current_hzb = current_hzb_version,
            .static_retest_refs = static_retest_refs_version, .static_retest_args = static_retest_args_version,
            .static_instances_buffer = static_cast<bool>(static_instances_buffer),
            .static_refs_buffer = static_cast<bool>(static_refs_buffer)});
        retest_layout.records = retest.records;
        retest_layout.refs = retest.refs;
        retest_layout.args = retest.args;
    }
    geometry_records_version = retest_layout.records;
    static_retest_refs_version = retest_layout.refs;
    static_retest_args_version = retest_layout.args;
    retest_pass->SetExecute([&](RenderPassContext &context) {
        auto *list = static_cast<ID3D12GraphicsCommandList *>(context.NativeCommandList());
        BindCompute(list, view_bindings);
        list->SetPipelineState(impl_->visibility_retest_pipeline.Get());
        list->SetComputeRootUnorderedAccessView(22,
            (static_lod_state ? static_lod_state->states : dynamic_lod_state.states).resource->GetGPUVirtualAddress());
        list->SetComputeRootUnorderedAccessView(21, frame.geometry_draw_records.resource->GetGPUVirtualAddress());
        const std::array<UINT, 2> visibility_constants{
            static_cast<UINT>(visible_ref_stride),
            std::bit_cast<UINT>(EncodeGrassDeformationRadius(
                grass_contact.visibility_radius, OcclusionMode::Enabled))};
        list->SetComputeRoot32BitConstants(
            6, static_cast<UINT>(visibility_constants.size()),
            visibility_constants.data(), 0);
        list->SetComputeRootShaderResourceView(
            16, upload_address + frame_upload.retest_visibility_range_offset);
        list->SetComputeRootShaderResourceView(
            17, owned_view.targets.hzb_history[hzb_write_index].resource->GetGPUVirtualAddress());
        list->SetComputeRootShaderResourceView(
            34, static_scene && impl_->static_gpu_scene
                ? impl_->static_gpu_scene->instances.resource->GetGPUVirtualAddress()
                : dynamic_instance_base);
        list->SetComputeRootShaderResourceView(
            35, frame.static_rejected_refs.resource->GetGPUVirtualAddress());
        list->SetComputeRootUnorderedAccessView(
            3, frame.static_retest_refs.resource->GetGPUVirtualAddress());
        list->SetComputeRootUnorderedAccessView(
            4, frame.static_retest_args.resource->GetGPUVirtualAddress());
        list->SetComputeRootUnorderedAccessView(
            8, frame.static_rejected_args.resource->GetGPUVirtualAddress());
        list->Dispatch(kGpuVisibilityBucketCount, 1, 1);
    });

    auto &gbuffer_retest_layout = pending_graph_layout.gbuffer_retest;
    auto gbuffer_retest_pass = FramePass(impl_->graph, restored_graph, gbuffer_retest_layout.pass_index, 20,
        kRenderPassNames[20], QueueHint::Direct);
    if (!gbuffer_retest_pass || (restored_graph && !RestoreSurfaceVersions(gbuffer_retest_layout, surface_versions)))
        return Result::Failure(ErrorCode::InvalidState, "hs_renderer_d3d12",
            "G-buffer retest does not match the retained graph plan.");
    if (!restored_graph)
    {
        DeclareMaterialSampling(*gbuffer_retest_pass, material_sampling,
            use_visibility ? has_masked_material_draw : has_authored_material_draw,
            use_visibility ? MaterialSampling::Opacity : MaterialSampling::Surface);
        impl_->ReadClusterFrame(*gbuffer_retest_pass, cluster_graph, true, true);
        impl_->ReadHlodFrame(*gbuffer_retest_pass, hlod_graph, false);
        gbuffer_retest_pass->Read(geometry_records_version, Access::ShaderRead);
        gbuffer_retest_pass->Read(material_parameter_version, Access::ShaderRead);
        DeclareGeometryPageReads(*gbuffer_retest_pass, geometry_pages);
        if (static_instances_buffer)
            gbuffer_retest_pass->Read(static_instances_version, Access::ShaderRead);
        if (static_refs_buffer)
            gbuffer_retest_pass->Read(static_refs_version, Access::ShaderRead);
        gbuffer_retest_pass->Read(static_retest_refs_version, Access::ShaderRead);
        gbuffer_retest_pass->Read(static_retest_args_version, Access::IndirectArgs);
        DeclareGBufferTargetWrites(*gbuffer_retest_pass, surface_versions, use_visibility, true);
        CaptureSurfaceVersions(surface_versions, gbuffer_retest_layout);
    }
    gbuffer_retest_pass->SetExecuteChecked([&](RenderPassContext &context) -> Result {
        auto *list = static_cast<ID3D12GraphicsCommandList *>(context.NativeCommandList());
        BindGraphics(list, view_bindings);
        bind_scene_roots(list, false);
        const D3D12_CPU_DESCRIPTOR_HANDLE targets[] = {
            gbuffer_base_rtv, gbuffer_normal_rtv, gbuffer_metadata_rtv,
            gbuffer_material_rtv, gbuffer_motion_rtv, gbuffer_surface_history_rtv};
        list->RSSetViewports(1, &viewport);
        list->RSSetScissorRects(1, &scissor);
        if (use_visibility)
        {
            const D3D12_CPU_DESCRIPTOR_HANDLE visibility_targets[]{rtv_at(kVisibilityRtvOffset),
                rtv_at(kVisibilityRtvOffset + 1)};
            list->OMSetRenderTargets(2, visibility_targets, FALSE, &dsv);
        }
        else list->OMSetRenderTargets(surface_target_count, surface_rtvs.data(), FALSE, &dsv);
        if (auto drawn = impl_->DrawClusterGeometry(list, frame_slot, 0, true); !drawn) return drawn;
        if (!static_scene || !impl_->static_gpu_scene) return Result::Success();
        list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        list->SetGraphicsRootShaderResourceView(
            34, impl_->static_gpu_scene->instances.resource->GetGPUVirtualAddress());
        for (std::size_t asset = 0; asset < static_environment_ranges.size(); ++asset)
        {
            if (static_environment_ranges[asset].second == 0 ||
                retest_visibility_ranges[asset].count == 0) continue;
            list->SetGraphicsRoot32BitConstant(
                6, (impl_->material_parameter_bases[render_data::EnvironmentGeometryMaterialOrdinal(static_cast<std::uint32_t>(asset / 3))] << 1) | 1u, 1);
            list->SetGraphicsRootShaderResourceView(
                35, frame.static_retest_refs.resource->GetGPUVirtualAddress());
            if (auto result = impl_->DrawGeometry(list, frame_slot,
                    environment_pipeline(asset, false), *bucket_pages[asset],
                    retest_geometry_passes[asset], frame.static_retest_args.resource.Get(),
                    asset * kGeometryArgumentStride); !result)
                return result;
        }
        return Result::Success();
    });

    // Retest19/53 only changed main-view records/counts.
    auto &final_depth_layout = pending_graph_layout.final_depth_pyramid;
    auto final_depth_pyramid_pass = FramePass(impl_->graph, restored_graph, final_depth_layout.pass_index, 21,
        kRenderPassNames[21], QueueHint::Compute);
    if (!final_depth_pyramid_pass) return Result::Failure(ErrorCode::InvalidState, "hs_renderer_d3d12",
        "Final depth pyramid does not match the retained graph plan.");
    if (!restored_graph)
    {
        final_depth_pyramid_pass->Read(depth_version, Access::ComputeRead);
        final_depth_layout.output = final_depth_pyramid_pass->ReadWrite(current_hzb_version, Access::UnorderedWrite);
    }
    current_hzb_version = final_depth_layout.output;
    final_depth_pyramid_pass->SetExecute(
        [&](RenderPassContext &context) { record_depth_pyramid(context); });

    if (use_visibility)
    {
        auto &records_layout = pending_graph_layout.raster_records;
        auto records = FramePass(impl_->graph, restored_graph, records_layout.pass_index, 26, "RasterDrawRecords",
            QueueHint::Direct);
        if (!records) return Result::Failure(ErrorCode::InvalidState, "hs_renderer_d3d12",
            "Raster draw records do not match the retained graph plan.");
        if (!restored_graph)
        {
            records->Read(geometry_records_version, Access::ComputeRead);
            records->Read(static_visible_refs_version, Access::ComputeRead);
            records->Read(dynamic_visible_refs_version, Access::ComputeRead);
            records->Read(static_retest_refs_version, Access::ComputeRead);
            records_layout.output = records->ReadWrite(raster_records_version, Access::UnorderedWrite);
        }
        raster_records_version = records_layout.output;
        records->SetExecute([&](RenderPassContext &context) {
            auto *list = static_cast<ID3D12GraphicsCommandList *>(context.NativeCommandList());
            BindCompute(list, view_bindings);
            list->SetPipelineState(impl_->raster_records_pipeline.Get());
            for (std::uint32_t i = 0; i < visibility_frame.ranges_cpu.size(); ++i)
            {
                const auto groups = (visibility_frame.ranges_cpu[i].instance_capacity + 63u) / 64u;
                list->SetComputeRoot32BitConstant(6, i, 0);
                list->Dispatch(std::min(groups, 65535u), (groups + 65534u) / 65535u, 1);
            }
        });
        auto &count_layout = pending_graph_layout.material_count;
        auto count = FramePass(impl_->graph, restored_graph, count_layout.pass_index, 27, "MaterialCount",
            QueueHint::Direct);
        if (!count) return Result::Failure(ErrorCode::InvalidState, "hs_renderer_d3d12",
            "Material count does not match the retained graph plan.");
        if (!restored_graph)
        {
            count->Read(geometry_records_version, Access::ComputeRead);
            count->Read(hero_binding_version, Access::ComputeRead);
            for (const auto &page : geometry_pages) count->Read(page.version, Access::ComputeRead);
            count->Read(visibility_ids_version, Access::ComputeRead);
            count->Read(raster_records_version, Access::ComputeRead);
            count_layout.output = count->ReadWrite(visibility_counts_version, Access::UnorderedWrite);
            // Count parks each pixel's classified variant in the metadata plane;
            // MaterialScatter reads it back instead of classifying again.
            gbuffer_metadata_version = count->ReadWrite(gbuffer_metadata_version, Access::UnorderedWrite);
        }
        visibility_counts_version = count_layout.output;
        count->SetExecute([&](RenderPassContext &context) {
            auto *list = static_cast<ID3D12GraphicsCommandList *>(context.NativeCommandList());
            BindCompute(list, view_bindings);
            list->SetPipelineState(impl_->visibility_count_pipeline.Get());
            list->Dispatch((owned_view.render_width + 7) / 8, (owned_view.render_height + 7) / 8, 1);
        });
        auto &prefix_layout = pending_graph_layout.material_prefix;
        auto prefix = FramePass(impl_->graph, restored_graph, prefix_layout.pass_index, 28, "MaterialPrefix",
            QueueHint::Direct);
        if (!prefix) return Result::Failure(ErrorCode::InvalidState, "hs_renderer_d3d12",
            "Material prefix does not match the retained graph plan.");
        if (!restored_graph)
        {
            prefix_layout.first = prefix->ReadWrite(visibility_counts_version, Access::UnorderedWrite);
            prefix_layout.second = prefix->Write(visibility_args_version, Access::UnorderedWrite);
        }
        visibility_counts_version = prefix_layout.first;
        visibility_args_version = prefix_layout.second;
        prefix->SetExecute([&](RenderPassContext &context) {
            auto *list = static_cast<ID3D12GraphicsCommandList *>(context.NativeCommandList());
            BindCompute(list, view_bindings);
            list->SetPipelineState(impl_->visibility_prefix_pipeline.Get());
            list->Dispatch(1, 1, 1);
        });
        auto &scatter_layout = pending_graph_layout.material_scatter;
        auto scatter = FramePass(impl_->graph, restored_graph, scatter_layout.pass_index, 29, "MaterialScatter",
            QueueHint::Direct);
        if (!scatter || (restored_graph &&
                !RestoreSurfaceVersions(pending_graph_layout.material_scatter_surface, surface_versions)))
            return Result::Failure(ErrorCode::InvalidState, "hs_renderer_d3d12",
                "Material scatter does not match the retained graph plan.");
        if (!restored_graph)
        {
            scatter->Read(geometry_records_version, Access::ComputeRead);
            scatter->Read(hero_binding_version, Access::ComputeRead);
            for (const auto &page : geometry_pages) scatter->Read(page.version, Access::ComputeRead);
            scatter->Read(visibility_ids_version, Access::ComputeRead);
            scatter->Read(raster_records_version, Access::ComputeRead);
            visibility_counts_version = scatter->ReadWrite(visibility_counts_version, Access::UnorderedWrite);
            scatter_layout.first = visibility_counts_version;
            scatter_layout.second = scatter->Write(visibility_pixels_version, Access::UnorderedWrite);
            // Uncovered pixels get the surface clear here; Material.Resolve
            // writes every classified pixel, so VisibilityClear no longer
            // clears the G-buffer planes under covered pixels.
            DeclareSurfacePlaneWrites(*scatter, surface_versions, Access::UnorderedWrite, true);
            CaptureSurfaceVersions(surface_versions, pending_graph_layout.material_scatter_surface);
        }
        visibility_counts_version = scatter_layout.first;
        visibility_pixels_version = scatter_layout.second;
        scatter->SetExecute([&](RenderPassContext &context) {
            auto *list = static_cast<ID3D12GraphicsCommandList *>(context.NativeCommandList());
            BindCompute(list, view_bindings);
            list->SetPipelineState(impl_->visibility_scatter_pipeline.Get());
            list->Dispatch((owned_view.render_width + 7) / 8, (owned_view.render_height + 7) / 8, 1);
        });
        auto &resolve_layout = pending_graph_layout.surface_resolve;
        auto resolve = FramePass(impl_->graph, restored_graph, resolve_layout.pass_index, 30, "Material.Resolve",
            QueueHint::Direct);
        if (!resolve || (restored_graph && !RestoreSurfaceVersions(resolve_layout, surface_versions)))
            return Result::Failure(ErrorCode::InvalidState, "hs_renderer_d3d12",
                "Surface resolve does not match the retained graph plan.");
        if (!restored_graph)
        {
            DeclareMaterialSampling(*resolve, material_sampling, has_authored_material_draw, MaterialSampling::Surface,
                Access::ComputeRead);
            impl_->ReadClusterFrame(*resolve, cluster_graph, false);
            impl_->ReadHlodFrame(*resolve, hlod_graph, false);
            resolve->Read(visibility_ids_version, Access::ComputeRead);
            resolve->Read(visibility_face_version, Access::ComputeRead);
            resolve->Read(depth_version, Access::ComputeRead);
            resolve->Read(raster_records_version, Access::ComputeRead);
            resolve->Read(geometry_records_version, Access::ComputeRead);
            resolve->Read(material_parameter_version, Access::ComputeRead);
            resolve->Read(hero_binding_version, Access::ComputeRead);
            resolve->Read(visibility_pixels_version, Access::ComputeRead);
            resolve->Read(visibility_counts_version, Access::ComputeRead);
            resolve->Read(visibility_args_version, Access::IndirectArgs);
            resolve->Read(static_visible_refs_version, Access::ComputeRead);
            resolve->Read(dynamic_visible_refs_version, Access::ComputeRead);
            resolve->Read(static_retest_refs_version, Access::ComputeRead);
            resolve->Read(dynamic_instances_version, Access::ComputeRead);
            if (separate_previous_instance_scene)
                resolve->Read(previous_instance_snapshot_version, Access::ComputeRead);
            if (static_instances_buffer) resolve->Read(static_instances_version, Access::ComputeRead);
            if (have_skinned_instances) resolve->Read(skin_cache_version, Access::ComputeRead);
            resolve->Read(contact_map_version, Access::ComputeRead);
            if (have_skinned_instances && previous_skin_frame_valid)
                resolve->Read(previous_skin_cache_version, Access::ComputeRead);
            for (const auto &page : geometry_pages) resolve->Read(page.version, Access::ComputeRead);
            DeclareSurfacePlaneWrites(*resolve, surface_versions, Access::UnorderedWrite, true);
            CaptureSurfaceVersions(surface_versions, resolve_layout);
        }
        resolve->SetExecute([&](RenderPassContext &context) {
            auto *list = static_cast<ID3D12GraphicsCommandList *>(context.NativeCommandList());
            BindSurfaceCompute(list, view_bindings);
            list->SetComputeRootShaderResourceView(34, dynamic_instance_base);
            const auto dispatch = [&](UINT variant) {
                list->SetComputeRoot32BitConstant(6, variant, 0);
                list->ExecuteIndirect(impl_->dispatch_signature.Get(), 1,
                    owned_view.targets.visibility_dispatch_args.resource.Get(),
                    variant * sizeof(D3D12_DISPATCH_ARGUMENTS), nullptr, 0);
            };
            list->SetPipelineState(impl_->surface_resolve_pipeline.Get());
            dispatch(0);
            UINT variant = 1;
            for (const auto &pipeline : impl_->environment_material_resolve_pipelines)
            {
                list->SetPipelineState(pipeline.Get());
                dispatch(variant++);
            }
            list->SetPipelineState(impl_->character_resolve_pipeline.Get());
            for (; variant < kVisibilityVariantCount; ++variant)
                dispatch(variant);
        });
    }
    // Every successful feature registration needs a completion, including early
    // returns during graph construction/preparation and partial submissions.
    struct PendingFrameEffects
    {
        Impl &renderer;
        Impl::OwnedView &view;
        FrameContext &frame;
        CompletionSet completion;
        bool ambient{}, reconstruction{}, diffusion{}, reflections{}, transparency{}, probe{}, hdr_post{}, lights{}, shadows{};
        bool local_probes{}, volumetrics{}, presentation{}, local_shadows{}, screen_overlay{}, adaptive{}, decal_surface{};
        std::shared_ptr<const StaticRenderScene> probe_scene;
        render_data::SceneProbeRevisions probe_revisions;
        ~PendingFrameEffects()
        {
            if (!ambient && !reconstruction && !diffusion && !reflections && !transparency && !probe && !hdr_post && !lights && !shadows && !local_probes && !volumetrics && !presentation && !local_shadows && !screen_overlay && !adaptive && !decal_surface) return;
            frame.completion.Merge(completion);
            if (decal_surface)
                (void)view.decal_surface.CompleteSubmission(renderer.graph, completion, false);
            if (adaptive)
                (void)view.adaptive_shading.CompleteSubmission(renderer.graph, completion, false);
            if (ambient)
                (void)view.ambient_occlusion.CompleteSubmission(renderer.graph, completion, false);
            if (reconstruction)
                (void)view.reconstruction_guides.CompleteSubmission(renderer.graph, completion, false);
            if (presentation)
                (void)renderer.presentation_guides.CompleteSubmission(renderer.graph, completion, false);
            if (diffusion)
                (void)view.subsurface.CompleteSubmission(renderer.graph, completion, false);
            if (reflections)
                (void)view.screen_reflections.CompleteSubmission(renderer.graph, completion, false);
            if (transparency)
                (void)view.translucency.CompleteSubmission(renderer.graph, completion, false);
            if (probe)
                (void)renderer.lighting_probe.CompleteSubmission(renderer.graph, completion, false);
            if (hdr_post)
                (void)view.hdr_post.CompleteSubmission(renderer.graph, completion, false);
            if (screen_overlay)
                (void)view.screen_overlay.CompleteSubmission(renderer.graph, completion, false);
            if (lights)
                (void)view.light_list.CompleteSubmission(renderer.graph, completion, false);
            if (shadows)
                (void)view.virtual_shadows.CompleteSubmission(renderer.graph, completion, false);
            if (local_shadows)
                (void)view.local_shadows.CompleteSubmission(renderer.graph, completion, false);

            if (local_probes)
                (void)renderer.local_probes.CompleteSubmission(renderer.graph, completion, false, probe_scene, probe_revisions);
            if (volumetrics)
                (void)view.volumetrics.CompleteSubmission(renderer.graph, completion, false);
            view.temporal_history_valid = false;
            view.hzb_history_valid = false;
            // Aborted service targets cannot be reused; SDK recording may also
            // have mutated its private context before GPU submission.
            renderer.frame_submission_faulted = true;
        }
    } pending_effects{*impl_, owned_view, frame};
    const auto graph_completed = impl_->graph_queue_executor.Completed();
    auto *surface_base_resource = owned_view.targets.gbuffer_base.resource.Get();
    auto *surface_normal_resource = owned_view.targets.gbuffer_normal.resource.Get();
    auto *surface_material_resource = owned_view.targets.gbuffer_material.resource.Get();
    DecalSurfaceOutputs decal_surface_outputs;
    if (constants->vfx_decal_count.x)
    {
        DecalSurfaceInputs inputs;
        inputs.depth = {depth_version, owned_view.targets.depth.resource.Get()};
        inputs.metadata = {gbuffer_metadata_version, owned_view.targets.gbuffer_metadata.resource.Get()};
        inputs.base = {gbuffer_base_version, surface_base_resource};
        inputs.normal = {gbuffer_normal_version, surface_normal_resource};
        inputs.material = {gbuffer_material_version, surface_material_resource};
        inputs.commands = {impl_->graph.Version(imports.Buffer(frame.upload,
            Access::AllShaderRead, "DecalFrameCommands")), frame.upload.resource.Get()};
        inputs.parameters = {material_parameter_version, impl_->material_parameters.resource.Get()};
        inputs.gradient = {impl_->graph.Version(imports.Texture(impl_->vfx_gradient,
            Access::AllShaderRead, "DecalGradient")), impl_->vfx_gradient.resource.Get()};
        std::array<AllocationResource *, 2> textures{&impl_->vfx_fracture_decals, &impl_->vfx_organic_decals};
        for (std::size_t i = 0; i < textures.size(); ++i)
        {
            inputs.textures[i] = {impl_->graph.Version(imports.Texture(*textures[i],
                Access::AllShaderRead, i == 0 ? "DecalFractureArray" : "DecalOrganicArray")), textures[i]->resource.Get()};
            inputs.materials[i] = {impl_->decal_material_programs[i], impl_->decal_parameter_bases[i],
                impl_->decal_parameter_counts[i]};
        }
        inputs.command_byte_offset = frame_upload.decal_data_offset;
        inputs.command_count = constants->vfx_decal_count.x;
        inputs.parameter_slot_count = impl_->material_parameter_slot_count;
        inputs.render_active = owned_view.state.render_active;
        inputs.frame_slot = frame_slot;
        inputs.completed = graph_completed;
        inputs.main_table_gpu = view_bindings.tables.history_read;
        inputs.main_heap = impl_->srv_heap.Get();
        DecalSurfaceConstants camera;
        camera.inverse_view_projection = constants->inverse_view_projection;
        camera.view_origin = constants->surface_view_origin;
        pending_effects.decal_surface = true;
        const auto registered = restored_graph
            ? owned_view.decal_surface.BindRetained(impl_->graph, inputs, camera,
                pending_graph_layout.decal_surface, decal_surface_outputs)
            : owned_view.decal_surface.Register(impl_->graph, inputs, camera,
                decal_surface_outputs, &pending_graph_layout.decal_surface);
        if (!registered) return registered;
        gbuffer_base_version = decal_surface_outputs.base.version;
        gbuffer_normal_version = decal_surface_outputs.normal.version;
        gbuffer_material_version = decal_surface_outputs.material.version;
        surface_base_resource = decal_surface_outputs.base.resource;
        surface_normal_resource = decal_surface_outputs.normal.resource;
        surface_material_resource = decal_surface_outputs.material.resource;
    }
    WriteSurfaceDescriptors(view_heaps, {
        .base = surface_base_resource,
        .normal = surface_normal_resource,
        .material = surface_material_resource,
    });
    cpu_timings.graph_base_passes_us = stage_clock.Lap(graph_substage_start);
    if ((primary_sun && owned_view.virtual_shadows.AllocatedBytes() != 0) || owned_view.local_shadows.AllocatedBytes() != 0)
    {
        reads.push_back({geometry_records_version, Access::ShaderRead});
        reads.push_back({dynamic_instances_version, Access::ShaderRead});
        reads.push_back({material_parameter_version, Access::ShaderRead});
        reads.push_back({hero_binding_version, Access::ShaderRead});
        reads.push_back({impl_->graph.Version(imports.Buffer(frame.upload, Access::ShaderRead, "ShadowFrameInputs")), Access::ShaderRead});
        if (static_instances_buffer) reads.push_back({static_instances_version, Access::ShaderRead});
        if (static_refs_buffer) reads.push_back({static_refs_version, Access::ShaderRead});
        if (have_skinned_instances) reads.push_back({skin_cache_version, Access::ShaderRead});
        reads.push_back({contact_map_version, Access::ShaderRead});
        for (const auto &entry : geometry_pages)
        {
            reads.push_back({entry.version, Access::VertexShaderRead});
        }
        virtual_shadow_inputs.declare_material_sampling = [&](PassBuilder &pass) {
            DeclareMaterialSampling(pass, material_sampling, has_masked_material_draw, MaterialSampling::Opacity);
        };
        virtual_shadow_inputs.depth = depth_version;
        virtual_shadow_inputs.native_reads = reads;
        const auto draw_shadows = [&](RenderPassContext &context, const auto &outputs,
                std::span<const VirtualShadowDrawBatch> batches) -> Result {
            if (batches.empty()) return Result::Success();
            auto *list = static_cast<ID3D12GraphicsCommandList *>(context.NativeCommandList());
            BindGraphicsRoots(list, view_bindings);
            list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            ID3D12Resource *mesh_counts{};
            if constexpr (requires { outputs.counts_resource; })
                mesh_counts = outputs.counts_resource;
            BindSceneDeformationRoots(list, view_bindings, true, false);
            int bound_scene = -1;
            ID3D12PipelineState *bound_pipeline{};
            const GeometryPageGpu *bound_page{};
            for (const auto &batch : batches)
            {
                const auto &binding = bindings[batch.group_index];
                if (static_cast<int>(binding.immutable) != bound_scene)
                {
                    list->SetGraphicsRootShaderResourceView(34, binding.immutable
                        ? impl_->static_gpu_scene->instances.resource->GetGPUVirtualAddress() : dynamic_instance_base);
                    list->SetGraphicsRootShaderResourceView(35, binding.immutable
                        ? static_ref_resource->GetGPUVirtualAddress()
                        : upload_address + frame_upload.dynamic_ref_data_offset);
                    bound_scene = static_cast<int>(binding.immutable);
                }
                list->SetGraphicsRoot32BitConstant(6, binding.material, 1);
                const bool mesh = batch.group.frontend == VirtualShadowFrontend::Mesh;
                const auto &pipelines = batch.level_draw
                    ? (mesh ? impl_->virtual_shadow_level_mesh_pipelines : impl_->virtual_shadow_level_indexed_pipelines)
                    : (mesh ? impl_->virtual_shadow_mesh_pipelines : impl_->virtual_shadow_indexed_pipelines);
                const auto pipeline = pipelines.find(binding.pipeline);
                if (pipeline == pipelines.end()) return Result::Failure(ErrorCode::InvalidState,
                    "hs_renderer_d3d12", "Virtual draw has no zero-bias native shadow pipeline.");
                if (pipeline->second.Get() != bound_pipeline)
                {
                    bound_pipeline = pipeline->second.Get();
                    list->SetPipelineState(bound_pipeline);
                }
                if (!mesh && binding.page != bound_page)
                {
                    bound_page = binding.page;
                    list->IASetVertexBuffers(0, 1, &binding.page->vertex_view);
                    list->IASetIndexBuffer(&binding.page->index_view);
                }
                auto *count_buffer = mesh ? mesh_counts : nullptr;
                list->ExecuteIndirect(mesh
                    ? impl_->cluster_mesh_signature.Get() : impl_->indexed_geometry_signature.Get(), batch.maximum_commands,
                    mesh ? outputs.mesh_arguments : outputs.indexed_arguments,
                    batch.argument_offset, count_buffer, count_buffer ? batch.count_offset : 0);
            }
            return Result::Success();
        };
        virtual_shadow_inputs.draw = draw_shadows;
        if (primary_sun && owned_view.virtual_shadows.AllocatedBytes() != 0)
        {
            pending_effects.shadows = true;
            const auto registered_virtual_shadows = restored_graph
                ? owned_view.virtual_shadows.BindRetained(impl_->graph, virtual_shadow_inputs, shadow_plan,
                    pending_graph_layout.virtual_shadows, virtual_shadow_outputs)
                : owned_view.virtual_shadows.Register(impl_->graph, virtual_shadow_inputs, shadow_plan,
                    virtual_shadow_outputs, &pending_graph_layout.virtual_shadows);
            if (!registered_virtual_shadows) return registered_virtual_shadows;
            auto destination = FrameCpuDescriptor(view_heaps, kVirtualShadowDescriptorOffset);
            for (const auto srv : virtual_shadow_outputs.srvs)
            {
                impl_->device->CopyDescriptorsSimple(1, destination, srv, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
                destination.ptr += impl_->srv_stride;
            }
        }
        if (owned_view.local_shadows.AllocatedBytes() != 0)
        {
            LocalShadowGraphInputs local_shadow_input;
            local_shadow_input.declare_material_sampling = virtual_shadow_inputs.declare_material_sampling;
            local_shadow_input.native_reads = reads;
            local_shadow_input.draw = draw_shadows;
            pending_effects.local_shadows = true;
            const auto registered_local_shadows = restored_graph
                ? owned_view.local_shadows.BindRetained(impl_->graph, local_shadow_input, local_shadow_plan,
                    pending_graph_layout.local_shadows, local_shadow_outputs)
                : owned_view.local_shadows.Register(impl_->graph, local_shadow_input, local_shadow_plan,
                    local_shadow_outputs, &pending_graph_layout.local_shadows);
            if (!registered_local_shadows) return registered_local_shadows;
            auto destination = FrameCpuDescriptor(view_heaps, kLocalShadowDescriptorOffset);
            for (const auto srv : local_shadow_outputs.srvs)
            {
                impl_->device->CopyDescriptorsSimple(1, destination, srv, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
                destination.ptr += impl_->srv_stride;
            }
        }
    }
    if (csm_required)
    {
        const auto shadow_initial = impl_->enhanced && owned_view.shadow_atlas.graph_access == Access::Undefined
            ? Access::Common : initial_depth_access;
        shadow = imports.Texture(owned_view.shadow_atlas, shadow_initial, "Shadow");
        shadow_version = impl_->graph.Version(shadow);
        auto &layout = pending_graph_layout.cascaded_shadow;
        auto shadow_pass = FramePass(impl_->graph, restored_graph, layout.pass_index, 2, kRenderPassNames[2],
            QueueHint::Direct);
        if (!shadow_pass) return Result::Failure(ErrorCode::InvalidState, "hs_renderer_d3d12",
            "Cascaded shadow does not match the retained graph plan.");
        if (!restored_graph)
        {
            // Declared after the retest passes: CSM reads the retested geometry records
            // and the cluster commands culled against the current HZB.
            DeclareMaterialSampling(*shadow_pass, material_sampling, has_masked_material_draw,
                MaterialSampling::Opacity);
            DeclareGeometryPageReads(*shadow_pass, geometry_pages);
            impl_->ReadClusterFrame(*shadow_pass, cluster_graph, true);
            impl_->ReadHlodFrame(*shadow_pass, hlod_graph, true);
            DeclareCascadedShadowSceneReads(*shadow_pass, {.geometry_records = geometry_records_version,
                .material_parameters = material_parameter_version, .hero_bindings = hero_binding_version,
                .dynamic_instances = dynamic_instances_version, .skin_cache = skin_cache_version,
                .contact_map = contact_map_version, .static_instances = static_instances_version,
                .static_refs = static_refs_version, .static_visible_refs = static_visible_refs_version,
                .static_draw_args = static_draw_args_version, .dynamic_visible_refs = dynamic_visible_refs_version,
                .dynamic_draw_args = dynamic_draw_args_version, .skinned_instances = have_skinned_instances,
                .static_instances_buffer = static_cast<bool>(static_instances_buffer),
                .static_refs_buffer = static_cast<bool>(static_refs_buffer)});
            layout.output = shadow_pass->Write(shadow_version, Access::DepthWrite);
        }
        shadow_version = layout.output;
        shadow_pass->SetExecuteChecked([&](RenderPassContext &context) -> Result {
            auto *list = static_cast<ID3D12GraphicsCommandList *>(context.NativeCommandList());
            BindGraphics(list, view_bindings);
            bind_scene_roots(list, true, false);
            const auto shadow_size =
                static_cast<float>(CsmShadowResolution(impl_->config.shadow_resolution));
            list->SetPipelineState(impl_->shadow_pipeline.Get());
            list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            auto handle = dsv;
            handle.ptr += impl_->dsv_stride;
            list->OMSetRenderTargets(0, nullptr, FALSE, &handle);
            list->ClearDepthStencilView(handle, D3D12_CLEAR_FLAG_DEPTH, 0.0f, 0, 0, nullptr);
            for (std::uint32_t cascade = 0; cascade < 3; ++cascade)
            {
                const UINT tile = static_cast<UINT>(shadow_size);
                const UINT x = cascade == 1 ? tile : 0u;
                const UINT y = cascade == 2 ? tile : 0u;
                const D3D12_VIEWPORT tile_view{static_cast<float>(x), static_cast<float>(y), static_cast<float>(tile), static_cast<float>(tile), 0, 1};
                const D3D12_RECT tile_rect{static_cast<LONG>(x), static_cast<LONG>(y), static_cast<LONG>(x + tile), static_cast<LONG>(y + tile)};
                list->RSSetViewports(1, &tile_view );
                list->RSSetScissorRects(1, &tile_rect);
                list->SetGraphicsRoot32BitConstant(6, cascade, 0);
                draw_character_instances(list,true,cascade);
                if (auto drawn = impl_->DrawClusterGeometry(list, frame_slot, cascade + 1); !drawn)
                    return drawn;
                if (auto drawn = impl_->DrawHlodGeometry(list, frame_slot, cascade + 1); !drawn) return drawn;
            }
            list->RSSetViewports(1, &viewport);
            list->RSSetScissorRects(1, &scissor);
            return Result::Success();
        });
    }
    // t5 is post-table slot3. Bind a typed null when there is no current CSM;
    // even speculative shader sampling cannot touch a stale/unwritten atlas.
    for (const auto offset : {0u,kToneMapInputDescriptorOffset,kFxaaInputDescriptorOffset})
        WriteTextureDescriptor(view_heaps, offset + 3u, csm_required ? owned_view.shadow_atlas.resource.Get() : nullptr,
            DXGI_FORMAT_R32_FLOAT);
    cpu_timings.graph_shadows_us = stage_clock.Lap(graph_substage_start);
    LightingProbeOutputs probe_outputs;
    const auto registered_probe = restored_graph
        ? impl_->lighting_probe.BindRetained(impl_->graph,
            graph_completed, pending_graph_layout.probe, probe_outputs)
        : impl_->lighting_probe.Register(impl_->graph,
            graph_completed, probe_outputs, &pending_graph_layout.probe);
    if (!registered_probe) return registered_probe;
    pending_effects.probe = true;
    CopyFrameDescriptors(view_heaps, kProbeDescriptorOffset, probe_outputs.srvs);
    LightListInputs light_inputs;
    light_inputs.lights = frame_lights;
    light_inputs.local_shadow_records = local_shadow_outputs.light_records;
    light_inputs.transient_light_ids = transient_light_ids;
    light_inputs.render_active = owned_view.state.render_active;
    light_inputs.frame_slot = frame_slot;
    light_inputs.completed = graph_completed;
    DirectX::XMStoreFloat4x4(&light_inputs.unjittered_view, view);
    DirectX::XMStoreFloat4x4(&light_inputs.unjittered_projection, projection);
    light_inputs.camera_origin = lod_eye;
    light_inputs.near_plane = near_plane;
    light_inputs.far_plane = far_plane;
    LightListOutputs light_outputs;
    const auto registered_lights = restored_graph
        ? owned_view.light_list.BindRetained(impl_->graph, light_inputs,
            pending_graph_layout.light_list, light_outputs)
        : owned_view.light_list.Register(impl_->graph, light_inputs, light_outputs,
            &pending_graph_layout.light_list);
    if (!registered_lights) return registered_lights;
    pending_effects.lights = true;
    CopyFrameDescriptors(view_heaps, kLightListDescriptorOffset, light_outputs.srvs);
    const auto frame_descriptor_base = FrameCpuDescriptor(view_heaps, 0);
    local_probe_inputs.completed = graph_completed;
    LocalProbeOutputs local_probe_outputs;
    pending_effects.probe_scene = static_scene;
    pending_effects.local_probes = impl_->local_probes.AllocatedBytes() != 0;
    const auto registered_local_probe = restored_graph
        ? impl_->local_probes.BindRetained(impl_->graph, local_probe_inputs,
            local_probe_plan, pending_graph_layout.local_probe, local_probe_outputs)
        : impl_->local_probes.Register(impl_->graph, local_probe_inputs,
            local_probe_plan, local_probe_outputs, &pending_graph_layout.local_probe);
    if (!registered_local_probe) return registered_local_probe;
    pending_effects.probe_revisions = local_probe_outputs.revisions;
    if (local_probe_outputs.srvs[0].ptr)
        CopyFrameDescriptors(view_heaps, kLocalProbeDescriptorOffset, local_probe_outputs.srvs);
    const LightingReads lighting_reads{
        .local_shadows = local_shadow_outputs,
        .local_probes = local_probe_outputs,
        .virtual_shadows = virtual_shadow_outputs,
        .probe = probe_outputs,
        .lights = light_outputs,
    };
    cpu_timings.graph_light_probes_us = stage_clock.Lap(graph_substage_start);
    const auto decode_feedback = impl_->texture_feedback.AddDecodePass(impl_->graph, frame_slot,
        feedback_layout, restored_graph, feedback_requests);
    if (!decode_feedback) return decode_feedback;
    const auto texture_guide = [&](ResourceVersion version) {
        return AmbientOcclusionGuide{version, version.resource
            ? static_cast<ID3D12Resource *>(impl_->graph.Resolve(version.resource)) : nullptr};
    };
    AdaptiveShadingOutputs adaptive_outputs;
    const auto adaptive_status = owned_view.adaptive_shading.Status();
    if (adaptive_status.raster_ready || adaptive_status.compute_ready)
    {
        AdaptiveShadingInputs adaptive_inputs;
        adaptive_inputs.depth = {depth_version, owned_view.targets.depth.resource.Get()};
        adaptive_inputs.normal = {gbuffer_normal_version, surface_normal_resource};
        adaptive_inputs.base = {gbuffer_base_version, surface_base_resource};
        adaptive_inputs.material = {gbuffer_material_version, surface_material_resource};
        adaptive_inputs.metadata = {gbuffer_metadata_version, owned_view.targets.gbuffer_metadata.resource.Get()};
        adaptive_inputs.motion = {gbuffer_motion_version, owned_view.targets.gbuffer_motion.resource.Get()};
        adaptive_inputs.render_active = owned_view.state.render_active;
        adaptive_inputs.depth_parameters = {ambient_constants.projection._33, ambient_constants.projection._34,
            ambient_constants.projection._43, ambient_constants.projection._44};
        adaptive_inputs.material_policy = impl_->adaptive_material_policies;
        adaptive_inputs.frame_slot = frame_slot;
        adaptive_inputs.completed = graph_completed;
        adaptive_inputs.force_full_rate = !previous_view_valid || new_session;
        adaptive_inputs.owners.push_back(impl_->resident_generation_lease);
        // Set the completion guard before any graph registration can mutate the
        // service. Policies are copied to this completed frame bank immediately.
        pending_effects.adaptive = true;
        const auto registered_adaptive = restored_graph
            ? owned_view.adaptive_shading.BindRetained(impl_->graph, adaptive_inputs,
                pending_graph_layout.adaptive, adaptive_outputs)
            : owned_view.adaptive_shading.Register(impl_->graph, adaptive_inputs, adaptive_outputs,
                &pending_graph_layout.adaptive);
        if (!registered_adaptive) return registered_adaptive;
        // A deferred CSM must have its actual density producer.
        if (!restored_graph && overlap_ao_csm && csm_required)
        {
            if (!adaptive_outputs.compute_ready || !adaptive_outputs.density.version.resource)
                return Result::Failure(ErrorCode::InvalidState, "hs_renderer_d3d12",
                    "AO/CSM overlap requires the current adaptive density producer.");
            impl_->graph.AddOrderingDependency(280, 2);
        }
        // Classify shared guides before independent AO/virtual-shadow readers.
        if (!restored_graph && impl_->enhanced &&
            adaptive_outputs.density.version.resource && virtual_shadow_outputs.resources[0])
            impl_->graph.AddOrderingDependency(280, 149);
    }
    cpu_timings.graph_scene_selection_us = stage_clock.Lap(graph_substage_start);
    AmbientOcclusionOutputs ambient_outputs;
    AmbientOcclusionInputs ambient_inputs{
        {depth_version, owned_view.targets.depth.resource.Get()},
        {gbuffer_normal_version, surface_normal_resource},
        {gbuffer_metadata_version, owned_view.targets.gbuffer_metadata.resource.Get()},
        {gbuffer_motion_version, owned_view.targets.gbuffer_motion.resource.Get()},
        {gbuffer_surface_history_version, owned_view.targets.gbuffer_surface_history.resource.Get()},
        owned_view.state.render_active, frame_slot, owned_view.frame_number,
        graph_completed, !previous_view_valid || new_session};
    ambient_inputs.queue = overlap_ao_csm ? QueueHint::Compute : QueueHint::Direct;
    if (active_features.ao_mode == GraphicsAoMode::GTAO || impl_->config.contact_shadows)
    {
        ambient_inputs.adaptive_density = texture_guide(adaptive_outputs.density.version);
        const auto registered_ambient = restored_graph
            ? owned_view.ambient_occlusion.BindRetained(impl_->graph, ambient_inputs,
                ambient_constants, pending_graph_layout.ambient, ambient_outputs)
            : owned_view.ambient_occlusion.Register(impl_->graph, ambient_inputs,
                ambient_constants, ambient_outputs, &pending_graph_layout.ambient);
        if (!registered_ambient) return registered_ambient;
        pending_effects.ambient = ambient_outputs.ao.resource || ambient_outputs.contact.resource;
        if (overlap_ao_csm && !ambient_outputs.adaptive_density_used)
            return Result::Failure(ErrorCode::InvalidState, "hs_renderer_d3d12",
                "AO/CSM overlap requires the actual adaptive GTAO consumer.");
    }
    constants->lighting_options = {ambient_outputs.ao.resource ? 1.0f : 0.0f,
        ambient_outputs.contact.resource ? 1.0f : 0.0f,
        active_features.gi_mode != GraphicsGiMode::Off ? 1.0f : 0.0f,
        active_features.reflection_mode != GraphicsReflectionMode::Off ? 1.0f : 0.0f};
    auto ambient_descriptor = FrameCpuDescriptor(view_heaps, kViewDescriptorOffset + 3);
    if (ambient_outputs.ao_srv.ptr)
        impl_->device->CopyDescriptorsSimple(1, ambient_descriptor, ambient_outputs.ao_srv,
            D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    ambient_descriptor.ptr += impl_->srv_stride;
    if (ambient_outputs.contact_srv.ptr)
        impl_->device->CopyDescriptorsSimple(1, ambient_descriptor, ambient_outputs.contact_srv,
            D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    cpu_timings.graph_ao_us = stage_clock.Lap(graph_substage_start);
    auto &lighting_layout = pending_graph_layout.lighting;
    auto lighting_pass = FramePass(impl_->graph, restored_graph, lighting_layout.pass_index, 5, kRenderPassNames[5],
        QueueHint::Direct);
    if (!lighting_pass) return Result::Failure(ErrorCode::InvalidState, "hs_renderer_d3d12",
        "Lighting does not match the retained graph plan.");
    if (!restored_graph)
    {
        if (adaptive_outputs.raster_ready)
            lighting_pass->Read(adaptive_outputs.rate.version, Access::ShadingRateSource);
        ReadLighting(*lighting_pass, lighting_reads);
        if (ambient_outputs.ao.resource) lighting_pass->Read(ambient_outputs.ao, Access::ShaderRead);
        if (ambient_outputs.contact.resource) lighting_pass->Read(ambient_outputs.contact, Access::ShaderRead);
        lighting_pass->Read(gbuffer_base_version, Access::ShaderRead);
        if (decal_surface_outputs.active)
            lighting_pass->Read(decal_surface_outputs.emission.version, Access::ShaderRead);
        lighting_pass->Read(gbuffer_normal_version, Access::ShaderRead);
        lighting_pass->Read(gbuffer_metadata_version, Access::ShaderRead);
        lighting_pass->Read(gbuffer_material_version, Access::ShaderRead);
        lighting_pass->Read(depth_version, Access::ShaderRead);
        if (shadow_version.resource) lighting_pass->Read(shadow_version, Access::ShaderRead);
        lighting_pass->Read(impl_->graph.Version(environment_brdf_lut), Access::ShaderRead);
        lighting_pass->Read(material_parameter_version, Access::ShaderRead);
        lighting_pass->Read(contact_map_version, Access::ShaderRead);
        for (std::uint32_t plane = 0; plane < impl_->material_sidecar_layout.plane_count; ++plane)
            lighting_pass->Read(material_sidecar_versions[plane], Access::ShaderRead);
        lighting_layout.outputs = {lighting_pass->Write(hdr_version, Access::RenderTarget),
            subsurface_diffuse_version.resource
                ? lighting_pass->Write(subsurface_diffuse_version, Access::RenderTarget) : subsurface_diffuse_version,
            environment_specular_version.resource
                ? lighting_pass->Write(environment_specular_version, Access::RenderTarget) : environment_specular_version};
    }
    hdr_version = lighting_layout.outputs[0];
    subsurface_diffuse_version = lighting_layout.outputs[1];
    environment_specular_version = lighting_layout.outputs[2];
    const auto raw_hdr_version = hdr_version;
    const DeferredLightingPass deferred_lighting{
        .bindings = view_bindings,
        .targets{hdr_rtv, rtv_at(kLightingAuxRtvOffset), rtv_at(kLightingAuxRtvOffset + 1)},
        .auxiliary{owned_view.targets.subsurface_diffuse.resource.Get(),
            owned_view.targets.environment_specular.resource.Get()},
        .pipelines = impl_->deferred_pipeline,
        .clear_targets = !owned_view.view_targets_initialized,
        .adaptive_shading = owned_view.adaptive_shading,
        .adaptive_outputs = adaptive_outputs,
    };
    lighting_pass->SetExecuteChecked([&](RenderPassContext &context) {
        return RecordDeferredLighting(context, deferred_lighting);
    });
    SubsurfaceConstants diffusion_constants;
    diffusion_constants.inverse_view_projection = camera_relative_inverse_view_projection;
    diffusion_constants.quality_options.x = impl_->QualityProfileFor(impl_->config.material_quality).subsurface_half_samples;
    std::copy(constants->material_parameter_bases.begin(), constants->material_parameter_bases.end(),
              diffusion_constants.material_parameter_bases);
    std::copy(constants->character_material_parameter_bases.begin(), constants->character_material_parameter_bases.end(),
              diffusion_constants.character_material_parameter_bases);
    const SubsurfaceInputs diffusion_inputs{
        {depth_version, owned_view.targets.depth.resource.Get()},
        {gbuffer_normal_version, surface_normal_resource},
        {gbuffer_metadata_version, owned_view.targets.gbuffer_metadata.resource.Get()},
        SubsurfaceGuide{subsurface_diffuse_version, owned_view.targets.subsurface_diffuse.resource.Get()},
        {hdr_version, opaque_hdr_resource}, {material_parameter_version, impl_->material_parameters.resource.Get()},
        owned_view.state.render_active, frame_slot, graph_completed};
    SubsurfaceOutputs diffusion_outputs;
    const auto registered_subsurface = restored_graph
        ? owned_view.subsurface.BindRetained(impl_->graph, diffusion_inputs,
            diffusion_constants, pending_graph_layout.subsurface, diffusion_outputs)
        : owned_view.subsurface.Register(impl_->graph, diffusion_inputs,
            diffusion_constants, diffusion_outputs, &pending_graph_layout.subsurface);
    if (!registered_subsurface) return registered_subsurface;
    pending_effects.diffusion = static_cast<bool>(diffusion_outputs.corrected.resource);
    if (diffusion_outputs.corrected.resource)
    {
        hdr_version = diffusion_outputs.corrected;
        opaque_hdr_resource = diffusion_outputs.corrected_resource;
    }
    D3D12_CPU_DESCRIPTOR_HANDLE opaque_hdr_srv = diffusion_outputs.corrected_srv;
    ScreenReflectionsConstants reflection_constants;
    reflection_constants.inverse_view_projection = camera_relative_inverse_view_projection;
    // Camera-relative reconstruction requires a translation-free view matrix.
    reflection_constants.world_to_view = ambient_constants.world_to_view;
    reflection_constants.projection = ambient_constants.projection;
    reflection_constants.previous_depth_parameters = ambient_constants.previous_depth_parameters;
    reflection_constants.jitter_uv = constants->surface_jitter_uv;
    ScreenReflectionsInputs reflection_inputs;
    reflection_inputs.depth = {depth_version, owned_view.targets.depth.resource.Get()};
    reflection_inputs.base = {gbuffer_base_version, surface_base_resource};
    reflection_inputs.normal = {gbuffer_normal_version, surface_normal_resource};
    reflection_inputs.metadata = {gbuffer_metadata_version, owned_view.targets.gbuffer_metadata.resource.Get()};
    reflection_inputs.material = {gbuffer_material_version, surface_material_resource};
    reflection_inputs.motion = {gbuffer_motion_version, owned_view.targets.gbuffer_motion.resource.Get()};
    reflection_inputs.surface_history = {gbuffer_surface_history_version, owned_view.targets.gbuffer_surface_history.resource.Get()};
    reflection_inputs.opaque_hdr = {hdr_version, opaque_hdr_resource};
    reflection_inputs.environment_specular = {environment_specular_version,owned_view.targets.environment_specular.resource.Get()};
    reflection_inputs.material_parameters = {material_parameter_version, impl_->material_parameters.resource.Get()};
    reflection_inputs.sidecar_plane_count = impl_->material_sidecar_layout.plane_count;
    for (std::uint32_t plane = 0; plane < reflection_inputs.sidecar_plane_count; ++plane)
        reflection_inputs.sidecars[plane] = {material_sidecar_versions[plane], owned_view.targets.material_sidecars[plane].resource.Get()};
    reflection_inputs.frame_constants_address = upload_address;
    reflection_inputs.render_active = owned_view.state.render_active;
    reflection_inputs.frame_slot = frame_slot;
    reflection_inputs.frame_index = owned_view.frame_number;
    reflection_inputs.completed = graph_completed;
    reflection_inputs.reset_history = !previous_view_valid || new_session;
    reflection_inputs.ambient_visibility = {ambient_outputs.ao, ambient_outputs.ao_resource};
    reflection_inputs.ambient_visibility_enabled = static_cast<bool>(ambient_outputs.ao.resource);
    ScreenReflectionsOutputs reflection_outputs;
    const auto registered_reflections = restored_graph
        ? owned_view.screen_reflections.BindRetained(impl_->graph, reflection_inputs,
            reflection_constants, pending_graph_layout.reflections, reflection_outputs)
        : owned_view.screen_reflections.Register(impl_->graph, reflection_inputs,
            reflection_constants, reflection_outputs, &pending_graph_layout.reflections);
    if (!registered_reflections) return registered_reflections;
    pending_effects.reflections = static_cast<bool>(reflection_outputs.composed.resource);
    if (reflection_outputs.composed.resource)
    {
        hdr_version = reflection_outputs.composed;
        opaque_hdr_resource = reflection_outputs.composed_resource;
        opaque_hdr_srv = reflection_outputs.composed_srv;
    }
    VolumetricOutputs volumetric_outputs;
    const auto volumetric_camera = retained_volumetric_camera;
    const auto volumetric_raw_hdr = hdr_version;
    if (impl_->config.volumetric_quality != GraphicsOptionalQuality::Off)
    {
        VolumetricInputs inputs{.depth={depth_version, owned_view.targets.depth.resource.Get()},
            .hdr={hdr_version, opaque_hdr_resource}, .lights=light_outputs,
            .shadows=virtual_shadow_outputs, .local_shadows=local_shadow_outputs};
        inputs.volumes = volumetric_media;
        inputs.probe_ready = local_probe_outputs.enabled && local_probe_outputs.grid_baked;
        inputs.sky_ambient = impl_->lighting_probe.AmbientRadiance();
        inputs.aerial_start_m = std::max(inputs.aerial_start_m, camera_distance);
        if (primary_sun)
        {
            inputs.primary_sun_toward = {-primary_sun->direction.x, -primary_sun->direction.y, -primary_sun->direction.z};
            inputs.has_primary_sun = true;
        }
        if (inputs.probe_ready)
        {
            inputs.probe_sh = {local_probe_outputs.sh, local_probe_outputs.sh_resource};
            inputs.probe_records = {local_probe_outputs.records, local_probe_outputs.record_resource};
        }
        inputs.hero_volumes = projected_volumetric_shape.hero_volumes;
        if (!inputs.hero_volumes.empty())
        {
            const auto blue_noise = imports.Texture(impl_->vfx_stbn_scalar, Access::ShaderRead, "VfxHeroBlueNoise");
            inputs.hero_blue_noise = {impl_->graph.Version(blue_noise), impl_->vfx_stbn_scalar.resource.Get()};
            const auto gradient = imports.Texture(impl_->vfx_gradient, Access::ShaderRead, "VfxHeroGradient");
            inputs.hero_gradient = {impl_->graph.Version(gradient), impl_->vfx_gradient.resource.Get()};
            const auto noise_volume = imports.Texture(impl_->vfx_noise_volume, Access::ShaderRead, "VfxHeroNoiseVolume");
            inputs.hero_noise_volume = {impl_->graph.Version(noise_volume), impl_->vfx_noise_volume.resource.Get()};
        }
        inputs.camera = volumetric_camera;
        inputs.previous_camera = retained_volumetric_previous_camera;
        inputs.render_active = owned_view.state.render_active; inputs.frame_slot = frame_slot; inputs.frame_index = owned_view.frame_number;
        inputs.completed = graph_completed; inputs.reset_history = volumetric_reset_history;
        inputs.revisions = retained_volumetric_revisions;
        if (csm_required)
        {
            inputs.compact_shadow.atlas = {shadow_version, owned_view.shadow_atlas.resource.Get()};
            inputs.compact_shadow.identity = {static_cast<UINT>(primary_sun->stable_id), static_cast<UINT>(primary_sun->stable_id >> 32), primary_sun->generation, 1};
            inputs.compact_shadow.receiver_bias = 0.0f;
            for (std::size_t cascade = 0; cascade < 3; ++cascade)
            {
                DirectX::XMStoreFloat4x4(&inputs.compact_shadow.view_projection[cascade],
                    DirectX::XMMatrixTranspose(DirectX::XMLoadFloat4x4(&constants->shadow_view_projection[cascade])));
                inputs.compact_shadow.atlas_scale_offset[cascade] = constants->shadow_atlas_scale_offset[cascade];
            }
        }
        // Graphics and compute share the volume prefix in this waited frame slot.
        auto volume_base = frame_descriptor_base;
        volume_base.ptr += SIZE_T(kVolumetricDescriptorOffset) * impl_->srv_stride;
        for (const auto &copy : kVolumetricFrameInputCopies)
        {
            auto volume_target = volume_base; volume_target.ptr += SIZE_T(copy.target) * impl_->srv_stride;
            auto source = frame_descriptor_base; source.ptr += SIZE_T(copy.source) * impl_->srv_stride;
            impl_->device->CopyDescriptorsSimple(copy.count, volume_target, source, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
        }
        auto table = texture_table; table.ptr += UINT64(kVolumetricDescriptorOffset) * impl_->srv_stride;
        inputs.bind_shaders = [heap = impl_->srv_heap, table](ID3D12GraphicsCommandList *list) -> Result {
            ID3D12DescriptorHeap *heaps[]{heap.Get()};
            list->SetDescriptorHeaps(1, heaps);
            list->SetComputeRootDescriptorTable(0, table);
            return Result::Success();
        };
        pending_effects.volumetrics = true;
        const auto registered_volumetrics = restored_graph
            ? owned_view.volumetrics.BindRetained(impl_->graph, inputs,
                pending_graph_layout.volumetrics, volumetric_outputs)
            : owned_view.volumetrics.Register(impl_->graph, inputs, volumetric_outputs,
                &pending_graph_layout.volumetrics);
        if (!registered_volumetrics) return registered_volumetrics;
        hdr_version = volumetric_outputs.resolved.version; opaque_hdr_resource = volumetric_outputs.resolved.resource;
        opaque_hdr_srv = volumetric_outputs.resolved.srv;
    }
    // All later raster consumers use t6/space0 from the same immutable post
    // table as the main texture table; patch both aliases before recording.
    if (opaque_hdr_srv.ptr)
    {
        for (const auto offset : {0u, kToneMapInputDescriptorOffset, kFxaaInputDescriptorOffset})
        {
            const auto descriptor = FrameCpuDescriptor(view_heaps, offset + 4);
            impl_->device->CopyDescriptorsSimple(1, descriptor, opaque_hdr_srv,
                D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
        }
    }
    LayeredTranslucencyOutputs hero_outputs;
    LayeredTranslucencyInputs hero_inputs;
    std::vector<LayeredTranslucencySceneRead> hero_scene_reads;
#if defined(HS_DEVELOPMENT_TOOLS)
    struct TranslucencyDiagnosticsBinding { std::size_t bucket{}; bool immutable{}; };
    std::vector<TranslucencyDiagnosticsContributorInput> translucency_diagnostics_contributors;
    std::vector<TranslucencyDiagnosticsBinding> translucency_diagnostics_bindings;
#endif
    if (have_hero_contributors && owned_view.translucency.AllocatedBytes() != 0)
    {
        hero_scene_reads = {
            {geometry_records_version, Access::ShaderRead}, {material_parameter_version, Access::ShaderRead},
            {hero_binding_version, Access::ShaderRead}, {dynamic_instances_version, Access::ShaderRead},
            {dynamic_visible_refs_version, Access::ShaderRead}, {dynamic_draw_args_version, Access::IndirectArgs},
            {static_visible_refs_version, Access::VertexShaderRead}, {static_draw_args_version, Access::IndirectArgs},
            {impl_->graph.Version(environment_brdf_lut), Access::ShaderRead},
            {probe_outputs.radiance, Access::ShaderRead}, {probe_outputs.prefiltered, Access::ShaderRead},
            {probe_outputs.irradiance, Access::ShaderRead}, {light_outputs.lights, Access::ShaderRead},
            {light_outputs.grid, Access::ShaderRead}};
        for (auto *texture : {&impl_->family_diffuse, &impl_->family_normal})
            if (texture->resource)
                hero_scene_reads.push_back({impl_->graph.Version(imports.Texture(
                    *texture, Access::AllShaderRead, "Hero.MaterialTexture")), Access::AllShaderRead});
        if (shadow_version.resource) hero_scene_reads.push_back({shadow_version, Access::ShaderRead});
        if (static_instances_buffer) hero_scene_reads.push_back({static_instances_version, Access::ShaderRead});
        if (static_refs_buffer) hero_scene_reads.push_back({static_refs_version, Access::ShaderRead});
        if (have_skinned_instances) hero_scene_reads.push_back({skin_cache_version, Access::ShaderRead});
        hero_scene_reads.push_back({contact_map_version, Access::ShaderRead});
        if (local_probe_outputs.record_resource)
            for (const auto version : {local_probe_outputs.radiance, local_probe_outputs.prefiltered,
                    local_probe_outputs.sh, local_probe_outputs.records})
                if (version.resource) hero_scene_reads.push_back({version, Access::AllShaderRead});
        if (volumetric_outputs.constant_resource)
            for (const auto version : {volumetric_outputs.constants, volumetric_outputs.filtered_scattering.version,
                    volumetric_outputs.column_depth.version, volumetric_outputs.cumulative_transport.version,
                    volumetric_raw_hdr}) hero_scene_reads.push_back({version, Access::AllShaderRead});
        if (virtual_shadow_outputs.resources[0])
            for (const auto version : {virtual_shadow_outputs.metadata, virtual_shadow_outputs.page_table,
                    virtual_shadow_outputs.static_bank, virtual_shadow_outputs.dynamic_bank, virtual_shadow_outputs.draw_records})
                hero_scene_reads.push_back({version, Access::ShaderRead});
        if (local_shadow_outputs.resources[0])
            for (const auto version : {local_shadow_outputs.metadata, local_shadow_outputs.records,
                    local_shadow_outputs.static_bank, local_shadow_outputs.dynamic_bank, local_shadow_outputs.draw_records})
                hero_scene_reads.push_back({version, Access::ShaderRead});
        if (ambient_outputs.ao.resource) hero_scene_reads.push_back({ambient_outputs.ao, Access::ShaderRead});
        if (ambient_outputs.contact.resource) hero_scene_reads.push_back({ambient_outputs.contact, Access::ShaderRead});
        for (const auto &page : geometry_pages)
            hero_scene_reads.push_back({page.version, Access::VertexShaderRead});
        hero_inputs.opaque_depth = {depth_version, owned_view.targets.depth.resource.Get()};
        hero_inputs.hdr = {hdr_version, opaque_hdr_resource};
        hero_inputs.opaque_readonly_dsv = readonly_dsv;
        hero_inputs.render_active = owned_view.state.render_active;
        hero_inputs.has_water = has_water_contributors;
        hero_inputs.has_slimes = has_slime_contributors;
        hero_inputs.frame_slot = frame_slot;
        hero_inputs.completed = graph_completed;
        hero_inputs.shader_heap = impl_->srv_heap.Get();
        hero_inputs.table_gpu = texture_table;
        hero_inputs.table_gpu.ptr += static_cast<UINT64>(kLayeredTranslucencyDescriptorOffset) * impl_->srv_stride;
        hero_inputs.descriptor_stride = impl_->srv_stride;
        hero_inputs.scene_reads = hero_scene_reads;
        if (separate_previous_instance_scene) hero_inputs.previous_instances = previous_instance_snapshot_version;
        if (have_skinned_instances && previous_skin_frame_valid) hero_inputs.previous_skin = previous_skin_cache_version;
        hero_inputs.draw = [&](ID3D12GraphicsCommandList *list, ID3D12PipelineState *pipeline,
                              LayeredTranslucencyPhase phase, std::uint32_t, D3D12_GPU_DESCRIPTOR_HANDLE table) {
            if (phase == LayeredTranslucencyPhase::MlabResolve)
            {
                BindSurfaceCompute(list, view_bindings);
                list->SetComputeRootDescriptorTable(5, texture_table);
                list->SetComputeRootShaderResourceView(34, dynamic_instance_base);
                list->SetComputeRootShaderResourceView(35, frame.dynamic_visible_refs.resource->GetGPUVirtualAddress());
                list->SetComputeRootDescriptorTable(36, table);
                list->SetPipelineState(pipeline);
                list->Dispatch((hero_active.width + 7u) / 8u, (hero_active.height + 7u) / 8u, 1u);
                return;
            }
            BindGraphics(list, view_bindings);
            bind_scene_roots(list);
            list->SetGraphicsRootDescriptorTable(36, table);
            list->SetGraphicsRoot32BitConstant(6, kDefaultSceneDrawMaterial | 1u, 1);
            draw_translucency_geometry(list, pipeline, true, phase == LayeredTranslucencyPhase::Water);
        };
#if defined(HS_DEVELOPMENT_TOOLS)
        if (capture_translucency_diagnostics)
        {
            static_assert(kGeometryArgumentStride == 24);
            if (impl_->rendered_submission_count == UINT64_MAX)
                return Result::Failure(ErrorCode::InvalidState, "hs_renderer_d3d12", "Hero work submission identity is exhausted.");
            translucency_diagnostics_contributors.reserve(TranslucencyDiagnosticsRetainedLayout::kMaxContributors);
            translucency_diagnostics_bindings.reserve(TranslucencyDiagnosticsRetainedLayout::kMaxContributors);
            const auto append_work = [&](std::size_t bucket, bool immutable, std::uint32_t candidates, std::string label) {
                const auto &page = *bucket_pages[bucket];
                TranslucencyDiagnosticsContributorInput contributor;
                contributor.source.asset_id = page.source_asset.value;
                contributor.source.product = page.source_product;
                contributor.source.label = std::move(label);
                contributor.source.lod = page.metadata.lod;
                contributor.source.material = UINT32_MAX;
                if (!page.submeshes.empty())
                {
                    const auto material = page.submeshes.front().material_index;
                    if (std::ranges::all_of(page.submeshes, [&](const auto &part) { return part.material_index == material; }))
                        contributor.source.material = material;
                }
                contributor.source.candidate_instances = candidates;
                contributor.source.geometry_indices = page.index_count;
                if (!immutable && bucket >= kEnvironmentVisibilityBucketCount)
                {
                    if (impl_->monster_basecolor.resource)
                    {
                        const auto desc = impl_->monster_basecolor.resource->GetDesc();
                        contributor.source.color_format = desc.Format;
                        contributor.source.color_mips = desc.MipLevels;
                    }
                    if (impl_->monster_ram.resource)
                    {
                        const auto desc = impl_->monster_ram.resource->GetDesc();
                        contributor.source.data_format = desc.Format;
                        contributor.source.data_mips = desc.MipLevels;
                    }
                }
                contributor.arguments = immutable ? static_draw_args_version : dynamic_draw_args_version;
                contributor.argument_resource = immutable ? frame.static_draw_args.resource.Get() : frame.dynamic_draw_args.resource.Get();
                contributor.argument_offset = bucket * kGeometryArgumentStride;
                translucency_diagnostics_contributors.push_back(std::move(contributor));
                translucency_diagnostics_bindings.push_back({bucket, immutable});
            };
            for (const auto &draw : translucency_draws)
                append_work(draw.bucket, draw.immutable, static_cast<std::uint32_t>(draw.count),
                    std::string(draw.immutable ? "static:" : "dynamic:") + bucket_pages[draw.bucket]->source_product);
            hero_inputs.work_contributors = translucency_diagnostics_contributors;
            hero_inputs.submitted_frame = impl_->rendered_submission_count + 1;
            hero_inputs.tick = snapshot.header.tick;
            hero_inputs.view_id = view_input.id.value;
            hero_inputs.direct_queue = impl_->graph_queue_executor.NativeQueue(QueueHint::Direct);
            hero_inputs.direct_timestamp_frequency = impl_->graph_queue_executor.TimestampFrequency(QueueHint::Direct);
            hero_inputs.work_draw = [&, bindings=translucency_diagnostics_bindings](ID3D12GraphicsCommandList *list,
                ID3D12PipelineState *pipeline, LayeredTranslucencyPhase phase, std::uint32_t,
                D3D12_GPU_DESCRIPTOR_HANDLE table, std::uint32_t contributor, std::uint64_t diagnostic_uav) -> TranslucencyDiagnosticsDrawCalls {
                const auto binding = bindings.at(contributor);
                if (IsWaterBucket(binding.bucket) != (phase == LayeredTranslucencyPhase::Water)) return {};
                BindGraphics(list, view_bindings);
                bind_scene_roots(list);
                list->SetGraphicsRootUnorderedAccessView(4, diagnostic_uav);
                list->SetGraphicsRootDescriptorTable(36, table);
                list->SetGraphicsRoot32BitConstant(6, kDefaultSceneDrawMaterial | 1u, 1);
                list->SetGraphicsRootShaderResourceView(34, binding.immutable
                    ? impl_->static_gpu_scene->instances.resource->GetGPUVirtualAddress() : dynamic_instance_base);
                list->SetGraphicsRootShaderResourceView(35, binding.immutable
                    ? frame.static_visible_refs.resource->GetGPUVirtualAddress() : frame.dynamic_visible_refs.resource->GetGPUVirtualAddress());
                const auto pass = binding.immutable ? static_geometry_passes[binding.bucket][0] : dynamic_geometry_passes[binding.bucket][0];
                if ((frame.geometry_draw_records_cpu.at(pass >> 2).flags & render_data::kGeometryMeshEligible) != 0)
                    throw std::runtime_error("Hero work capture requires the 24-byte indexed geometry command path.");
                auto *arguments = binding.immutable ? frame.static_draw_args.resource.Get() : frame.dynamic_draw_args.resource.Get();
                if (auto drawn = impl_->DrawGeometry(list, frame_slot, pipeline, *bucket_pages[binding.bucket],
                        pass, arguments, binding.bucket * kGeometryArgumentStride); !drawn)
                    throw std::runtime_error(std::string(drawn.Message()));
                return {1, 0, 0};
            };
        }
#endif
        const auto registered_hero = restored_graph
            ? owned_view.translucency.BindRetainedLayers(impl_->graph, hero_inputs,
                pending_graph_layout.hero, hero_outputs)
            : owned_view.translucency.RegisterLayers(impl_->graph, hero_inputs, hero_outputs,
                pending_graph_layout.hero);
        if (!registered_hero) return registered_hero;
        pending_effects.transparency = static_cast<bool>(hero_outputs.depth.resource);
        if (pending_effects.transparency) constants->lod_clock.w |= HS_FRAME_TRANSLUCENCY_GUIDES;
        if (hero_outputs.water_hdr.resource) constants->lod_clock.w |= HS_FRAME_WATER_BACKGROUND;
    }
    cpu_timings.graph_hero_us = stage_clock.Lap(graph_substage_start);
    if (has_distortion)
    {
        constants->lod_clock.w |= HS_FRAME_VFX_DISTORTION;
        auto &distortion_layout = pending_graph_layout.distortion_pass;
        auto distortion_pass = FramePass(impl_->graph, restored_graph, distortion_layout.pass_index, 6,
            kRenderPassNames[6], QueueHint::Direct);
        if (!distortion_pass)
            return Result::Failure(ErrorCode::InvalidState, "hs_renderer_d3d12",
                "Distortion pass does not match the retained graph plan.");
        if (!restored_graph)
        {
            distortion_pass->Read(gbuffer_metadata_version, Access::ShaderRead);
            distortion_pass->Read(gbuffer_normal_version, Access::ShaderRead);
            distortion_pass->Read(depth_version, Access::ShaderRead);
            distortion_layout.output = distortion_pass->Write(distortion_vectors_version, Access::RenderTarget);
        }
        distortion_vectors_version = distortion_layout.output;
        distortion_pass->SetExecute([&](RenderPassContext &context) {
            auto *list = static_cast<ID3D12GraphicsCommandList *>(context.NativeCommandList());
            BindGraphics(list, view_bindings);
            constexpr float clear[] = {0,0,0,0};
            list->ClearRenderTargetView(distortion_rtv,clear,0,nullptr);
            list->OMSetRenderTargets(1,&distortion_rtv,FALSE,nullptr);
            list->SetPipelineState(impl_->vfx_distortion_pipeline.Get());
            list->SetGraphicsRootDescriptorTable(5,texture_table);
            list->SetGraphicsRootShaderResourceView(27,upload_address+frame_upload.distortion_data_offset);
            list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            list->DrawInstanced(6,distortion_count,0,0);
        });
    }

    const auto vfx_gradient_version = impl_->graph.Version(imports.Texture(
        impl_->vfx_gradient, Access::AllShaderRead, "VfxGradient"));
    auto &transparent_layout = pending_graph_layout.transparent_pass;
    auto transparent_pass = FramePass(impl_->graph, restored_graph, transparent_layout.pass_index, 7,
        kRenderPassNames[7], QueueHint::Direct);
    if (!transparent_pass)
        return Result::Failure(ErrorCode::InvalidState, "hs_renderer_d3d12",
            "Transparent pass does not match the retained graph plan.");
    if (!restored_graph)
    {
        ReadLighting(*transparent_pass, lighting_reads);
        ReadVolumetrics(*transparent_pass, volumetric_outputs, volumetric_raw_hdr);
        // Retained GPU particles can sample the gradient even without new spawns.
        // Root 13 has ALL visibility, so declare every shader stage's read access.
        transparent_pass->Read(vfx_gradient_version, Access::AllShaderRead);
        transparent_pass->Read(geometry_records_version, Access::ShaderRead);
        transparent_pass->Read(material_parameter_version, Access::ShaderRead);
        transparent_pass->Read(hero_binding_version, Access::ShaderRead);
        transparent_pass->Read(hdr_version, Access::ShaderRead);
        DeclareGeometryPageReads(*transparent_pass, geometry_pages);
        transparent_pass->Read(dynamic_instances_version, Access::ShaderRead);
        if (separate_previous_instance_scene)
            transparent_pass->Read(previous_instance_snapshot_version, Access::VertexShaderRead);
        transparent_pass->Read(dynamic_visible_refs_version, Access::ShaderRead);
        transparent_pass->Read(dynamic_draw_args_version, Access::IndirectArgs);
        if (static_instances_buffer) transparent_pass->Read(static_instances_version, Access::ShaderRead);
        if (static_refs_buffer) transparent_pass->Read(static_refs_version, Access::ShaderRead);
        transparent_pass->Read(static_visible_refs_version, Access::ShaderRead);
        transparent_pass->Read(static_draw_args_version, Access::IndirectArgs);
        if (have_skinned_instances)
            transparent_pass->Read(skin_cache_version, Access::ShaderRead);
        transparent_pass->Read(contact_map_version, Access::ShaderRead);
        if (have_skinned_instances && previous_skin_frame_valid)
            transparent_pass->Read(previous_skin_cache_version, Access::ShaderRead);
        transparent_pass->Read(depth_version, Access::DepthShaderRead);
        if (shadow_version.resource) transparent_pass->Read(shadow_version, Access::ShaderRead);
        transparent_pass->Read(particles_version, Access::ShaderRead);
        transparent_pass->Read(particle_alive_output_version, Access::ShaderRead);
        transparent_pass->Read(indirect_arguments_version, Access::IndirectArgs);
        transparent_pass->Read(ribbon_history_version, Access::ShaderRead);
        transparent_pass->Read(ribbon_previous_version, Access::ShaderRead);
        transparent_pass->Read(ribbon_arguments_version, Access::IndirectArgs);
        transparent_pass->Read(gbuffer_metadata_version, Access::ShaderRead);
        transparent_pass->Read(gbuffer_normal_version, Access::ShaderRead);
        if (terrain_section_version.resource)
            transparent_pass->Read(terrain_section_version, Access::AllShaderRead);
        transparent_layout.first = transparent_pass->Write(oit_accumulation_version, Access::RenderTarget);
        transparent_layout.second = transparent_pass->Write(oit_revealage_version, Access::RenderTarget);
    }
    oit_accumulation_version = transparent_layout.first;
    oit_revealage_version = transparent_layout.second;
    transparent_pass->SetExecute([&](RenderPassContext &context) {
        auto *list = static_cast<ID3D12GraphicsCommandList *>(context.NativeCommandList());
        BindGraphics(list, view_bindings);
        constexpr float clear_accumulation[] = {0, 0, 0, 0};
        constexpr float clear_revealage[] = {1, 0, 0, 0};
        list->ClearRenderTargetView(
            oit_accumulation_rtv, clear_accumulation, 0, nullptr);
        list->ClearRenderTargetView(
            oit_revealage_rtv, clear_revealage, 0, nullptr);
        const D3D12_CPU_DESCRIPTOR_HANDLE targets[] = {
            oit_accumulation_rtv, oit_revealage_rtv};
        list->OMSetRenderTargets(2, targets, FALSE, &readonly_dsv);
        list->SetPipelineState(impl_->particle_pipeline.Get());
        list->SetGraphicsRootShaderResourceView(16, impl_->vfx_mesh_atlas.resource->GetGPUVirtualAddress());
        list->SetGraphicsRootShaderResourceView(
            2, impl_->particles.resource->GetGPUVirtualAddress());
        list->SetGraphicsRootShaderResourceView(
            12,
            impl_->particle_alive[particle_output_index].resource->GetGPUVirtualAddress());
        list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        // Reuse the existing root-constant + draw signature for all exact-size bins.
        // Bin 0 holds every quad renderer; bins 1.. are renderer-3 meshes with their own PS.
        list->ExecuteIndirect(impl_->ribbon_draw_signature.Get(), 1,
            impl_->indirect_arguments.resource.Get(), 0, nullptr, 0);
        list->SetPipelineState(impl_->particle_mesh_pipeline.Get());
        list->ExecuteIndirect(impl_->ribbon_draw_signature.Get(), kParticleDrawBinCount - 1u,
            impl_->indirect_arguments.resource.Get(), kRibbonArgumentStride, nullptr, 0);
        list->SetGraphicsRoot32BitConstant(6, 0, 0);
        if (typed_vfx.ground_ring_count != 0)
        {
            list->SetPipelineState(impl_->ground_ring_pipeline.Get());
            list->SetGraphicsRootShaderResourceView(
                11, upload_address +
                        frame_upload.ground_ring_data_offset);
            if (typed_vfx.ground_quad_count != 0u) list->DrawInstanced(8u * 8u * 6u, typed_vfx.ground_quad_count, 0, 0);
            if (typed_vfx.ground_quad_count != typed_vfx.ground_ring_count)
            {
                list->SetGraphicsRootShaderResourceView(11,
                    upload_address + frame_upload.ground_ring_data_offset +
                    typed_vfx.ground_quad_count * sizeof(GpuParticleSpawnCommand));
                list->DrawInstanced(32u * 2u * 6u, typed_vfx.ground_ring_count - typed_vfx.ground_quad_count, 0, 0);
            }
        }

        if (typed_vfx.owner_mesh_count != 0)
        {
            list->SetPipelineState(impl_->owner_mesh_pipeline.Get());
            list->SetGraphicsRootShaderResourceView(
                11, upload_address + frame_upload.owner_mesh_data_offset);
            for (std::size_t first = 0; first < typed_vfx.owner_mesh_count;)
            {
                const auto run = renderer_detail::NextVfxOwnedMeshDrawRun(
                    typed_mesh_spawns.first(typed_vfx.owner_mesh_count), impl_->config.vfx_mesh_recipes,
                    impl_->vfx_mesh_vertex_counts, first);
                list->SetGraphicsRoot32BitConstant(6, static_cast<UINT>(run.first), 0);
                list->DrawInstanced(run.vertex_count, static_cast<UINT>(run.count), 0, 0);
                first += run.count;
            }
            list->SetGraphicsRoot32BitConstant(6, 0, 0);
        }

        if (flash_count > flash_add_count)
        {
            list->SetPipelineState(impl_->vfx_sprite_oit_pipeline.Get());
            list->SetGraphicsRootShaderResourceView(11,
                upload_address + frame_upload.flash_data_offset + flash_add_count * sizeof(GpuParticleSpawnCommand));
            list->DrawInstanced(6, flash_count - flash_add_count, 0, 0);
        }
        DrawRibbons(list, ribbon_draws, true);
        // Family bodies and gel projectiles use the weighted OIT mesh pipeline.
        list->SetPipelineState(impl_->slime_pipeline.Get());
        list->SetGraphicsRoot32BitConstant(
            6, kDefaultSceneDrawMaterial | 1u, 1);
        BindSceneDeformationRoots(list, view_bindings, true, true);
        if (owned_view.translucency.AllocatedBytes() == 0)
            draw_translucency_geometry(list, impl_->hero_translucent_pipeline.Get(), false, false);
        if (projectile_range.second != 0)
        {
            list->SetGraphicsRootShaderResourceView(34, dynamic_instance_base);
            list->SetGraphicsRootShaderResourceView(
                35, upload_address +
                        frame_upload.dynamic_ref_data_offset);
            if (auto result = impl_->DrawGeometry(list, frame_slot,
                    impl_->slime_pipeline.Get(), impl_->gel_projectile_geometry,
                    projectile_geometry_pass); !result)
                throw std::runtime_error(std::string(result.Message()));
        }
        if (!fresnel_draws.empty())
        {
            list->SetPipelineState(impl_->fresnel_shell_pipeline.Get());
            list->SetGraphicsRootDescriptorTable(5, texture_table);
            list->SetGraphicsRootShaderResourceView(
                34, dynamic_instance_base);
            list->SetGraphicsRootShaderResourceView(
                35, upload_address +
                        frame_upload.dynamic_ref_data_offset);
            for (const auto &draw : fresnel_draws)
            {
                list->SetGraphicsRootShaderResourceView(
                    31, upload_address + frame_upload.fresnel_data_offset +
                            draw.command_index * sizeof(GpuFresnelShell));
                const GeometryPageGpu &page = draw.archer ? impl_->archer_geometry
                    : draw.lod == 0 ? static_cast<const GeometryPageGpu &>(impl_->monster_assets[draw.asset_index])
                    : impl_->monster_reduced_geometry[draw.asset_index][draw.lod - 1u];
                if (auto result = impl_->DrawGeometry(list, frame_slot,
                        impl_->fresnel_shell_pipeline.Get(), page, draw.geometry_pass); !result)
                    throw std::runtime_error(std::string(result.Message()));
            }
        }
    });

    cpu_timings.graph_opaque_us = stage_clock.Lap(graph_substage_start);
    auto &composite_layout = pending_graph_layout.composite_pass;
    auto composite_pass = FramePass(impl_->graph, restored_graph, composite_layout.pass_index, 8,
        kRenderPassNames[8], QueueHint::Direct);
    if (!composite_pass)
        return Result::Failure(ErrorCode::InvalidState, "hs_renderer_d3d12",
            "Composite pass does not match the retained graph plan.");
    if (!restored_graph)
    {
        ReadLighting(*composite_pass, lighting_reads);
        ReadVolumetrics(*composite_pass, volumetric_outputs, volumetric_raw_hdr);
        if (composite_gradient_read)
            composite_pass->Read(vfx_gradient_version, Access::AllShaderRead);
        composite_pass->Read(hdr_version, Access::ShaderRead);
        if (hero_outputs.water_hdr.resource)
            composite_pass->Read(hero_outputs.water_hdr, Access::ShaderRead);
        if (has_distortion)
            composite_pass->Read(distortion_vectors_version, Access::ShaderRead);
        composite_pass->Read(oit_accumulation_version, Access::ShaderRead);
        composite_pass->Read(oit_revealage_version, Access::ShaderRead);
        composite_pass->Read(gbuffer_metadata_version, Access::ShaderRead);
        composite_pass->Read(gbuffer_normal_version, Access::ShaderRead);
        composite_pass->Read(ribbon_history_version, Access::ShaderRead);
        composite_pass->Read(ribbon_previous_version, Access::ShaderRead);
        composite_pass->Read(ribbon_arguments_version, Access::IndirectArgs);
        composite_pass->Read(depth_version, Access::DepthShaderRead);
        if (terrain_section_version.resource)
            composite_pass->Read(terrain_section_version, Access::AllShaderRead);
        composite_layout.output = composite_pass->Write(composite_hdr_version, Access::RenderTarget);
    }
    composite_hdr_version = composite_layout.output;
    composite_pass->SetExecute([&](RenderPassContext &context) {
        auto *list = static_cast<ID3D12GraphicsCommandList *>(context.NativeCommandList());
        BindGraphics(list, view_bindings);
        if (!owned_view.view_targets_initialized)
        {
            constexpr float clear[] = {0, 0, 0, 0};
            list->ClearRenderTargetView(composite_hdr_rtv, clear, 0, nullptr);
        }
        DrawFullscreen(list, impl_->composite_pipeline.Get(), composite_hdr_rtv, texture_table);
        if (flash_add_count != 0)
        {
            list->SetPipelineState(impl_->vfx_flash_pipeline.Get());
            list->SetGraphicsRootShaderResourceView(
                11, upload_address + frame_upload.flash_data_offset);
            list->DrawInstanced(6, flash_add_count, 0, 0);
        }
        if (typed_vfx.ground_add_count != 0)
        {
            list->OMSetRenderTargets(1, &composite_hdr_rtv, FALSE, &readonly_dsv);
            list->SetPipelineState(impl_->ground_add_pipeline.Get());
            list->SetGraphicsRootShaderResourceView(
                11, upload_address + frame_upload.ground_ring_data_offset +
                        (typed_ground_spawns.size() - typed_vfx.ground_add_count) *
                            sizeof(GpuParticleSpawnCommand));
            list->DrawInstanced(8u * 8u * 6u, typed_vfx.ground_add_count, 0, 0);
        }
        list->OMSetRenderTargets(1, &composite_hdr_rtv, FALSE, &readonly_dsv);
        DrawRibbons(list, ribbon_draws, false);
    });
    const auto raw_composite_version = composite_hdr_version;
    if (pending_effects.transparency && has_slime_contributors)
    {
        const LayeredTranslucencyGuide background{composite_hdr_version, composite_hdr_resource};
        const auto registered_composition = restored_graph
            ? owned_view.translucency.BindRetainedComposition(impl_->graph, background,
                pending_graph_layout.hero, hero_outputs)
            : owned_view.translucency.RegisterComposition(impl_->graph, background,
                hero_outputs, pending_graph_layout.hero);
        if (!registered_composition) return registered_composition;
    }
    if (hero_outputs.corrected.resource)
    {
        composite_hdr_version = hero_outputs.corrected;
        composite_hdr_resource = hero_outputs.corrected_resource;
        const auto descriptor = FrameCpuDescriptor(view_heaps, kViewDescriptorOffset);
        impl_->device->CopyDescriptorsSimple(1, descriptor, hero_outputs.corrected_srv,
            D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    }
    ScreenOverlayOutputs screen_overlay_outputs;
    ResourceVersion screen_overlay_gradient;
    if (!typed_screen.empty() && screen_intensity > 0)
    {
        const auto gradient = imports.Texture(impl_->vfx_gradient, Access::ShaderRead, "VfxScreenGradient");
        screen_overlay_gradient = impl_->graph.Version(gradient);
        ScreenOverlayInputs overlay_inputs;
        overlay_inputs.commands = typed_screen;
        overlay_inputs.gradient = screen_overlay_gradient;
        overlay_inputs.gradient_resource = impl_->vfx_gradient.resource.Get();
        overlay_inputs.render_active = owned_view.state.render_active;
        overlay_inputs.output_active = {owned_view.width, owned_view.height};
        const auto inverse_view = DirectX::XMLoadFloat4x4(&owned_view.sdk_camera.inverse_view);
        DirectX::XMStoreFloat3(&overlay_inputs.camera_right, inverse_view.r[0]);
        DirectX::XMStoreFloat3(&overlay_inputs.camera_up, inverse_view.r[1]);
        overlay_inputs.intensity = screen_intensity;
        overlay_inputs.frame_slot = frame_slot;
        overlay_inputs.completed = graph_completed;
        const auto registered_overlay = restored_graph
            ? owned_view.screen_overlay.BindRetained(impl_->graph, overlay_inputs,
                pending_graph_layout.screen_overlay, screen_overlay_outputs)
            : owned_view.screen_overlay.RegisterMask(impl_->graph, overlay_inputs,
                screen_overlay_outputs, &pending_graph_layout.screen_overlay);
        if (!registered_overlay) return registered_overlay;
        pending_effects.screen_overlay = screen_overlay_outputs.active;
    }
    if (screen_overlay_outputs.active)
    {
        constants->lod_clock.w |= HS_FRAME_VFX_REACTIVE;
        impl_->device->CopyDescriptorsSimple(1, FrameCpuDescriptor(view_heaps, kVfxScreenReadDescriptorOffset),
            screen_overlay_outputs.reactive_srv, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    }
    else
        WriteTextureDescriptor(view_heaps, kVfxScreenReadDescriptorOffset, nullptr, DXGI_FORMAT_R8_UNORM);
    ReconstructionGuidesOutputs reconstruction_outputs;
    const auto reconstruction_guide = [&](ResourceVersion version) {
        return ReconstructionGuideResource{version, version.resource
            ? static_cast<ID3D12Resource *>(impl_->graph.Resolve(version.resource)) : nullptr};
    };
    if (use_sr_reconstruction)
    {
        ReconstructionGuidesConstants guides_constants;
        guides_constants.inverse_unjittered_view_projection = constants->inverse_unjittered_view_projection;
        guides_constants.previous_unjittered_view_projection = constants->previous_unjittered_view_projection;
        guides_constants.camera_origin = {current_temporal_eye.x, current_temporal_eye.y,
            current_temporal_eye.z, 0};
        guides_constants.jitter_uv = constants->surface_jitter_uv;
        guides_constants.frame_info.x = owned_view.temporal_history_valid ? 1u : 0u;
        ReconstructionGuidesInputs guides_inputs;
        guides_inputs.depth = reconstruction_guide(depth_version);
        guides_inputs.motion = reconstruction_guide(gbuffer_motion_version);
        guides_inputs.metadata = reconstruction_guide(gbuffer_metadata_version);
        guides_inputs.surface_history = reconstruction_guide(gbuffer_surface_history_version);
        guides_inputs.composite_hdr = reconstruction_guide(composite_hdr_version);
        guides_inputs.opaque_hdr = reconstruction_guide(hdr_version);
        guides_inputs.exposure = reconstruction_guide(exposure_read_version);
        guides_inputs.transparency_revealage = reconstruction_guide(oit_revealage_version);
        guides_inputs.render_active = owned_view.state.render_active; guides_inputs.frame_slot = frame_slot;
        guides_inputs.completed = graph_completed; guides_inputs.reset_history = !owned_view.temporal_history_valid || new_session;
        if (pending_effects.transparency)
        {
            guides_inputs.transparent_depth = reconstruction_guide(hero_outputs.depth);
            guides_inputs.transparent_motion = reconstruction_guide(hero_outputs.motion);
            guides_inputs.transparent_history = reconstruction_guide(hero_outputs.history);
            guides_inputs.transparent_classification = reconstruction_guide(hero_outputs.classification);
            guides_inputs.transparent_metadata = reconstruction_guide(hero_outputs.metadata);
            guides_inputs.transparent_transport = reconstruction_guide(hero_outputs.transport);
        }
        guides_inputs.transparent_guides_enabled = pending_effects.transparency;
        guides_inputs.screen_overlay_alpha = reconstruction_guide(screen_overlay_outputs.reactive);
        SdkReconstructionFrame sdk_frame;
        sdk_frame.identity = owned_view.sdk_frame_identity; sdk_frame.camera = owned_view.sdk_camera;
        const auto execute_reconstruction = [provider = owned_view.reconstruction_provider.get()](
                ID3D12GraphicsCommandList *commands, const SdkReconstructionFrame &frame) {
            return provider->Execute(commands, frame);
        };
        const bool external_reconstruction = owned_view.reconstruction_provider->UsesExternalQueue();
        const auto external_callback = [provider = owned_view.reconstruction_provider.get(), restored_graph](
                PassBuilder &pass, const SdkReconstructionFrame &packet, std::uint32_t slot,
                std::span<const ExternalResourceAccess> boundaries,
                std::vector<std::shared_ptr<const void>> owners) {
            return restored_graph
                ? provider->BindExternal(pass, packet, slot, boundaries, std::move(owners))
                : provider->RegisterExternal(pass, packet, slot, boundaries, std::move(owners));
        };
        const auto registered_reconstruction = restored_graph
            ? owned_view.reconstruction_guides.BindRetained(impl_->graph, guides_inputs,
                guides_constants, sdk_frame, execute_reconstruction,
                owned_view.reconstruction_plan.effective_provider.value, reconstruction_outputs,
                pending_graph_layout.reconstruction_guides,
                external_reconstruction
                    ? ReconstructionGuidesSystem::RegisterExternalReconstruction{external_callback}
                    : ReconstructionGuidesSystem::RegisterExternalReconstruction{})
            : owned_view.reconstruction_guides.Register(impl_->graph, guides_inputs,
                guides_constants, sdk_frame, execute_reconstruction,
                owned_view.reconstruction_plan.effective_provider.value, reconstruction_outputs,
                external_reconstruction
                    ? ReconstructionGuidesSystem::RegisterExternalReconstruction{external_callback}
                    : ReconstructionGuidesSystem::RegisterExternalReconstruction{},
                &pending_graph_layout.reconstruction_guides);
        if (!registered_reconstruction) return registered_reconstruction;
        pending_effects.reconstruction = true;
    }
    if (use_native_reconstruction)
    {
        const auto output_descriptor = FrameCpuDescriptor(view_heaps, kTemporalTextureDescriptorOffset + 1);
        impl_->device->CopyDescriptorsSimple(1, output_descriptor, reconstruction_outputs.pre_exposed_srv,
            D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
        if (!impl_->config.bloom)
            tone_map_input = WriteAlternateTextureTable(view_heaps, kToneMapInputDescriptorOffset,
                reconstruction_outputs.pre_exposed_resource);
    }
    const auto tone_map_output_rtv = fxaa_identity
        ? display_linear_rtv : post_a_rtv;
    auto output_bindings = view_bindings;
    output_bindings.viewport = output_viewport;
    output_bindings.scissor = output_scissor;
    PostPassCallbacks post_callbacks;
    post_callbacks[0] = [&](RenderPassContext &context) {
        auto *list = static_cast<ID3D12GraphicsCommandList *>(context.NativeCommandList());
        BindGraphics(list, output_bindings);
        if (!owned_view.view_targets_initialized)
        {
            constexpr float clear[] = {0, 0, 0, 0};
            list->ClearRenderTargetView(temporal_write_rtv, clear, 0, nullptr);
        }
        DrawFullscreen(list, impl_->temporal_pipeline.Get(), temporal_write_rtv, texture_table);
    };
    post_callbacks[1] = [&](RenderPassContext &context) {
        DrawBloomStep(static_cast<ID3D12GraphicsCommandList *>(context.NativeCommandList()), view_bindings,
            impl_->bloom_extract_pipeline.Get(), bloom_half_rtv, half_width, half_height);
    };
    post_callbacks[2] = [&](RenderPassContext &context) {
        DrawBloomStep(static_cast<ID3D12GraphicsCommandList *>(context.NativeCommandList()), view_bindings,
            impl_->bloom_downsample_pipeline.Get(), bloom_quarter_rtv, quarter_width, quarter_height);
    };
    post_callbacks[3] = [&](RenderPassContext &context) {
        DrawBloomStep(static_cast<ID3D12GraphicsCommandList *>(context.NativeCommandList()), view_bindings,
            impl_->bloom_upsample_pipeline.Get(), bloom_half_combined_rtv, half_width, half_height);
    };
    post_callbacks[4] = [&](RenderPassContext &context) {
        auto *list = static_cast<ID3D12GraphicsCommandList *>(context.NativeCommandList());
        BindGraphics(list, output_bindings);
        if (!owned_view.view_targets_initialized)
        {
            constexpr float clear[] = {0, 0, 0, 0};
            list->ClearRenderTargetView(post_b_rtv, clear, 0, nullptr);
        }
        DrawFullscreen(list, impl_->bloom_pipeline.Get(), post_b_rtv, texture_table);
    };
    post_callbacks[5] = [&](RenderPassContext &context) {
        auto *list = static_cast<ID3D12GraphicsCommandList *>(context.NativeCommandList());
        BindGraphics(list, output_bindings);
        if (!owned_view.view_targets_initialized)
        {
            constexpr float clear[]{0, 0, 0, 0};
            list->ClearRenderTargetView(tone_map_output_rtv, clear, 0, nullptr);
            if (fxaa_identity)
                list->ClearRenderTargetView(post_a_rtv, clear, 0, nullptr);
        }
        DrawFullscreen(list, impl_->tone_map_pipeline.Get(), tone_map_output_rtv,
                                   impl_->config.bloom && !impl_->config.color_grading ? texture_table : tone_map_input);
    };
    post_callbacks[7] = [&](RenderPassContext &context) {
        auto *list = static_cast<ID3D12GraphicsCommandList *>(context.NativeCommandList());
        BindGraphics(list, output_bindings);
        if (!fxaa_identity)
        {
            if (!owned_view.view_targets_initialized)
            {
                constexpr float clear[]{0, 0, 0, 0};
                list->ClearRenderTargetView(display_linear_rtv, clear, 0, nullptr);
            }
            DrawFullscreen(list, impl_->fxaa_pipeline.Get(), display_linear_rtv,
                                       fxaa_input);
        }
        if (screen_overlay_outputs.active)
            owned_view.screen_overlay.Draw(list, frame_slot, display_linear_rtv);
    };
    post_callbacks[8] = [&](RenderPassContext &context) {
        if (impl_->sdk_presentation.IsEnabled()) return;
        auto *list = static_cast<ID3D12GraphicsCommandList *>(context.NativeCommandList());
        BindGraphics(list, output_bindings);
        DrawFullscreen(list, impl_->ui_pipeline.Get(), rtv, texture_table);
    };

    PostSubgraphInputs post_inputs{
        impl_->config.bloom, hdr_version, composite_hdr_version,
        depth_version, gbuffer_normal_version, gbuffer_metadata_version,
        gbuffer_motion_version, gbuffer_surface_history_version, temporal_read_version, ui_version,
        exposure_read_version,
        reconstruction_outputs.pre_exposed,
        {hero_outputs.depth, hero_outputs.motion, hero_outputs.history,
         hero_outputs.classification, hero_outputs.metadata, oit_revealage_version, hero_outputs.transport}};
    post_inputs.fxaa_identity = fxaa_identity;
    post_inputs.initialize_post_targets = !owned_view.view_targets_initialized;
#if defined(HS_DEVELOPMENT_TOOLS)
    if (imgui_draw_data && !impl_->sdk_presentation.IsEnabled())
    {
        const auto record_devtools_ui = [&](RenderPassContext &context) {
            auto *list = static_cast<ID3D12GraphicsCommandList *>(context.NativeCommandList());
            constexpr float clear[]{0, 0, 0, 0};
            list->ClearRenderTargetView(post_a_rtv, clear, 0, nullptr);
            list->OMSetRenderTargets(1, &post_a_rtv, FALSE, nullptr);
            ID3D12DescriptorHeap *heaps[]{impl_->imgui_heap.Get()};
            list->SetDescriptorHeaps(1, heaps);
            ImGui_ImplDX12_RenderDrawData(imgui_draw_data, list);
        };
        post_inputs.devtools_ui = [&, record_devtools_ui](RenderGraphBuilder &graph, ResourceVersion previous, ResourceVersion &encoded) {
            pending_graph_layout.devtools_ui.pass_index = graph.PassCount();
            auto pass = graph.AddPass(904, "DevTools UI", QueueHint::Direct);
            encoded = pass.Write(previous, Access::RenderTarget);
            pending_graph_layout.devtools_ui.output = encoded;
            pass.SetExecute(record_devtools_ui);
            return Result::Success();
        };
        if (restored_graph)
        {
            auto pass = impl_->graph.BindPass(pending_graph_layout.devtools_ui.pass_index, 904);
            if (!pass) return Result::Failure(ErrorCode::InvalidState, "hs_renderer_d3d12",
                "Devtools UI does not match the retained graph plan.");
            pass->SetExecute(record_devtools_ui);
        }
    }
#endif
    HdrPostOutputs hdr_processed;
    if (screen_overlay_outputs.active)
    {
        post_inputs.screen_overlay_alpha = screen_overlay_outputs.reactive;
        post_inputs.screen_overlay_upload = screen_overlay_outputs.upload;
        post_inputs.screen_overlay_gradient = screen_overlay_gradient;
    }
    auto reconstructed_hdr_resource = use_native_reconstruction ? reconstruction_outputs.pre_exposed_resource
        : owned_view.targets.temporal_history[temporal_write_index].resource.Get();
    // Each HDR post stage copies these guides and sets its own HDR input.
    const HdrPostInputs hdr_post_guides{
        .depth = {depth_version, owned_view.targets.depth.resource.Get()},
        .motion = {gbuffer_motion_version, owned_view.targets.gbuffer_motion.resource.Get()},
        .surface_history = {gbuffer_surface_history_version, owned_view.targets.gbuffer_surface_history.resource.Get()},
        .normal = {gbuffer_normal_version, surface_normal_resource},
        .transparent_depth = {hero_outputs.depth, hero_outputs.depth_resource},
        .transparent_motion = {hero_outputs.motion, hero_outputs.motion_resource},
        .transparent_history = {hero_outputs.history, hero_outputs.history_resource},
        .transparent_classification = {hero_outputs.classification, hero_outputs.classification_resource},
        .transparent_guides_enabled = pending_effects.transparency,
        .render_active = owned_view.state.render_active,
        .output_active = {owned_view.width, owned_view.height},
        .frame_slot = frame_slot,
        .completed = graph_completed,
    };
    if (impl_->config.motion_blur != GraphicsMotionBlur::Off || impl_->config.depth_of_field)
        post_inputs.pre_bloom = [&](RenderGraphBuilder &graph, ResourceVersion hdr, ResourceVersion &processed) -> Result {
            HdrPostConstants post_constants;
            post_constants.inverse_jittered_view_projection = camera_relative_inverse_view_projection;
            post_constants.lens.x = DirectX::XMVectorGetX(DirectX::XMVector3Length(DirectX::XMVectorSubtract(target, eye)));
            post_constants.previous_unjittered_view_projection = constants->previous_unjittered_view_projection;
            DirectX::XMStoreFloat4(&post_constants.camera_forward, direction);
            post_constants.jitter_uv = constants->surface_jitter_uv;
            const float render_dt = owned_view.render_submission_time.time_since_epoch().count() == 0 ? 0.0f
                : std::chrono::duration<float>(cpu_recording_start - owned_view.render_submission_time).count();
            post_constants.frame_parameters = {render_dt,
                previous_view_valid && !new_session && render_dt > 0.0f ? 1.0f : 0.0f, 0, 0};
            auto current_inputs = hdr_post_guides;
            current_inputs.hdr = {hdr, reconstructed_hdr_resource};
            const auto registered = restored_graph
                ? owned_view.hdr_post.BindRetainedMotionAndDoF(graph, current_inputs,
                    post_constants, pending_graph_layout.hdr_motion, hdr_processed)
                : owned_view.hdr_post.RegisterMotionAndDoF(graph, current_inputs,
                    post_constants, hdr_processed, &pending_graph_layout.hdr_motion);
            if (!registered) return registered;
            pending_effects.hdr_post = true;
            processed = hdr_processed.hdr;
            reconstructed_hdr_resource = hdr_processed.hdr_resource;
            const auto descriptor = FrameCpuDescriptor(view_heaps, kTemporalTextureDescriptorOffset + 1);
            impl_->device->CopyDescriptorsSimple(1, descriptor, hdr_processed.hdr_srv,
                D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
            return Result::Success();
        };
    if (impl_->config.color_grading)
        post_inputs.pre_tone_map = [&](RenderGraphBuilder &graph, ResourceVersion hdr, ResourceVersion &graded) -> Result {
            auto inputs = hdr_post_guides;
            inputs.hdr = {hdr, impl_->config.bloom
                ? owned_view.targets.post_b.resource.Get() : reconstructed_hdr_resource};
            inputs.sharpening = impl_->config.bloom ? 0.0f : impl_->config.sharpening;
            HdrPostOutputs output;
            const auto registered = restored_graph
                ? owned_view.hdr_post.BindRetainedGrade(graph, inputs,
                    pending_graph_layout.hdr_grade, output)
                : owned_view.hdr_post.RegisterGrade(graph, inputs, output,
                    &pending_graph_layout.hdr_grade);
            if (!registered) return registered;
            pending_effects.hdr_post = true;
            graded = output.hdr;
            tone_map_input = WriteAlternateTextureTable(view_heaps, kToneMapInputDescriptorOffset, output.hdr_resource);
            return Result::Success();
        };
    const PostSubgraphTargets post_targets{
        temporal_write_version, bloom_half_version, bloom_quarter_version,
        bloom_half_combined_version, post_a_version, post_b_version, back_buffer_version,
        display_linear_version};
    if (restored_graph && post_inputs.pre_bloom)
    {
        ResourceVersion rebound;
        if (auto bound = post_inputs.pre_bloom(impl_->graph,
                pending_graph_layout.hdr_motion.inputs[0], rebound); !bound) return bound;
        if (rebound != pending_graph_layout.hdr_motion.output)
            return Result::Failure(ErrorCode::InvalidState, "hs_renderer_d3d12",
                "HDR motion output does not match the retained graph plan.");
    }
    if (restored_graph && post_inputs.pre_tone_map)
    {
        ResourceVersion rebound;
        if (auto bound = post_inputs.pre_tone_map(impl_->graph,
                pending_graph_layout.hdr_grade.input, rebound); !bound) return bound;
        if (rebound != pending_graph_layout.hdr_grade.output)
            return Result::Failure(ErrorCode::InvalidState, "hs_renderer_d3d12",
                "HDR grade output does not match the retained graph plan.");
    }
    PostSubgraphOutputs post_outputs;
    const auto built_post = restored_graph
        ? BindRetainedPostSubgraphs(impl_->graph, post_inputs, post_targets,
            pending_graph_layout.post, std::move(post_callbacks), post_outputs)
        : BuildPostSubgraphs(impl_->graph, post_inputs, post_targets,
            std::move(post_callbacks), post_outputs, &pending_graph_layout.post);
    if (!built_post) return built_post;
    temporal_write_version = post_outputs.temporal;
    bloom_half_version = post_outputs.bloom_half;
    bloom_quarter_version = post_outputs.bloom_quarter;
    bloom_half_combined_version = post_outputs.bloom_half_combined;
    post_a_version = post_outputs.post_a;
    post_b_version = post_outputs.post_b;
    back_buffer_version = post_outputs.back_buffer;
    display_linear_version = post_outputs.display_linear;

    if (impl_->sdk_presentation.IsEnabled())
    {
        PresentationGuidesInputs input;
        input.display_linear = {display_linear_version, owned_view.targets.display_linear.resource.Get()};
        input.encoded_ui = {ui_version, ui_texture.resource.Get()};
        input.depth = use_native_reconstruction
            ? PresentationGuideResource{reconstruction_outputs.depth, reconstruction_outputs.depth_resource}
            : PresentationGuideResource{depth_version, owned_view.targets.depth.resource.Get()};
        input.motion = use_native_reconstruction
            ? PresentationGuideResource{reconstruction_outputs.motion, reconstruction_outputs.motion_resource}
            : PresentationGuideResource{gbuffer_motion_version, owned_view.targets.gbuffer_motion.resource.Get()};
        input.motion_contains_sky = use_native_reconstruction;
        input.transparent_guides_enabled = !use_native_reconstruction && pending_effects.transparency;
        input.transparent_depth = {hero_outputs.depth, hero_outputs.depth_resource};
        input.transparent_motion = {hero_outputs.motion, hero_outputs.motion_resource};
        input.transparent_classification = {hero_outputs.classification, hero_outputs.classification_resource};
        input.transparent_metadata = {hero_outputs.metadata, hero_outputs.metadata_resource};
        input.camera = owned_view.sdk_camera; input.render_active = owned_view.state.render_active;
        input.frame_slot = frame_slot; input.completed = graph_completed;
        input.paper_white_nits = owned_view.display_state.paper_white_nits;
        input.peak_nits = owned_view.display_state.peak_nits;
#if defined(HS_DEVELOPMENT_TOOLS)
        if (show_devtools)
            input.draw_devtools = [&](ID3D12GraphicsCommandList *list) -> Result {
                ID3D12DescriptorHeap *heaps[]{impl_->imgui_heap.Get()}; list->SetDescriptorHeaps(1, heaps);
                ImGui_ImplDX12_RenderDrawData(imgui_draw_data, list);
                return Result::Success();
            };
#endif
        PresentationGuidesOutputs output;
        const auto registered_presentation = restored_graph
            ? impl_->presentation_guides.BindRetained(impl_->graph, input, output,
                pending_graph_layout.presentation_guides)
            : impl_->presentation_guides.Register(impl_->graph, input, output,
                900, 901, 902, &pending_graph_layout.presentation_guides);
        if (!registered_presentation) return registered_presentation;
        pending_effects.presentation = true;
        const auto source = impl_->sdk_presentation.PresentationOwner() == SdkPresentationOwner::Fsr
            ? output.hudless : output.composite;
        auto &copy_layout = pending_graph_layout.sdk_copy;
        auto copy = FramePass(impl_->graph, restored_graph, copy_layout.pass_index, 903, "SDK Backbuffer Copy",
            QueueHint::Direct);
        if (!copy) return Result::Failure(ErrorCode::InvalidState, "hs_renderer_d3d12",
            "SDK backbuffer copy does not match the retained graph plan.");
        if (!restored_graph)
        {
            copy->Read(source.version, Access::CopySource);
            copy_layout.output = copy->Write(back_buffer_version, Access::CopyDest);
        }
        back_buffer_version = copy_layout.output;
        copy->SetExecute([source, destination = frame_output](RenderPassContext &context) {
            static_cast<ID3D12GraphicsCommandList *>(context.NativeCommandList())->CopyResource(destination.Get(), source.resource);
        });
        SdkPresentationFrame packet;
        packet.identity = owned_view.sdk_frame_identity; packet.camera = owned_view.sdk_camera;
        packet.minimum_luminance = owned_view.display_state.min_luminance_nits;
        if (reconstruction_outputs.owner) packet.owners.push_back(reconstruction_outputs.owner);
        const PresentationGuideResource presented_buffer{
            back_buffer_version, frame_output.Get()};
        const auto tagged = restored_graph
            ? impl_->presentation_guides.BindRetainedTagPass(impl_->graph, output,
                presented_buffer, packet, impl_->sdk_presentation,
                pending_graph_layout.presentation_tag)
            : impl_->presentation_guides.RegisterTagPass(impl_->graph, output,
                presented_buffer, packet, impl_->sdk_presentation, 904,
                &pending_graph_layout.presentation_tag);
        if (!tagged) return tagged;
    }

    if (!imports.Matched())
        return Result::Failure(ErrorCode::InvalidState, "hs_renderer_d3d12",
            "Frame imports do not match the retained graph plan.");
    if (!restored_graph)
    {
    impl_->graph.SetFinalAccess(particles_version, Access::UnorderedWrite);
    impl_->graph.SetFinalAccess(ribbon_history_version, Access::UnorderedWrite);
    impl_->graph.SetFinalAccess(ribbon_previous_version, Access::UnorderedWrite);
    impl_->graph.SetFinalAccess(ribbon_arguments_version, Access::UnorderedWrite);
    impl_->graph.SetFinalAccess(contact_map_version, Access::UnorderedWrite);
    impl_->graph.SetFinalAccess(particle_alive_input_version, Access::UnorderedWrite);
    impl_->graph.SetFinalAccess(particle_alive_output_version, Access::UnorderedWrite);
    impl_->graph.SetFinalAccess(particle_dead_version, Access::UnorderedWrite);
    impl_->graph.SetFinalAccess(particle_counters_version, Access::UnorderedWrite);
    impl_->graph.SetFinalAccess(indirect_arguments_version, Access::UnorderedWrite);
    impl_->graph.SetFinalAccess(dynamic_instances_version, Access::ShaderRead);
    if (separate_previous_instance_scene)
        impl_->graph.SetFinalAccess(previous_instance_snapshot_version, Access::VertexShaderRead);
    if (have_skinned_instances)
        impl_->graph.SetFinalAccess(skin_cache_version, Access::ShaderRead);
    if (have_skinned_instances && previous_skin_frame_valid)
        impl_->graph.SetFinalAccess(previous_skin_cache_version, Access::ShaderRead);
    impl_->graph.SetFinalAccess(static_visible_refs_version, Access::UnorderedWrite);
    if (static_refs_buffer)
        impl_->graph.SetFinalAccess(static_refs_version, Access::AllShaderRead);
    impl_->graph.SetFinalAccess(static_draw_args_version, Access::UnorderedWrite);
    impl_->graph.SetFinalAccess(dynamic_visible_refs_version, Access::UnorderedWrite);
    impl_->graph.SetFinalAccess(dynamic_draw_args_version, Access::UnorderedWrite);
    impl_->graph.SetFinalAccess(static_rejected_refs_version, Access::UnorderedWrite);
    impl_->graph.SetFinalAccess(static_rejected_args_version, Access::UnorderedWrite);
    impl_->graph.SetFinalAccess(static_retest_refs_version, Access::UnorderedWrite);
    impl_->graph.SetFinalAccess(static_retest_args_version, Access::UnorderedWrite);
    impl_->graph.SetFinalAccess(dynamic_lod_version, Access::UnorderedWrite);
    if (static_lod_state)
        impl_->graph.SetFinalAccess(static_lod_version, Access::UnorderedWrite);
    impl_->graph.SetFinalAccess(previous_hzb_version, Access::ComputeRead);
    impl_->graph.SetFinalAccess(current_hzb_version, Access::ComputeRead);
    if (shadow_version.resource) impl_->graph.SetFinalAccess(shadow_version, Access::DepthWrite);
    impl_->graph.SetFinalAccess(depth_version, Access::DepthWrite);
    impl_->graph.SetFinalAccess(gbuffer_base_version, Access::ShaderRead);
    impl_->graph.SetFinalAccess(gbuffer_normal_version, Access::ShaderRead);
    impl_->graph.SetFinalAccess(gbuffer_metadata_version, Access::ShaderRead);
    impl_->graph.SetFinalAccess(gbuffer_material_version, Access::ShaderRead);
    impl_->graph.SetFinalAccess(gbuffer_motion_version, Access::ShaderRead);
    impl_->graph.SetFinalAccess(gbuffer_surface_history_version, Access::ShaderRead);
    for (std::uint32_t plane = 0; plane < impl_->material_sidecar_layout.plane_count; ++plane)
        impl_->graph.SetFinalAccess(material_sidecar_versions[plane], Access::ShaderRead);
    impl_->graph.SetFinalAccess(hdr_version, Access::ShaderRead);
    impl_->graph.SetFinalAccess(raw_hdr_version, Access::ShaderRead);
    for (const auto version : {subsurface_diffuse_version, environment_specular_version})
        if (version.resource) impl_->graph.SetFinalAccess(version, Access::ShaderRead);
    impl_->graph.SetFinalAccess(oit_accumulation_version, Access::ShaderRead);
    impl_->graph.SetFinalAccess(oit_revealage_version, Access::ShaderRead);
    impl_->graph.SetFinalAccess(post_a_version, Access::ShaderRead);
    for (const auto optional_output : {post_b_version, temporal_read_version, temporal_write_version})
        if (optional_output.resource) impl_->graph.SetFinalAccess(optional_output, Access::ShaderRead);
    impl_->graph.SetFinalAccess(composite_hdr_version, Access::ShaderRead);
    if (raw_composite_version.resource != composite_hdr_version.resource)
        impl_->graph.SetFinalAccess(raw_composite_version, Access::ShaderRead);
    impl_->graph.SetFinalAccess(display_linear_version, Access::ShaderRead);
    impl_->graph.SetFinalAccess(exposure_read_version, Access::AllShaderRead);
    // Bloom intermediates have no retained export; their final consumers own their lifetime.
    if (upload_environment_geometry)
        for (const auto &upload : environment_geometry_uploads)
            impl_->graph.SetFinalAccess(upload.version, Access::Common);
    impl_->graph.SetFinalAccess(ui_version, Access::ShaderRead);
    impl_->graph.SetFinalAccess(back_buffer_version, Access::Present);
    }
    const auto timing_mode = full_timing_capture ? GpuTimingMode::Full :
        output_dependency_interval ? GpuTimingMode::Critical : GpuTimingMode::Off;
    const bool collect_gpu_timing = timing_mode != GpuTimingMode::Off;
    if (auto built = BuildFinalGraph(impl_->graph, back_buffer_version, output_dependency_interval,
            source_output_ready, pending_effects.presentation, pending_graph_layout.final, restored_graph); !built) return built;
    cpu_timings.graph_post_us = stage_clock.Lap(graph_substage_start);
    cpu_timings.graph_build_us = stage_clock.Stage();
    GraphExecutionStats prepare_cpu;
    if (auto prepared = impl_->graph.Prepare(transient_pool,
            impl_->config.capture_timing_stream ? &prepare_cpu : nullptr); !prepared) return prepared;
    if (!restored_graph)
    {
        pending_graph_layout.certified_imports = impl_->graph.AllImportsCertified();
        pending_graph_layout.handle = impl_->graph.PreparedPlan();
    }
    cpu_timings.graph_prepare_us = stage_clock.Stage();
    cpu_timings.graph_prepare_validation_us = prepare_cpu.cpu_prepare_validation_us;
    cpu_timings.graph_prepare_info_key_us = prepare_cpu.cpu_prepare_info_key_us;
    cpu_timings.graph_prepare_compile_us = prepare_cpu.cpu_prepare_compile_us;
    cpu_timings.graph_prepare_transient_us = prepare_cpu.cpu_prepare_transient_us;
#if defined(HS_DEVELOPMENT_TOOLS)
    cpu_timings.graph_prepare_us += texture_prepare_cpu.cpu_prepare_validation_us +
        texture_prepare_cpu.cpu_prepare_info_key_us + texture_prepare_cpu.cpu_prepare_compile_us +
        texture_prepare_cpu.cpu_prepare_transient_us;
    cpu_timings.graph_prepare_validation_us += texture_prepare_cpu.cpu_prepare_validation_us;
    cpu_timings.graph_prepare_info_key_us += texture_prepare_cpu.cpu_prepare_info_key_us;
    cpu_timings.graph_prepare_compile_us += texture_prepare_cpu.cpu_prepare_compile_us;
    cpu_timings.graph_prepare_transient_us += texture_prepare_cpu.cpu_prepare_transient_us;
#endif
    frame.timestamp_passes.clear();
#if defined(HS_DEVELOPMENT_TOOLS)
    frame.timing_closure_slots.clear();
    frame.timing_closure_imports_ready = false;
#endif
    std::uint32_t timing_query_pair_count{};
    std::optional<std::array<std::uint32_t, 2>> timestamp_endpoint_positions;
    if (collect_gpu_timing)
    {
        timing_query_pair_count = timing_mode == GpuTimingMode::Critical ? 2u : impl_->graph.PassCount();
        if (auto prepared = impl_->PrepareFrameTimestamps(frame, timing_query_pair_count,
                timing_mode == GpuTimingMode::Full && impl_->copy_queue_timestamp_queries_supported);
            !prepared)
            return prepared;
        if (auto collected = CollectTimestampPasses(impl_->graph, impl_->graph_queue_executor,
                timing_mode == GpuTimingMode::Critical, frame.timestamp_passes, timestamp_endpoint_positions);
            !collected)
            return collected;
#if defined(HS_DEVELOPMENT_TOOLS)
        if (timing_mode == GpuTimingMode::Full && !output_dependency_interval)
        {
            if (!pending_graph_layout.output_closure_cached)
            {
                pending_graph_layout.output_closure_slots = impl_->graph.OutputDependencyClosureSlots(38);
                pending_graph_layout.output_closure_cached = !pending_graph_layout.output_closure_slots.empty();
            }
            frame.timing_closure_slots = pending_graph_layout.output_closure_slots;
            frame.timing_closure_imports_ready = impl_->graph.OutputClosureImportsReady(
                frame.timing_closure_slots, impl_->graph_queue_executor.Completed());
        }
#endif
    }
    D3D12_RENDER_TARGET_VIEW_DESC distortion_rtv_description{};
    distortion_rtv_description.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    distortion_rtv_description.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
    D3D12_SHADER_RESOURCE_VIEW_DESC distortion_srv_description{};
    distortion_srv_description.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    distortion_srv_description.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    distortion_srv_description.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    distortion_srv_description.Texture2D.MipLevels = 1;
    auto distortion_cpu = FrameCpuDescriptor(view_heaps, kVfxDistortionDescriptorOffset);
    if (has_distortion)
    {
        auto *distortion_resource = static_cast<ID3D12Resource *>(impl_->graph.Resolve(distortion_vectors));
        if (!distortion_resource) return Result::Failure(ErrorCode::InvalidState,"hs_renderer_d3d12","Prepared distortion resource is missing.");
        impl_->device->CreateRenderTargetView(distortion_resource, &distortion_rtv_description, distortion_rtv);
        impl_->device->CreateShaderResourceView(distortion_resource, &distortion_srv_description, distortion_cpu);
    }
    else
    {
        impl_->device->CreateShaderResourceView(nullptr, &distortion_srv_description, distortion_cpu);
    }
    if (impl_->config.bloom)
    {
        // WaitForFrame completed this slot's prior GPU work before releasing claims;
        // the resolved pool resources and these descriptors stay alive through
        // the current submission and are rewritten only when this slot returns.
        auto bloom_cpu = FrameCpuDescriptor(view_heaps, kBloomTextureDescriptorOffset);
        const std::array bloom_handles{bloom_half, bloom_quarter, bloom_half_combined};
        const std::array bloom_rtvs{bloom_half_rtv, bloom_quarter_rtv,
                                   bloom_half_combined_rtv};
        for (std::size_t index = 0; index < bloom_handles.size(); ++index)
        {
            auto *resource = static_cast<ID3D12Resource *>(
                impl_->graph.Resolve(bloom_handles[index]));
            if (!resource)
                return Result::Failure(ErrorCode::InvalidState, "hs_renderer_d3d12",
                                       "Prepared bloom resource is missing.");
            impl_->device->CreateRenderTargetView(resource, &distortion_rtv_description,
                                                  bloom_rtvs[index]);
            impl_->device->CreateShaderResourceView(resource, &distortion_srv_description,
                                                    bloom_cpu);
            bloom_cpu.ptr += impl_->srv_stride;
        }
    }
    impl_->PublishFrameDescriptors(frame_slot, decal_surface_outputs.descriptors, hero_outputs.descriptors,
        volumetric_outputs.descriptor_suffix);
    GraphExecutionOptions execution_options;
    NativePassSubmission particle_submission{pending_graph_layout.particle.pass_index};
    if (world_step_requested)
        execution_options.native_pass_submission = &particle_submission;
    if (collect_gpu_timing)
    {
        constexpr std::array timing_queues{QueueHint::Direct, QueueHint::Compute, QueueHint::Copy};
        for (const auto hint : timing_queues)
        {
            if (hint == QueueHint::Copy &&
                (timing_mode != GpuTimingMode::Full || !impl_->copy_queue_timestamp_queries_supported))
                continue;
            const auto queue_index = static_cast<std::size_t>(hint);
            execution_options.timestamp_query_heaps[queue_index] = frame.timestamp_heaps[queue_index].Get();
            execution_options.timestamp_readbacks[queue_index] =
                frame.timestamp_readbacks[queue_index].resource.Get();
        }
        execution_options.timestamp_endpoint_positions = timestamp_endpoint_positions;
    }
    execution_options.task_system = impl_->config.task_system;
    frame.timing_prior_output_completion = owned_view.timing_source_output_completion;
#if defined(HS_DEVELOPMENT_TOOLS)
    if (!frame.texture_upload_timing.recorded)
        CalibrateQueueClocks(impl_->graph_queue_executor, full_timing_capture, frame.timing_clock_before);
#endif
    frame.cpu_qpc_frequency = 0;
    if (impl_->config.capture_timing_stream)
    {
        LARGE_INTEGER frequency{};
        if (QueryPerformanceFrequency(&frequency) && frequency.QuadPart > 0)
            frame.cpu_qpc_frequency = static_cast<std::uint64_t>(frequency.QuadPart);
        if (timing_mode == GpuTimingMode::Full)
        {
            execution_options.cpu_pass_timings = frame.timestamp_passes.data();
            execution_options.cpu_pass_timing_count = frame.timestamp_passes.size();
        }
    }
    auto &submitted_completion = pending_effects.completion;
    if (auto marked = !render_submit_started
            ? impl_->sdk_presentation.Marker(owned_view.sdk_frame_identity, SdkLatencyMarker::RenderSubmitStart)
            : Result::Success(); !marked)
        return marked;
    // Prepare on cached CPU memory; upload heaps are write-only from the CPU.
    std::memcpy(frame.mapped, constants, sizeof(*constants));
    cpu_timings.descriptors_us = stage_clock.Stage();
#if defined(HS_DEVELOPMENT_TOOLS)
    frame.timing_execute_begin_qpc = impl_->config.capture_timing_stream ? RendererDiagnosticsCounter() : 0;
#endif
    const auto graph_result = impl_->graph_queue_executor.Execute(
        impl_->graph, frame_slot, impl_->enhanced ? BarrierMode::Enhanced : BarrierMode::Legacy,
        submitted_completion, &execution_options);
    if (particle_submission.submitted)
    {
        frame_result.vfx_world_step_submitted = true;
        frame_result.vfx_world_tick = stateful_target;
        frame_result.vfx_world_session_id = snapshot.header.session_id;
        frame_result.vfx_world_batch_sequence = world_batch.sequence;
    }
    auto graph_cpu = impl_->graph_queue_executor.LastExecutionStats();
#if defined(HS_DEVELOPMENT_TOOLS)
    graph_cpu.direct_batches += texture_upload_stats.direct_batches;
    graph_cpu.compute_batches += texture_upload_stats.compute_batches;
    graph_cpu.copy_batches += texture_upload_stats.copy_batches;
    graph_cpu.cross_queue_waits += texture_upload_stats.cross_queue_waits;
    graph_cpu.record_jobs += texture_upload_stats.record_jobs;
    graph_cpu.cpu_plan_us += texture_upload_stats.cpu_plan_us;
    graph_cpu.cpu_record_us += texture_upload_stats.cpu_record_us;
    graph_cpu.cpu_submit_us += texture_upload_stats.cpu_submit_us;
    impl_->last_frame_graph_stats = graph_cpu;
#endif
    if (!graph_result)
    {
        // Partial submission cannot publish CPU history or permit storage reuse.
        // Retain every resource until Drain establishes completion for teardown.
        frame.completion.Merge(submitted_completion);
        for (const auto &[resource, handle] : imports.imported)
            resource->graph_completion.Merge(submitted_completion);
        dynamic_scene.graph_completion.Merge(submitted_completion);
        if (separate_previous_instance_scene)
            previous_instance_snapshot->scene.graph_completion.Merge(submitted_completion);
        impl_->texture_feedback.MarkSubmitted(frame_slot, submitted_completion);
        if (submitted_completion.direct || submitted_completion.compute || submitted_completion.copy ||
            impl_->texture_streaming.HasStartedWork())
        {
            impl_->render_package_id = impl_->active_render_package_id;
            impl_->static_scene_fence_unreliable = true;
            impl_->frame_submission_faulted = true;
        }
        owned_view.temporal_history_valid = false;
        owned_view.hzb_history_valid = false;
        impl_->MarkClusterFrameUse(frame_slot, submitted_completion);
        for (auto &skin_frame : impl_->frames) skin_frame.skin_cache_valid = false;
        return graph_result;
    }
    for (const auto &[resource, handle] : imports.imported)
    {
        resource->graph_access = impl_->graph.FinalAccess(handle);
        resource->graph_queue = impl_->graph.FinalQueue(handle);
        resource->graph_completion.Merge(impl_->graph.ResourceCompletion(handle));
    }
    // Execute accepted the shared particle mutation. Publish its ping-pong
    // owner before any fallible post-submit service can return an error.
    impl_->particles_initialized = true;
    impl_->particle_input_is_a = !impl_->particle_input_is_a;
    if (world_step_requested) impl_->last_particle_tick = stateful_target;
    if (grass_contact.advance_contact)
    {
        const auto &position = render_instances[archer_range.first].position;
        impl_->contact_time = snapshot.header.simulation_time;
        impl_->contact_position = {position.x, position.z};
    }
    else if (grass_contact.contact_restart) impl_->contact_time.reset();
    // Accepted GPU payloads and their CPU revision must survive later service/Present errors together.
    impl_->dynamic_scene_slots.Commit();
    dynamic_scene.graph_access = impl_->graph.FinalAccess(dynamic_instances_buffer);
    dynamic_scene.graph_queue = impl_->graph.FinalQueue(dynamic_instances_buffer);
    dynamic_scene.graph_completion.Merge(impl_->graph.ResourceCompletion(dynamic_instances_buffer));
    current_instance_snapshot->uploaded_revision = impl_->dynamic_scene_slots.PayloadRevision();
    current_instance_snapshot->slot_count = required_slots;
    current_instance_snapshot->entity_surface_bytes = entity_surface_frame.Bytes().size();
    current_instance_snapshot->clock_epoch = snapshot.header.clock.epoch;
    current_instance_snapshot->clock_mode = snapshot.header.clock.mode;
    current_instance_snapshot->simulation_time = snapshot.header.simulation_time;
    current_instance_snapshot->initialized = true;
    impl_->canonical_instance_current = current_instance_snapshot;
    std::shared_ptr<Impl::CanonicalSkinFrame> current_skin_deformation;
    if (new_session)
        for (auto &skin_frame : impl_->frames) skin_frame.skin_cache_valid = false;
    frame.skin_cache_valid = have_skinned_instances;
    if (have_skinned_instances)
    {
        const auto current_skin_vertex_completion =
            impl_->graph.ResourceCompletion(skin_cache_buffer);
        const auto current_skin_bounds_completion =
            impl_->graph.ResourceCompletion(skin_bounds_buffer);
        frame.skin_cache_use_completion = current_skin_vertex_completion;
        frame.skin_cache_use_completion.Merge(current_skin_bounds_completion);
        frame.skin_cache_vertices.graph_access = impl_->graph.FinalAccess(skin_cache_buffer);
        frame.skin_cache_vertices.graph_queue = impl_->graph.FinalQueue(skin_cache_buffer);
        frame.skin_cache_vertices.graph_completion.Merge(current_skin_vertex_completion);
        frame.skin_cache_bounds.graph_access = impl_->graph.FinalAccess(skin_bounds_buffer);
        frame.skin_cache_bounds.graph_queue = impl_->graph.FinalQueue(skin_bounds_buffer);
        frame.skin_cache_bounds.graph_completion.Merge(current_skin_bounds_completion);
        if (previous_skin_frame_valid)
        {
            const auto previous_completion =
                impl_->graph.ResourceCompletion(previous_skin_cache_buffer);
            previous_skin_frame->skin_cache_use_completion.Merge(previous_completion);
            previous_skin_frame->skin_cache_vertices.graph_access =
                impl_->graph.FinalAccess(previous_skin_cache_buffer);
            previous_skin_frame->skin_cache_vertices.graph_queue =
                impl_->graph.FinalQueue(previous_skin_cache_buffer);
            previous_skin_frame->skin_cache_vertices.graph_completion.Merge(previous_completion);
        }
        frame.skin_cache_vertex_read = true;
        frame.skin_cache_bounds_read = true;
        frame.skin_cache_valid = true;
        current_skin_deformation = std::move(staged_current_skin_deformation);
        current_skin_deformation->skin_cache_vertices.graph_access =
            impl_->graph.FinalAccess(skin_cache_buffer);
        current_skin_deformation->skin_cache_vertices.graph_queue =
            impl_->graph.FinalQueue(skin_cache_buffer);
        current_skin_deformation->skin_cache_vertices.graph_completion.Merge(
            impl_->graph.ResourceCompletion(skin_cache_buffer));
        current_skin_deformation->skin_cache_bounds.graph_access =
            impl_->graph.FinalAccess(skin_bounds_buffer);
        current_skin_deformation->skin_cache_bounds.graph_queue =
            impl_->graph.FinalQueue(skin_bounds_buffer);
        current_skin_deformation->skin_cache_bounds.graph_completion.Merge(
            impl_->graph.ResourceCompletion(skin_bounds_buffer));
        current_skin_deformation->skin_cache_valid = true;
        current_skin_deformation->skin_cache_use_completion.Merge(frame.skin_cache_use_completion);
        // Capacity was reserved before Execute; publication and lease linking are
        // non-allocating once the GPU work has been accepted.
        impl_->canonical_skin_frames.push_back(current_skin_deformation);
        impl_->canonical_skin_current = current_skin_deformation;
    }
    if (separate_previous_instance_scene)
    {
        auto &scene = previous_instance_snapshot->scene;
        scene.graph_access = impl_->graph.FinalAccess(previous_instance_snapshot_buffer);
        scene.graph_queue = impl_->graph.FinalQueue(previous_instance_snapshot_buffer);
        scene.graph_completion.Merge(impl_->graph.ResourceCompletion(previous_instance_snapshot_buffer));
    }
#if defined(HS_DEVELOPMENT_TOOLS)
    frame.timing_execute_end_qpc = impl_->config.capture_timing_stream ? RendererDiagnosticsCounter() : 0;
#endif
    const auto completed_at_submit = impl_->graph_queue_executor.Completed();
    frame.timing_backlog_at_submit = frame.timing_prior_output_completion.direct &&
        frame.timing_prior_output_completion.direct > completed_at_submit.direct;
    owned_view.timing_source_output_completion = impl_->graph.ResourceCompletion(back_buffer);
    if (redraw_ui) owned_view.ui_draw_content[frame_slot] = frame_input.ui_draw_content;
    stage_clock.stage_start = stage_clock.Now();
    cpu_timings.graph_plan_us = graph_cpu.cpu_plan_us;
    cpu_timings.graph_record_us = graph_cpu.cpu_record_us;
    cpu_timings.graph_submit_us = graph_cpu.cpu_submit_us;
#if defined(HS_DEVELOPMENT_TOOLS)
    const auto submit_qpc = impl_->config.capture_timing_stream || impl_->auto_fg_cadence_tracking
        ? RendererDiagnosticsCounter() : 0;
#else
    const auto submit_qpc = impl_->auto_fg_cadence_tracking ? RendererDiagnosticsCounter() : 0;
#endif
    // A submitted package identity is consumed even if a post-submit service fails. Only rendered submissions advance it.
    impl_->render_package_id = impl_->active_render_package_id;
    frame.submitted_frame_id = ++impl_->rendered_submission_count;
#if defined(HS_DEVELOPMENT_TOOLS)
    frame.constants_submission_id = frame.submitted_frame_id;
#endif
    owned_view.last_submitted_frame_slot = frame_slot;
    owned_view.last_submitted_frame_id = frame.submitted_frame_id;
    frame.submitted_view_id = view_input.id.value;
    frame.timing_source_sequence = ++owned_view.timing_source_sequence;
    frame.timing_kind = GpuFrameTimingKind::Unavailable;
    frame.timing_mode = timing_mode;
    frame.timing_layout_capacity = timing_query_pair_count;
    if (collect_gpu_timing) ++frame.timing_layout_generation;
    if (collect_gpu_timing)
    {
        frame.timing_kind = output_dependency_interval ? GpuFrameTimingKind::OutputDependencyInterval :
            GpuFrameTimingKind::SourceOutputReady;
        frame.timing_generation = impl_->view_configuration_revision;
        frame.timing_resize_epoch = owned_view.state.resize_epoch;
        frame.timing_render_active = owned_view.state.render_active;
        frame.timing_quality_generation = owned_view.state.quality_generation;
        frame.timing_provider_generation = owned_view.state.provider_generation;
        frame.timing_frame_generation_enabled = impl_->sdk_presentation.IsEnabled();
    }
    frame.completion = submitted_completion;
    frame.completion.Merge(texture_upload_completion);
    impl_->texture_feedback.MarkSubmitted(frame_slot, submitted_completion);
    for (const auto &binding : texture_bindings)
        if (binding.sampled.resource)
            impl_->texture_streaming.MarkUse(binding.texture, impl_->graph.ResourceCompletion(binding.sampled.resource));
    if (pending_effects.adaptive)
    {
        if (auto completed = owned_view.adaptive_shading.CompleteSubmission(impl_->graph,
                submitted_completion, true); !completed) return completed;
        pending_effects.adaptive = false;
    }
    if (pending_effects.decal_surface)
    {
        if (auto completed = owned_view.decal_surface.CompleteSubmission(impl_->graph,
                submitted_completion, true); !completed) return completed;
        pending_effects.decal_surface = false;
    }
    if (auto marked = impl_->sdk_presentation.Marker(owned_view.sdk_frame_identity, SdkLatencyMarker::RenderSubmitEnd); !marked)
        return marked;
    if (pending_effects.presentation)
    {
        if (auto submitted = impl_->sdk_presentation.NotifySubmission(owned_view.sdk_frame_identity,
                impl_->graph_queue_executor.NativeQueue(QueueHint::Direct),
                impl_->graph_queue_executor.NativeFence(QueueHint::Direct),
                impl_->graph.ResourceCompletion(back_buffer_version.resource).direct); !submitted) return submitted;
        if (auto completed = impl_->presentation_guides.CompleteSubmission(impl_->graph,
                submitted_completion, true); !completed) return completed;
        pending_effects.presentation = false;
    }
    if (pending_effects.local_probes)
    {
        if (auto completed = impl_->local_probes.CompleteSubmission(impl_->graph,
                submitted_completion, true, static_scene, pending_effects.probe_revisions); !completed) return completed;
        pending_effects.local_probes = false;
    }
    if (pending_effects.volumetrics)
    {
        if (auto completed = owned_view.volumetrics.CompleteSubmission(impl_->graph, submitted_completion, true); !completed) return completed;
        pending_effects.volumetrics = false;
        owned_view.previous_volumetric_camera = volumetric_camera;
    }
    if (pending_effects.screen_overlay)
    {
        if (auto completed = owned_view.screen_overlay.CompleteSubmission(impl_->graph,
                submitted_completion, true); !completed) return completed;
        pending_effects.screen_overlay = false;
    }
    if (pending_effects.lights)
    {
        pending_effects.lights = false;
        if (auto completed = owned_view.light_list.CompleteSubmission(impl_->graph,
                submitted_completion, true); !completed) return completed;
    }


    if (pending_effects.shadows)
    {
        if (auto completed = owned_view.virtual_shadows.CompleteSubmission(impl_->graph,
                submitted_completion, true); !completed) return completed;
        pending_effects.shadows = false;
    }
    if (pending_effects.local_shadows)
    {
        if (auto completed = owned_view.local_shadows.CompleteSubmission(impl_->graph, submitted_completion, true); !completed) return completed;
        pending_effects.local_shadows = false;
    }
    if ((primary_sun && owned_view.virtual_shadows.AllocatedBytes() != 0) || owned_view.local_shadows.AllocatedBytes() != 0)
    {
        CommitShadowCasterStorage(owned_view.previous_shadow_casters,owned_view.scratch_shadow_casters,current_shadow_casters);
#if defined(HS_DEVELOPMENT_TOOLS)
        owned_view.static_membership_builds += static_membership_build_pending;
        owned_view.static_binding_rebinds += static_binding_rebind_pending;
#endif
        if(static_shadow_batch && !static_shadow_batch->settled)
        {
            for(auto &caster:static_shadow_batch->records)
                AdvanceShadowCasterHistory(caster);
            static_shadow_batch->revision=++owned_view.static_shadow_caster_revision;
            static_shadow_batch->settled=true;
        }
        owned_view.static_shadow_casters=std::move(static_shadow_batch);
        if (primary_sun && owned_view.virtual_shadows.AllocatedBytes() != 0) owned_view.shadow_sway = virtual_shadow_inputs.sway;
    }

    owned_view.render_submission_time = cpu_recording_start;
    if (pending_effects.hdr_post)
    {
        pending_effects.hdr_post = false;
        if (auto completed = owned_view.hdr_post.CompleteSubmission(impl_->graph,
                submitted_completion, true); !completed) return completed;
    }
    if (pending_effects.probe)
    {
        pending_effects.probe = false;
        if (auto completed = impl_->lighting_probe.CompleteSubmission(impl_->graph,
                submitted_completion, true); !completed) return completed;
    }
    if (pending_effects.transparency)
    {
        pending_effects.transparency = false;
        if (auto completed = owned_view.translucency.CompleteSubmission(impl_->graph,
                submitted_completion, true); !completed) return completed;
    }
    if (pending_effects.diffusion)
    {
        pending_effects.diffusion = false;
        if (auto completed = owned_view.subsurface.CompleteSubmission(impl_->graph,
                submitted_completion, true); !completed) return completed;
    }
    if (pending_effects.reflections)
    {
        pending_effects.reflections = false;
        if (auto completed = owned_view.screen_reflections.CompleteSubmission(impl_->graph,
                submitted_completion, true); !completed) return completed;
    }
    if (pending_effects.ambient)
    {
        pending_effects.ambient = false;
        if (auto completed = owned_view.ambient_occlusion.CompleteSubmission(impl_->graph,
                submitted_completion, true); !completed) return completed;
    }
    if (pending_effects.reconstruction)
    {
        pending_effects.reconstruction = false;
        if (auto completed = owned_view.reconstruction_guides.CompleteSubmission(impl_->graph,
                submitted_completion, true); !completed) return completed;
    }
    if (auto committed = impl_->CommitClusterFrameGraph(owned_view, frame_slot, cluster_graph,
            submitted_completion); !committed) return committed;
    if (auto committed = impl_->CommitHlodFrameGraph(frame_slot, hlod_graph, submitted_completion); !committed) return committed;
    pending_hlod.completed = true;
#if defined(HS_DEVELOPMENT_TOOLS)
    // DRS also consumes this interval when source-ready cadence is unavailable.
    frame.cpu_recording_ms = std::chrono::duration<float, std::milli>(
        std::chrono::steady_clock::now() - cpu_recording_start).count();
    frame.cpu_recording_ms_valid = std::isfinite(frame.cpu_recording_ms) && frame.cpu_recording_ms > 0;
#else
    frame.cpu_recording_ms = 0;
    frame.cpu_recording_ms_valid = false;
#endif
    if (use_visibility) owned_view.visibility_targets_initialized = true;
    owned_view.decal_surface_active = decal_surface_outputs.active;
    output_completion = impl_->graph.ResourceCompletion(back_buffer);
    if (initialize_dynamic_lod) impl_->CommitLodStateBuffer(dynamic_lod_state);
    if (initialize_static_lod) impl_->CommitLodStateBuffer(*static_lod_state);
    if (upload_environment_geometry)
    for (const auto &upload : environment_geometry_uploads)
    {
        auto &stream = *upload.stream;
        stream.upload_completion = impl_->graph.ResourceCompletion(upload.buffer);
        if (!impl_->streaming.SubmitUpload(
                stream.request,
                impl_->resource_generation_id,
                stream.upload_completion))
            return Result::Failure(ErrorCode::InvalidState, "hs_renderer_d3d12",
                                   "Streamed environment geometry upload completion was rejected.");
        if (!impl_->residency.Retire(
                stream.upload_residency,
                stream.upload_completion))
            return Result::Failure(ErrorCode::InvalidState, "hs_renderer_d3d12",
                                   "Streamed environment geometry staging retirement was rejected.");
        stream.upload_pending = false;
        stream.upload_submitted = true;
    }
    impl_->MarkEnvironmentStreamingUse(frame_slot, submitted_completion);
    transient_pool.SetClaimCompletion(submitted_completion);
    frame.timestamps_recorded = collect_gpu_timing;
    impl_->render_session_id = snapshot.header.session_id;
    owned_view.last_presented_index = output_index;
    owned_view.transient_textures_common = false;
    owned_view.material_sidecars_initialized = true;
    owned_view.view_targets_initialized = true;
    owned_view.exposure_initialized = true;
    owned_view.exposure_sample_time = now;
    if (initialize_temporal_targets) owned_view.temporal_targets_initialized = true;
    if (static_scene && impl_->static_gpu_scene)
    {
        impl_->static_gpu_scene->last_completion =
            impl_->graph.ResourceCompletion(static_instances_buffer);
        impl_->static_gpu_scene->last_completion.Merge(
            impl_->static_gpu_scene->lod_states.states.graph_completion);
        if (static_refs_buffer)
        {
            auto &refs = *impl_->static_gpu_scene->refs;
            refs.storage.graph_access = impl_->graph.FinalAccess(static_refs_buffer);
            refs.storage.graph_queue = impl_->graph.FinalQueue(static_refs_buffer);
            refs.storage.graph_completion = impl_->graph.ResourceCompletion(static_refs_buffer);
            refs.last_completion.Merge(refs.storage.graph_completion);
            impl_->static_gpu_scene->last_completion.Merge(refs.last_completion);
            if (upload_static_refs)
            {
                refs.submitted = true;
                refs.upload_completion = refs.storage.graph_completion;
            }
        }
        if (upload_static_scene)
        {
            impl_->static_gpu_scene->submitted = true;
            impl_->static_gpu_scene->upload_completion =
                impl_->graph.ResourceCompletion(static_instances_buffer);
        }
    }
    // All graph batches and service receipts are accepted; Present does not own history.
    owned_view.previous_submission_valid = true;
    owned_view.previous_skin_deformation = current_skin_deformation;
    std::copy_n(constants->grass_benders, 32, owned_view.previous_grass_benders.begin());
    owned_view.previous_grass_state = {constants->camera_time.w,
        static_cast<float>(constants->grass_bender_count.x), 1.0f, 0.0f};
    owned_view.previous_instances = impl_->canonical_instance_current;
    owned_view.skin_history.Commit();
    if (view_scene_changed)
    {
        ++owned_view.history_generation;
    }
    owned_view.scene_lease = static_scene;
    owned_view.view_session_id = snapshot.header.session_id;
    if (!use_native_reconstruction) owned_view.temporal_read_index = temporal_write_index;
    owned_view.temporal_history_valid = temporal_enabled;
    owned_view.hzb_read_index = hzb_write_index;
    owned_view.hzb_history_valid = true;
    owned_view.previous_view_projection = constants->view_projection;
    owned_view.previous_unjittered_view_projection = constants->current_unjittered_view_projection;
    owned_view.previous_projection_depth = {lod_projection._33, lod_projection._34,
        lod_projection._43, lod_projection._44};
    owned_view.previous_jitter_uv = {constants->surface_jitter_uv.x, constants->surface_jitter_uv.y};
    owned_view.previous_geometry_page_versions.fill(0);
    for (const auto &record : frame.geometry_draw_records_cpu)
        if (record.instance_count != 0 && record.page_slot < kGeometryPageCapacity)
            owned_view.previous_geometry_page_versions[record.page_slot] = record.geometry_generation;
    if (impl_->cluster_runtime)
        for (const auto &page : impl_->cluster_runtime->frames[frame_slot].snapshot)
            if (page.resident && page.physical_page_slot < kGeometryPageCapacity)
                owned_view.previous_geometry_page_versions[page.physical_page_slot] = page.page_version;
    owned_view.temporal_previous_eye = {current_temporal_eye.x,
                                    current_temporal_eye.y,
                                    current_temporal_eye.z};
    owned_view.temporal_previous_fov = vertical_fov;
    if (view_input.camera_cut)
    {
        ++owned_view.history_generation;
        if (impl_->cluster_runtime && frame_slot < kClusterRuntimeFrames)
            impl_->cluster_runtime->frames[frame_slot].history_generation = owned_view.history_generation;
    }
    owned_view.last_history_frame_slot = frame_slot;
    ++owned_view.frame_number;
    frame_result.render_history_committed = true;
    grass_history_attempt.succeeded = true;
#if defined(HS_DEVELOPMENT_TOOLS)
    owned_view.translucency_capture_active = static_cast<bool>(hero_outputs.depth.resource);
    owned_view.shadow_atlas_active = csm_required;
#endif
    cpu_timings.post_submit_us = stage_clock.Stage();
    static_cast<RenderViewSample &>(frame_result.rendered_view) = view_input;
    frame_result.rendered_view.output_extent = owned_view.state.output_extent;
    frame_result.rendered_view.render_capacity = owned_view.state.render_capacity;
    frame_result.rendered_view.render_active = owned_view.state.render_active;
#if defined(HS_DEVELOPMENT_TOOLS)
    const auto present_begin_qpc = impl_->config.capture_timing_stream
        ? RendererDiagnosticsCounter() : 0;
#else
    constexpr std::uint64_t present_begin_qpc = 0;
#endif
#if defined(HS_DEVELOPMENT_TOOLS)
    RendererStreamlinePresentCount present_count;
    auto *present_observation = capture && impl_->config.capture_timing_stream ? &present_count : nullptr;
#else
    constexpr RendererStreamlinePresentCount *present_observation = nullptr;
#endif
    bool native_presented{};
    const auto presented = impl_->sdk_presentation.Present(impl_->swap_chain.Get(), owned_view.sdk_frame_identity,
        impl_->config.vsync ? 1 : 0,
        (!impl_->config.vsync && (impl_->swap_chain_flags & DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING))
            ? DXGI_PRESENT_ALLOW_TEARING : 0, native_presented, present_observation);
    impl_->native_input_phase = NativeInputPhase::Idle;
    if (native_presented)
        frame_result.presented_ui_packet_generation = frame_input.ui_packet_generation;
    if (!presented)
    {
        const auto device_reason = impl_->device->GetDeviceRemovedReason();
        if (FAILED(device_reason)) return impl_->CheckDevice(device_reason, "SDK Present");
        return presented;
    }
    frame.auto_fg_cadence_pending = impl_->auto_fg_cadence_tracking;
    if (frame.auto_fg_cadence_pending)
    {
        LARGE_INTEGER frequency{};
        frame.auto_fg_cadence_submit_qpc = submit_qpc;
        frame.auto_fg_cadence_sequence = ++impl_->auto_fg_cadence_sequence;
        frame.auto_fg_cadence_qpc_frequency = QueryPerformanceFrequency(&frequency) && frequency.QuadPart > 0
            ? static_cast<std::uint64_t>(frequency.QuadPart) : 0;
        frame.auto_fg_cadence_validation = impl_->config.validation;
        frame.auto_fg_cadence_gpu_validation = impl_->config.gpu_validation;
    }

    cpu_timings.present_us = stage_clock.Stage();
#if defined(HS_DEVELOPMENT_TOOLS)
    if (impl_->config.capture_timing_stream)
        impl_->diagnostics.RecordRenderedFrame(frame.submitted_frame_id, submit_qpc, present_begin_qpc,
            RendererDiagnosticsCounter(), frame.cpu_qpc_frequency, LastQueueStats(), impl_->DiagnosticsMemory(),
            impl_->config.validation, impl_->config.gpu_validation, view_input.id.value);
#endif
    frame_result.frame = owned_view.frame_number;
    frame_result.rendered_tick = snapshot.header.tick;
#if defined(HS_DEVELOPMENT_TOOLS)
    frame_result.capture_mouse = show_devtools && ImGui::GetIO().WantCaptureMouse;
    frame_result.capture_keyboard = show_devtools && ImGui::GetIO().WantCaptureKeyboard;
#endif
    frame_result.debug_command = devtools_command.command;
    frame_result.debug_value = devtools_command.value;
    frame_result.debug_secondary = devtools_command.secondary;
#if defined(HS_DEVELOPMENT_TOOLS)
    frame_result.preview = preview_edit;
#endif
    frame_result.identity = {snapshot.header.tick, impl_->active_render_package_id,
        view_input.id, owned_view.sdk_frame_identity.presentation_id, 0, false};
    if (impl_->streamline_session)
        if (const auto token = impl_->streamline_session->NativeFrameToken(owned_view.sdk_frame_identity))
        {
            frame_result.identity.provider_token = *token;
            frame_result.identity.provider_token_known = true;
        }
    impl_->previous_ribbon_eye = ribbon_eye;
#if defined(HS_DEVELOPMENT_TOOLS)
    if (auto collected = impl_->CountValidationErrors(); !collected) return collected;
#endif
    cpu_timings.diagnostics_us = stage_clock.Stage();
    // Current CPU records and graph callbacks can borrow saved logical-token
    // arrays during graph recording and synchronous completion. Publish or
    // evict a cold layout only after successful submission and presentation.
    if (!restored_graph && pending_graph_layout.handle)
    {
        auto layout_slot = std::ranges::find_if(impl_->graph_layouts, [&](const auto &layout) {
            return layout.handle == pending_graph_layout.handle && layout.early == pending_graph_layout.early;
        });
        if (layout_slot == impl_->graph_layouts.end())
            layout_slot = std::ranges::min_element(impl_->graph_layouts,
                {}, &FrameGraphLayout::last_used);
        pending_graph_layout.last_used = ++impl_->graph_layout_use_serial;
        *layout_slot = std::move(pending_graph_layout);
    }
    else if (restored_graph) source_candidate->last_used = ++impl_->graph_layout_use_serial;
#if defined(HS_DEVELOPMENT_TOOLS)
    if (capture)
    {
        capture->typed_vfx_ground_count = typed_vfx.ground_ring_count + typed_vfx.ground_add_count;
        capture->typed_vfx_flash_count = flash_count;
        capture->typed_vfx_mesh_count = typed_vfx.owner_mesh_count;
        capture->typed_vfx_fresnel_count = static_cast<std::uint32_t>(fresnel_draws.size());
        capture->typed_vfx_ribbon_count = static_cast<std::uint32_t>(ribbon_outputs.size());
        capture->typed_vfx_ribbon_dropped = impl_->ribbon_state.DroppedSources();
        capture->typed_vfx_light_count = static_cast<std::uint32_t>(transient_light_ids.size());
        capture->typed_vfx_distortion_count = distortion_count;
        capture->typed_vfx_decal_count = constants->vfx_decal_count.x;
        capture->typed_vfx_volume_count = volumetric_outputs.constant_resource
            ? static_cast<UINT>(active_hero_volumes.size()) : 0u;
        capture->cpu_timings = cpu_timings;
        capture->streamline_present = present_count;
    }
#else
    (void)capture;
#endif
    return Result::Success();
}


} // namespace hs
