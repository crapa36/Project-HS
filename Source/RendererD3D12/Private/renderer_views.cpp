#include "renderer_impl.hpp"
#include <hs/render_data/render_package.hpp>
#include <tuple>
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

auto HeroKey(const VfxVolumeIdentity &i)
{return std::tie(i.effect_id,i.source_id,i.source_index,i.output_index,i.effect_handle,i.event_sequence,i.owner_id,i.episode_generation);}
bool Affine(const DirectX::XMFLOAT4X4 &m)
{
    const auto matrix = DirectX::XMLoadFloat4x4(&m);
    const float determinant=DirectX::XMVectorGetX(DirectX::XMMatrixDeterminant(matrix));
    return !DirectX::XMMatrixIsNaN(matrix)&&!DirectX::XMMatrixIsInfinite(matrix)&&std::isfinite(determinant)&&determinant!=0&&m._14==0&&m._24==0&&m._34==0&&m._44==1;
}

Result PrepareVfxHeroVolumes(VfxVolumeInputs inputs, std::uint32_t gradient_rows, PreparedVfxHeroVolumes &states)
{
    states.clear();
    states.reserve(inputs.size());
    for(const auto &input:inputs)
    {
        if (input.gradient_row >= gradient_rows)
            return Result::Failure(ErrorCode::InvalidArgument,"hs_renderer_volumetrics","Hero volume output references a row outside the actual resident authored gradient LUT.");
        const auto &id=input.identity;VolumetricHeroState state{};state.identity=id;
        std::memcpy(&state.gpu.world_to_local,input.world_to_local.data(),sizeof(state.gpu.world_to_local));
        DirectX::XMFLOAT4X4 localToWorld;std::memcpy(&localToWorld,input.local_to_world.data(),sizeof(localToWorld));
        const auto &albedo=input.scattering_albedo;const auto &emission=input.emission;
        const bool crown=input.shape==VfxVolumeShape::BoundedCrown;
        if(!id.effect_id||!id.effect_handle||!id.source_id||bool(id.owner_id)==bool(id.event_sequence)||
           !Affine(state.gpu.world_to_local)||!Affine(localToWorld)||input.minimum_quality!=2||
           input.steps!=(crown?18u:12u)||std::uint32_t(input.shape)>std::uint32_t(VfxVolumeShape::BoundedCrown)||
           input.noise!=(crown?VfxVolumeNoise::None:VfxVolumeNoise::Fbm3D)||input.half_resolution>1||
           !std::isfinite(input.elapsed_seconds)||input.elapsed_seconds<0||!std::isfinite(input.source_age)||input.source_age<0||input.source_age>1||
           !std::isfinite(input.source_envelope)||input.source_envelope<0||input.source_envelope>1||
           !std::isfinite(input.density)||input.density<0||!std::isfinite(input.alpha)||input.alpha<0||input.alpha>1||
           !std::isfinite(input.extinction)||input.extinction<0||!std::isfinite(input.anisotropy)||std::abs(input.anisotropy)>=1||
           !std::isfinite(albedo.x)||!std::isfinite(albedo.y)||!std::isfinite(albedo.z)||albedo.x<0||albedo.y<0||albedo.z<0||albedo.x>1||albedo.y>1||albedo.z>1||
           !std::isfinite(emission.x)||!std::isfinite(emission.y)||!std::isfinite(emission.z)||emission.x<0||emission.y<0||emission.z<0)
            return Result::Failure(ErrorCode::InvalidArgument,"hs_renderer_volumetrics","Hero volume requires its exact event/owner identity, authored shape/sample budget, finite affine bounds and valid optical/appearance coefficients.");
        const float density=input.density*input.alpha*input.source_envelope;
        if(!std::isfinite(density)||!std::isfinite(density*input.extinction)||
           !std::isfinite(density*emission.x)||!std::isfinite(density*emission.y)||!std::isfinite(density*emission.z))
            return Result::Failure(ErrorCode::InvalidArgument,"hs_renderer_volumetrics","Hero volume density or raw HDR source overflowed.");
        DirectX::XMFLOAT4X4 product;
        DirectX::XMStoreFloat4x4(&product,DirectX::XMLoadFloat4x4(&localToWorld)*DirectX::XMLoadFloat4x4(&state.gpu.world_to_local));
        for(UINT row=0;row<4;++row)for(UINT col=0;col<4;++col)
            if(!std::isfinite(product.m[row][col])||std::abs(product.m[row][col]-(row==col?1.0f:0.0f))>0.001f)
                return Result::Failure(ErrorCode::InvalidArgument,"hs_renderer_volumetrics","Hero volume local/world matrices are not actual mutual inverses.");
        state.bounds={input.bounds_min.x,input.bounds_min.y,input.bounds_min.z,input.bounds_max.x,input.bounds_max.y,input.bounds_max.z};
        for(UINT axis=0;axis<3;++axis)
        {
            const float extent=std::abs(localToWorld.m[0][axis])+std::abs(localToWorld.m[1][axis])+std::abs(localToWorld.m[2][axis]);
            const float minimum=localToWorld.m[3][axis]-extent,maximum=localToWorld.m[3][axis]+extent;
            if(!std::isfinite(state.bounds[axis])||!std::isfinite(state.bounds[axis+3])||state.bounds[axis]>=state.bounds[axis+3]||
               std::abs(state.bounds[axis]-minimum)>0.001f*std::max(1.0f,extent)||
               std::abs(state.bounds[axis+3]-maximum)>0.001f*std::max(1.0f,extent))
                return Result::Failure(ErrorCode::InvalidArgument,"hs_renderer_volumetrics","Hero shadow receiver bounds do not match the actual transformed canonical shape.");
        }
        state.gpu.optical={density,input.extinction,input.anisotropy,input.elapsed_seconds};
        state.gpu.albedo={albedo.x,albedo.y,albedo.z,input.source_age};
        state.gpu.emission={emission.x,emission.y,emission.z,float(input.gradient_row)};
        state.gpu.sampling={input.steps,UINT(input.noise),input.stable_seed,UINT(input.shape)};
        state.gpu.effect_source={UINT(id.effect_id),UINT(id.effect_id>>32),id.source_id,id.source_index};
        state.gpu.owner_event={UINT(id.owner_id),UINT(id.owner_id>>32),UINT(id.event_sequence),UINT(id.event_sequence>>32)};
        state.gpu.episode_output={UINT(id.episode_generation),UINT(id.episode_generation>>32),id.output_index,id.effect_handle};
        state.local_to_world=input.local_to_world;
        states.push_back(state);
    }
    std::sort(states.begin(),states.end(),[](const auto &a,const auto &b){return HeroKey(a.identity)<HeroKey(b.identity);});
    for(std::size_t i=1;i<states.size();++i)if(states[i-1].identity==states[i].identity)
        return Result::Failure(ErrorCode::InvalidArgument,"hs_renderer_volumetrics","A hero volume output was submitted twice with the same exact identity.");
    return Result::Success();
}

}

