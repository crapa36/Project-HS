#include "renderer_impl.hpp"
#include <hs/render_data/render_package.hpp>
#include "renderer_reconstruction.hpp"
#include "renderer_named_animation.hpp"
#include "renderer_entity_surface.hpp"

namespace hs
{
namespace
{
Result ViewFailure(std::string_view message)
{
    return Result::Failure(ErrorCode::InvalidArgument, "hs_render_view", std::string(message));
}

}

Result D3D12Renderer::Impl::PrepareFramePayload(const RenderPackage &input)
{
#if defined(HS_DEVELOPMENT_TOOLS)
    if (input.devtools.delta_seconds &&
        (!std::isfinite(*input.devtools.delta_seconds) || *input.devtools.delta_seconds < 0))
        return ViewFailure("Frame delta must be finite and nonnegative.");
#endif
    for (const auto &source : input.vfx.screen)
        if (source.gradient_row >= vfx_gradient_rows)
            return ViewFailure("Screen command exceeds its resident gradient atlas.");
    const auto &snapshot = input.snapshots.current;
    const auto &static_scene = snapshot.static_scene;
    const auto render_instances = snapshot.instances;
    auto &prepared_instances = prepared_scene_package.instances;
    prepared_instances.assign(render_instances.begin(), render_instances.end());
    if (!input.vfx.entity_surfaces.empty())
    {
        for (const auto &command : input.vfx.entity_surfaces)
        {
            if (!command.has_retained_instance ||
                std::ranges::any_of(prepared_instances, [&](const auto &instance) {
                    return instance.stable_id == command.render_instance_id;
                })) continue;
            const auto &instance = command.retained_instance;
            if (instance.stable_id != command.render_instance_id ||
                instance.mesh < RenderMesh::BossFiveMinute || instance.mesh > RenderMesh::BossFinal ||
                instance.asset_id.value == 0 || instance.material_id.value == 0 ||
                (instance.animation_clip_id.value == 0 && !command.has_retained_animation_pose))
                return ViewFailure("Entity surface retention requires its actual boss mesh and captured pose.");
            prepared_instances.push_back(instance);
        }
    }
    const auto render_instance_count = prepared_instances.size();
    if (render_instance_count > UINT32_MAX / 12u) return ViewFailure("Dynamic visibility output index overflow.");
    if (auto r = prepared_scene_package.entity_surfaces.Build(
            input.vfx.entity_surfaces, prepared_instances); !r) return r;
    const auto prepare_animation = [&](const RenderInstance &instance) -> Result {
        if (!instance.animation_clip_id.value) return Result::Success();
        if (instance.mesh != RenderMesh::Archer)
            return ViewFailure("Explicit named animation requires a loaded skeleton-bound character extension.");
        const auto key = MakeRenderPoseSampleKey(instance, nullptr);
        if (std::ranges::any_of(prepared_archer_palettes,
                [&](const auto &entry) { return entry.key == key; })) return Result::Success();
        auto &prepared = prepared_archer_palettes.emplace_back();
        prepared.key = key;
        const auto sampled = archer_compiled_animation
            ? SampleNamedCharacterAnimation(*archer_compiled_animation, archer_named_packed_transforms, instance,
                std::span(prepared.bones.data(), archer_bone_count))
            : SampleNamedCharacterAnimation(archer_named_animations, instance, std::span(prepared.bones.data(), archer_bone_count));
        return sampled;
    };
    for (const auto &instance : prepared_instances)
        if (auto r = prepare_animation(instance); !r) return r;
    if (static_scene && (!static_gpu_scene || static_gpu_scene->source != static_scene))
    {
        if (!static_scene->content_generation_id.empty() &&
            static_scene->content_generation_id != resource_generation_id)
            return ViewFailure("Scene generation must match the resident GPU asset generation.");
        std::uint64_t output_count{};
        for (const auto &instance : static_scene->instances)
        {
            const bool environment = render_data::IsEnvironmentMesh(instance.mesh);
            if (!environment && instance.mesh != RenderMesh::Ground && instance.mesh != RenderMesh::DirtPatch)
                return ViewFailure("Unsupported mesh in static scene.");
            output_count += environment ? 3u : 1u;
        }
        if (output_count > UINT32_MAX / 4u) return ViewFailure("Static visibility output index overflow.");
        const auto keys = static_scene->static_keys;
        if (keys.size() != static_scene->instances.size() ||
            !std::ranges::is_sorted(keys, {}, &RenderSceneInstanceKey::stable_id) ||
            std::adjacent_find(keys.begin(), keys.end()) != keys.end())
            return ViewFailure("Static scene does not carry complete unique prepared identities.");
        for (const auto &instance : static_scene->instances)
            if (instance.stable_id && !std::ranges::binary_search(
                    keys, instance.stable_id, {}, &RenderSceneInstanceKey::stable_id))
                return ViewFailure("Static scene identity does not match its prepared owner.");
    }
    return Result::Success();
}

RenderViewInput D3D12Renderer::MainViewInput(const CameraView &source) const
{
    const auto &camera = source;
    const auto yaw_degrees = camera.yaw_degrees;
    const auto pitch_degrees = camera.pitch_degrees;
    const auto distance = camera.distance;
    const auto target_height = camera.target.y;
    const auto yaw = DirectX::XMConvertToRadians(yaw_degrees);
    const auto pitch = DirectX::XMConvertToRadians(pitch_degrees);
    const auto direction = DirectX::XMVector3Normalize(DirectX::XMVectorSet(
        std::cos(pitch) * std::sin(yaw), -std::sin(pitch), std::cos(pitch) * std::cos(yaw), 0));
    const auto target = DirectX::XMVectorSet(camera.target.x, target_height,
        camera.target.z, 1);
    DirectX::XMFLOAT3 position{};
    DirectX::XMStoreFloat3(&position, DirectX::XMVectorSubtract(target, DirectX::XMVectorScale(direction, distance)));
    RenderViewInput input;
    input.id = kMainRenderViewId;
    input.camera.position = {position.x, position.y, position.z};
    input.camera.target = {camera.target.x, target_height, camera.target.z};
    input.camera.vertical_fov_degrees = camera.vertical_fov_degrees;
    const auto &main_owner = *impl_->owned_views.at(kMainRenderViewId.value);
    input.output_extent = {main_owner.width, main_owner.height};
    input.render_capacity = main_owner.state.render_capacity;
    input.render_active = main_owner.state.render_active;
    return input;
}


}