Result D3D12Renderer::Impl::PrepareFramePayload(const RenderPackage &frame_input, PreparedVfxHeroVolumes &hero_volumes)
{
    const auto &input = frame_input;
    const auto &batch = input.vfx.world_batch;
    if (batch.session != input.snapshots.current.header.session_id ||
        (batch.sequence == 0 && (batch.reset_particle_state ||
            !input.vfx.particle_spawns.empty() || !input.vfx.effect_lines.empty())))
        return ViewFailure("Native VFX batch must match the session and identify its emission/reset submission.");
#if defined(HS_DEVELOPMENT_TOOLS)
    if (input.devtools.delta_seconds &&
        (!std::isfinite(*input.devtools.delta_seconds) || *input.devtools.delta_seconds < 0))
        return ViewFailure("Frame delta must be finite and nonnegative.");
#endif
    if (input.vfx.fresnels.size() > 32) return ViewFailure("Too many Fresnel shell commands.");
    const auto fresnel_recipes = config.vfx_fresnel_recipes.Rows();
    for (const auto &source : input.vfx.fresnels)
        if (source.recipe_index >= fresnel_recipes.size())
            return ViewFailure("Fresnel recipe index exceeds its admitted table.");
    const auto mesh_recipes = config.vfx_mesh_recipes.Rows();
    for (const auto &source : input.vfx.meshes)
        if (source.recipe_index >= mesh_recipes.size())
            return ViewFailure("Owned mesh recipe index exceeds its admitted table.");
    prepared_scene_package.additive_flash_count = 0;
    for (const auto &source : input.vfx.flashes)
    {
        if (source.appearance.get().gradient_row >= vfx_gradient_rows)
            return ViewFailure("Flash command exceeds its resident atlas range.");
        prepared_scene_package.additive_flash_count += !source.appearance.get().oit;
    }
    for (const auto &source : input.vfx.ground)
        if (!source.geometry.GapStorageConsistent(input.vfx.ground_gap_angles.size()) ||
            source.gradient_row >= vfx_gradient_rows ||
            (source.geometry.mask_slice != 0xffffffffu && source.geometry.mask_slice >= 12))
            return ViewFailure("Ground command exceeds its gap or resident atlas range.");
    for (const auto &source : input.vfx.distortions)
        if (!source.GapStorageConsistent(input.vfx.distortion_gap_angles.size()))
            return ViewFailure("Distortion command exceeds its gap storage.");
    for (const auto &source : input.vfx.decals)
        if (source.gradient_row >= vfx_gradient_rows ||
            source.texture_slice >= (source.kind == VfxDecalKind::Fracture ? 4u : 8u) ||
            source.kind > VfxDecalKind::Organic)
            return ViewFailure("Decal command exceeds its resident atlas range.");
    for (const auto &source : input.vfx.particle_spawns)
        if (source.mesh_index > 7 ||
            (source.authored_ballistic && source.authored_gradient_row >= vfx_gradient_rows))
            return ViewFailure("Particle command exceeds its resident atlas range.");
    for (const auto &source : input.vfx.screen)
        if (source.gradient_row >= vfx_gradient_rows)
            return ViewFailure("Screen command exceeds its resident gradient atlas.");
    if (auto r = PrepareVfxHeroVolumes(input.vfx.volumes, vfx_gradient_rows, hero_volumes); !r) return r;
    std::uint64_t gaps{};
    for (const auto &ground : input.vfx.ground) gaps += ground.geometry.GapCount();
    for (const auto &distortion : input.vfx.distortions)
        if (distortion.shape == VfxDistortionShape::GappedAnnulus) gaps += distortion.GapCount();
    if (gaps > UINT32_MAX || input.vfx.ground.size() > UINT32_MAX || input.vfx.flashes.size() > UINT32_MAX || input.vfx.meshes.size() > UINT32_MAX)
        return ViewFailure("Authored VFX upload counts exceed their native index capacity.");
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
    std::string ribbon_error;
    if (!ribbon_state.ValidateFrameSources(input.vfx.ribbons.sources, ribbon_error,
            input.vfx.ribbons.outputs))
        return ViewFailure(ribbon_error);
    return Result::Success();
}

Result D3D12Renderer::Impl::ActivateView(ViewId id)
{
    const auto next = owned_views.find(id.value);
    if (next == owned_views.end() || !next->second->ready)
        return ViewFailure("View has no prepared GPU state.");
    if (id == active_view_id) return Result::Success();
    if (cluster_runtime && !next->second->cluster_view.descriptors)
        if (auto prepared = CreateClusterViewResources(next->second->cluster_view); !prepared) return prepared;
    // Per-view native reconstruction contexts retain their own history. Selecting
    // one does not mutate another view's resources or submission-slot descriptors.
    if (streamline_session)
        if (auto selected = streamline_session->SelectReconstructionViewAfterCompletion(next->second->native_viewport_id); !selected) return selected;
    if (fsr_session)
        if (auto selected = fsr_session->SelectReconstructionViewAfterCompletion(next->second->native_viewport_id); !selected) return selected;
    active_view_id = id;
    active_view_role = next->second->role;
    active_native_viewport_id = next->second->native_viewport_id;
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


} // namespace hs
