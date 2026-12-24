#include "renderer_frame_post.hpp"

#include "renderer_frame_stages.hpp"
#include "renderer_post_subgraphs.hpp"


#if defined(HS_DEVELOPMENT_TOOLS)
#include <imgui.h>
#include <imgui_impl_dx12.h>
#include <imgui_impl_win32.h>
#endif

#include <algorithm>
#include <cfloat>
#include <cmath>

namespace hs
{
DirectX::XMFLOAT2 ViewJitter(std::uint64_t frame_number, std::uint32_t render_width,
    std::uint32_t render_height, bool temporal) noexcept
{
    if (!temporal) return {};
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
    const auto index = 1u + frame_number % kNativeJitterPhaseCount;
    return {(halton(index, 2) - 0.5f) * 2.0f / static_cast<float>(render_width),
            (0.5f - halton(index, 3)) * 2.0f / static_cast<float>(render_height)};
}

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

#if defined(HS_DEVELOPMENT_TOOLS)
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

TranslucencyCoverage ResolveTranslucencyCoverage(const TranslucencyCoverageInputs &inputs)
{
    TranslucencyCoverage coverage;
    for (auto &source : coverage.source_visible) source.fill(true);
    std::size_t water_candidate_count{}, slime_candidate_count{};
    for (const auto &draw : inputs.draws)
    {
        if (draw.bucket >= kEnvironmentVisibilityBucketCount || EnvironmentBucketLod(draw.bucket) == 0)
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
        if (draw.bucket < kEnvironmentVisibilityBucketCount && EnvironmentBucketLod(draw.bucket) != 0) continue;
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
                    inputs.environment_radii[EnvironmentBucketOrdinal(draw.bucket)] * scale};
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

Result AddReconstructionPasses(const FrameSetup &setup, const FrameHistory &history, const FrameCamera &camera,
    const FrameConstants &constants, const FrameDescriptors &descriptors, const FrameTranslucency &translucency,
    FramePost &post, const FrameVersions &versions, PendingFrameEffects &pending_effects,
    const FrameSubmission &submission)
{
    auto &renderer = setup.renderer;
    auto &owned_view = setup.owned_view;
    const auto frame_slot = setup.frame_slot;
    const auto &view_heaps = descriptors.heaps;
    const auto &graph_completed = submission.completed;
    auto &hero_outputs = translucency.outputs;
    auto &reconstruction_outputs = post.reconstructed;
    auto &screen_overlay_outputs = post.screen_overlay;
    const auto reconstruction_guide = [&](ResourceVersion version) {
        return ReconstructionGuideResource{version, version.resource
            ? static_cast<ID3D12Resource *>(renderer.graph.Resolve(version.resource)) : nullptr};
    };
    if (post.reconstruction)
    {
        ReconstructionGuidesConstants guides_constants;
        guides_constants.inverse_unjittered_view_projection = constants.inverse_unjittered_view_projection;
        guides_constants.previous_unjittered_view_projection = constants.previous_unjittered_view_projection;
        guides_constants.camera_origin = {camera.position.x, camera.position.y,
            camera.position.z, 0};
        guides_constants.jitter_uv = constants.surface_jitter_uv;
        guides_constants.frame_info.x = owned_view.temporal_history_valid ? 1u : 0u;
        ReconstructionGuidesInputs guides_inputs;
        guides_inputs.depth = reconstruction_guide(versions.depth);
        guides_inputs.motion = reconstruction_guide(versions.gbuffer_motion);
        guides_inputs.metadata = reconstruction_guide(versions.gbuffer_metadata);
        guides_inputs.surface_history = reconstruction_guide(versions.gbuffer_surface_history);
        guides_inputs.composite_hdr = reconstruction_guide(versions.composite_hdr);
        guides_inputs.opaque_hdr = reconstruction_guide(versions.hdr);
        guides_inputs.exposure = reconstruction_guide(versions.exposure);
        guides_inputs.transparency_revealage = reconstruction_guide(versions.oit_revealage);
        guides_inputs.render_active = owned_view.state.render_active; guides_inputs.frame_slot = frame_slot;
        guides_inputs.completed = graph_completed; guides_inputs.reset_history = !owned_view.temporal_history_valid || history.new_session;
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
        const auto registered_reconstruction = owned_view.reconstruction_guides.Register(renderer.graph, guides_inputs,
                guides_constants, sdk_frame, execute_reconstruction,
                owned_view.reconstruction_plan.effective_provider.value, reconstruction_outputs);
        if (!registered_reconstruction) return registered_reconstruction;
        pending_effects.reconstruction = true;
    }
    if (post.reconstruction)
    {
        const auto output_descriptor = FrameCpuDescriptor(view_heaps, kTemporalTextureDescriptorOffset + 1);
        renderer.device->CopyDescriptorsSimple(1, output_descriptor, reconstruction_outputs.pre_exposed_srv,
            D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
        if (!renderer.config.bloom)
            post.tone_map_input = WriteAlternateTextureTable(view_heaps, kToneMapInputDescriptorOffset,
                reconstruction_outputs.pre_exposed_resource);
    }
    return Result::Success();
}

Result AddPostPasses(const FrameSetup &setup, const FrameTimings &timings, const FrameHistory &history,
    const FrameCamera &camera, const FrameConstants &constants, const FrameDescriptors &descriptors,
    const FrameTranslucency &translucency, FramePost &post, const FrameUi &ui, FrameVersions &versions,
    PendingFrameEffects &pending_effects, const FrameSubmission &submission)
{
    auto &renderer = setup.renderer;
    auto &owned_view = setup.owned_view;
    const auto frame_slot = setup.frame_slot;
    const auto &view_bindings = descriptors.bindings;
    const auto &view_heaps = descriptors.heaps;
    const auto &graph_completed = submission.completed;
    auto &hero_outputs = translucency.outputs;
    auto &reconstruction_outputs = post.reconstructed;
    auto &screen_overlay_outputs = post.screen_overlay;
    const auto tone_map_output_rtv = post.fxaa_identity
        ? descriptors.RenderTarget(kViewRtvOffset + 1) : descriptors.RenderTarget(kPostARtv);
    auto output_bindings = view_bindings;
    output_bindings.viewport = descriptors.output_viewport;
    output_bindings.scissor = descriptors.output_scissor;
    PostPassCallbacks post_callbacks;
    post_callbacks[0] = [&renderer, &owned_view, &view_bindings, &descriptors, output_bindings](RenderPassContext &context) {
        auto *list = static_cast<ID3D12GraphicsCommandList *>(context.NativeCommandList());
        BindGraphics(list, output_bindings);
        if (!owned_view.view_targets_initialized)
        {
            constexpr float clear[] = {0, 0, 0, 0};
            list->ClearRenderTargetView(descriptors.RenderTarget(kTemporalRtvOffset + descriptors.temporal_write_index), clear, 0, nullptr);
        }
        DrawFullscreen(list, renderer.temporal_pipeline.Get(), descriptors.RenderTarget(kTemporalRtvOffset + descriptors.temporal_write_index), view_bindings.tables.texture);
    };
    post_callbacks[1] = [&renderer, &view_bindings, &descriptors, &post](RenderPassContext &context) {
        DrawBloomStep(static_cast<ID3D12GraphicsCommandList *>(context.NativeCommandList()), view_bindings,
            renderer.bloom_extract_pipeline.Get(), descriptors.RenderTarget(kBloomRtvOffset), post.half_width, post.half_height);
    };
    post_callbacks[2] = [&renderer, &view_bindings, &descriptors, &post](RenderPassContext &context) {
        DrawBloomStep(static_cast<ID3D12GraphicsCommandList *>(context.NativeCommandList()), view_bindings,
            renderer.bloom_downsample_pipeline.Get(), descriptors.RenderTarget(kBloomRtvOffset + 1), post.quarter_width, post.quarter_height);
    };
    post_callbacks[3] = [&renderer, &view_bindings, &descriptors, &post](RenderPassContext &context) {
        DrawBloomStep(static_cast<ID3D12GraphicsCommandList *>(context.NativeCommandList()), view_bindings,
            renderer.bloom_upsample_pipeline.Get(), descriptors.RenderTarget(kBloomRtvOffset + 2), post.half_width, post.half_height);
    };
    post_callbacks[4] = [&renderer, &owned_view, &view_bindings, &descriptors, output_bindings](RenderPassContext &context) {
        auto *list = static_cast<ID3D12GraphicsCommandList *>(context.NativeCommandList());
        BindGraphics(list, output_bindings);
        if (!owned_view.view_targets_initialized)
        {
            constexpr float clear[] = {0, 0, 0, 0};
            list->ClearRenderTargetView(descriptors.RenderTarget(kPostBRtv), clear, 0, nullptr);
        }
        DrawFullscreen(list, renderer.bloom_pipeline.Get(), descriptors.RenderTarget(kPostBRtv), view_bindings.tables.texture);
    };
    post_callbacks[5] = [&renderer, &owned_view, &view_bindings, &descriptors, &post, output_bindings, tone_map_output_rtv](RenderPassContext &context) {
        auto *list = static_cast<ID3D12GraphicsCommandList *>(context.NativeCommandList());
        BindGraphics(list, output_bindings);
        if (!owned_view.view_targets_initialized)
        {
            constexpr float clear[]{0, 0, 0, 0};
            list->ClearRenderTargetView(tone_map_output_rtv, clear, 0, nullptr);
            if (post.fxaa_identity)
                list->ClearRenderTargetView(descriptors.RenderTarget(kPostARtv), clear, 0, nullptr);
        }
        DrawFullscreen(list, renderer.tone_map_pipeline.Get(), tone_map_output_rtv,
                                   renderer.config.bloom && !post.color_grading ? view_bindings.tables.texture : post.tone_map_input);
    };
    post_callbacks[7] = [&renderer, &owned_view, frame_slot, &screen_overlay_outputs, &descriptors, &post, output_bindings](RenderPassContext &context) {
        auto *list = static_cast<ID3D12GraphicsCommandList *>(context.NativeCommandList());
        BindGraphics(list, output_bindings);
        if (!post.fxaa_identity)
        {
            if (!owned_view.view_targets_initialized)
            {
                constexpr float clear[]{0, 0, 0, 0};
                list->ClearRenderTargetView(descriptors.RenderTarget(kViewRtvOffset + 1), clear, 0, nullptr);
            }
            DrawFullscreen(list, renderer.fxaa_pipeline.Get(), descriptors.RenderTarget(kViewRtvOffset + 1),
                                       post.fxaa_input);
        }
        if (screen_overlay_outputs.active)
            owned_view.screen_overlay.Draw(list, frame_slot, descriptors.RenderTarget(kViewRtvOffset + 1));
    };
    post_callbacks[8] = [&renderer, &view_bindings, &descriptors, output_bindings](RenderPassContext &context) {
        if (renderer.sdk_presentation.IsEnabled()) return;
        auto *list = static_cast<ID3D12GraphicsCommandList *>(context.NativeCommandList());
        BindGraphics(list, output_bindings);
        DrawFullscreen(list, renderer.ui_pipeline.Get(), descriptors.back_buffer_rtv, view_bindings.tables.texture);
    };

    PostSubgraphInputs post_inputs{
        renderer.config.bloom, versions.hdr, versions.composite_hdr,
        versions.depth, versions.gbuffer_normal, versions.gbuffer_metadata,
        versions.gbuffer_motion, versions.gbuffer_surface_history, versions.temporal_read, versions.ui,
        versions.exposure,
        reconstruction_outputs.pre_exposed,
        {hero_outputs.depth, hero_outputs.motion, hero_outputs.history,
         hero_outputs.classification, hero_outputs.metadata, versions.oit_revealage, hero_outputs.transport}};
    post_inputs.fxaa_identity = post.fxaa_identity;
    post_inputs.initialize_post_targets = !owned_view.view_targets_initialized;
#if defined(HS_DEVELOPMENT_TOOLS)
    if (ui.devtools_draw_data && !renderer.sdk_presentation.IsEnabled())
    {
        const auto record_devtools_ui = [&renderer, &descriptors, &ui](RenderPassContext &context) {
            auto *list = static_cast<ID3D12GraphicsCommandList *>(context.NativeCommandList());
            constexpr float clear[]{0, 0, 0, 0};
            const auto target = descriptors.RenderTarget(kPostARtv);
            list->ClearRenderTargetView(target, clear, 0, nullptr);
            list->OMSetRenderTargets(1, &target, FALSE, nullptr);
            ID3D12DescriptorHeap *heaps[]{renderer.imgui_heap.Get()};
            list->SetDescriptorHeaps(1, heaps);
            ImGui_ImplDX12_RenderDrawData(ui.devtools_draw_data, list);
        };
        post_inputs.devtools_ui = [&, record_devtools_ui](RenderGraphBuilder &graph, ResourceVersion previous, ResourceVersion &encoded) {
            auto pass = graph.AddPass(904, "DevTools UI", QueueHint::Direct);
            encoded = pass.Write(previous, Access::RenderTarget);
            pass.SetExecute(record_devtools_ui);
            return Result::Success();
        };
    }
#endif
    HdrPostOutputs hdr_processed;
    if (screen_overlay_outputs.active)
    {
        post_inputs.screen_overlay_alpha = screen_overlay_outputs.reactive;
        post_inputs.screen_overlay_upload = screen_overlay_outputs.upload;
        post_inputs.screen_overlay_gradient = versions.screen_overlay_gradient;
    }
    auto reconstructed_hdr_resource = post.reconstruction ? reconstruction_outputs.pre_exposed_resource
        : owned_view.targets.temporal_history[descriptors.temporal_write_index].resource.Get();
    const HdrPostInputs hdr_post_guides{
        .depth = {versions.depth, owned_view.targets.depth.resource.Get()},
        .motion = {versions.gbuffer_motion, owned_view.targets.gbuffer_motion.resource.Get()},
        .surface_history = {versions.gbuffer_surface_history, owned_view.targets.gbuffer_surface_history.resource.Get()},
        .normal = {versions.gbuffer_normal, owned_view.targets.gbuffer_normal.resource.Get()},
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
    if (renderer.config.motion_blur != GraphicsMotionBlur::Off || renderer.config.depth_of_field)
        post_inputs.pre_bloom = [&](RenderGraphBuilder &graph, ResourceVersion hdr, ResourceVersion &processed) -> Result {
            HdrPostConstants post_constants;
            post_constants.inverse_jittered_view_projection = camera.relative_inverse_view_projection;
            post_constants.lens.x = DirectX::XMVectorGetX(DirectX::XMVector3Length(DirectX::XMVectorSubtract(camera.target, camera.eye)));
            post_constants.previous_unjittered_view_projection = constants.previous_unjittered_view_projection;
            DirectX::XMStoreFloat4(&post_constants.camera_forward, camera.direction);
            post_constants.jitter_uv = constants.surface_jitter_uv;
            const float render_dt = owned_view.render_submission_time.time_since_epoch().count() == 0 ? 0.0f
                : std::chrono::duration<float>(timings.recording_start - owned_view.render_submission_time).count();
            post_constants.frame_parameters = {render_dt,
                history.view_valid && !history.new_session && render_dt > 0.0f ? 1.0f : 0.0f, 0, 0};
            auto current_inputs = hdr_post_guides;
            current_inputs.hdr = {hdr, reconstructed_hdr_resource};
            const auto registered = owned_view.hdr_post.RegisterMotionAndDoF(graph, current_inputs,
                    post_constants, hdr_processed);
            if (!registered) return registered;
            pending_effects.hdr_post = true;
            processed = hdr_processed.hdr;
            reconstructed_hdr_resource = hdr_processed.hdr_resource;
            const auto descriptor = FrameCpuDescriptor(view_heaps, kTemporalTextureDescriptorOffset + 1);
            renderer.device->CopyDescriptorsSimple(1, descriptor, hdr_processed.hdr_srv,
                D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
            return Result::Success();
        };
    if (post.color_grading)
        post_inputs.pre_tone_map = [&](RenderGraphBuilder &graph, ResourceVersion hdr, ResourceVersion &graded) -> Result {
            auto inputs = hdr_post_guides;
            inputs.hdr = {hdr, renderer.config.bloom
                ? owned_view.targets.post_b.resource.Get() : reconstructed_hdr_resource};
            inputs.sharpening = renderer.config.bloom ? 0.0f : renderer.config.sharpening;
            HdrPostOutputs output;
            const auto registered = owned_view.hdr_post.RegisterGrade(graph, inputs, output);
            if (!registered) return registered;
            pending_effects.hdr_post = true;
            graded = output.hdr;
            post.tone_map_input = WriteAlternateTextureTable(view_heaps, kToneMapInputDescriptorOffset, output.hdr_resource);
            return Result::Success();
        };
    const PostSubgraphTargets post_targets{
        versions.temporal_write, versions.bloom_half, versions.bloom_quarter,
        versions.bloom_half_combined, versions.post_a, versions.post_b, versions.back_buffer,
        versions.display_linear};
    PostSubgraphOutputs post_outputs;
    const auto built_post = BuildPostSubgraphs(renderer.graph, post_inputs, post_targets,
            std::move(post_callbacks), post_outputs);
    if (!built_post) return built_post;
    versions.temporal_write = post_outputs.temporal;
    versions.bloom_half = post_outputs.bloom_half;
    versions.bloom_quarter = post_outputs.bloom_quarter;
    versions.bloom_half_combined = post_outputs.bloom_half_combined;
    versions.post_a = post_outputs.post_a;
    versions.post_b = post_outputs.post_b;
    versions.back_buffer = post_outputs.back_buffer;
    versions.display_linear = post_outputs.display_linear;
    return Result::Success();
}

Result AddSdkPresentationPasses(const FrameSetup &setup, const FrameTranslucency &translucency,
    const FramePost &post, const FrameUi &ui, FrameVersions &versions, PendingFrameEffects &pending_effects,
    const FrameSubmission &submission)
{
    auto &renderer = setup.renderer;
    auto &owned_view = setup.owned_view;
    const auto frame_slot = setup.frame_slot;
    auto &ui_texture = owned_view.ui.textures[frame_slot];
    const auto &graph_completed = submission.completed;
    auto &hero_outputs = translucency.outputs;
    auto &reconstruction_outputs = post.reconstructed;
    PresentationGuidesInputs input;
    input.display_linear = {versions.display_linear, owned_view.targets.display_linear.resource.Get()};
    input.encoded_ui = {versions.ui, ui_texture.resource.Get()};
    input.depth = post.reconstruction
        ? PresentationGuideResource{reconstruction_outputs.depth, reconstruction_outputs.depth_resource}
        : PresentationGuideResource{versions.depth, owned_view.targets.depth.resource.Get()};
    input.motion = post.reconstruction
        ? PresentationGuideResource{reconstruction_outputs.motion, reconstruction_outputs.motion_resource}
        : PresentationGuideResource{versions.gbuffer_motion, owned_view.targets.gbuffer_motion.resource.Get()};
    input.motion_contains_sky = post.reconstruction;
    input.transparent_guides_enabled = !post.reconstruction && pending_effects.transparency;
    input.transparent_depth = {hero_outputs.depth, hero_outputs.depth_resource};
    input.transparent_motion = {hero_outputs.motion, hero_outputs.motion_resource};
    input.transparent_classification = {hero_outputs.classification, hero_outputs.classification_resource};
    input.transparent_metadata = {hero_outputs.metadata, hero_outputs.metadata_resource};
    input.camera = owned_view.sdk_camera; input.render_active = owned_view.state.render_active;
    input.frame_slot = frame_slot; input.completed = graph_completed;
    input.paper_white_nits = owned_view.display_state.paper_white_nits;
    input.peak_nits = owned_view.display_state.peak_nits;
#if defined(HS_DEVELOPMENT_TOOLS)
    if (renderer.config.devtools_visible)
        input.draw_devtools = [&renderer, &ui](ID3D12GraphicsCommandList *list) -> Result {
            ID3D12DescriptorHeap *heaps[]{renderer.imgui_heap.Get()}; list->SetDescriptorHeaps(1, heaps);
            ImGui_ImplDX12_RenderDrawData(ui.devtools_draw_data, list);
            return Result::Success();
        };
#endif
    if (!submission.presentation_inputs_reusable)
        return Result::Failure(ErrorCode::InvalidState, "hs_renderer_d3d12",
            "Presentation inputs were not released by the SDK before guide registration.");
    PresentationGuidesOutputs output;
    const auto registered_presentation = renderer.presentation_guides.Register(renderer.graph, *submission.presentation_inputs_reusable, input, output,
            900, 901, 902);
    if (!registered_presentation) return registered_presentation;
    pending_effects.presentation = true;
    const auto source = renderer.sdk_presentation.PresentationOwner() == SdkPresentationOwner::Fsr
        ? output.hudless : output.composite;
    auto copy = renderer.graph.AddPass(903, "SDK Backbuffer Copy",
        QueueHint::Direct);
    copy.Read(source.version, Access::CopySource);
    versions.back_buffer = copy.Write(versions.back_buffer, Access::CopyDest);
    copy.SetExecute([source, destination = renderer.back_buffers[setup.output_index]](RenderPassContext &context) {
        static_cast<ID3D12GraphicsCommandList *>(context.NativeCommandList())->CopyResource(destination.Get(), source.resource);
    });
    SdkPresentationFrame packet;
    packet.identity = owned_view.sdk_frame_identity; packet.camera = owned_view.sdk_camera;
    packet.minimum_luminance = owned_view.display_state.min_luminance_nits;
    if (reconstruction_outputs.owner) packet.backing_allocation_owners.push_back(reconstruction_outputs.owner);
    const PresentationGuideResource presented_buffer{
        versions.back_buffer, renderer.back_buffers[setup.output_index].Get()};
    const auto tagged = renderer.presentation_guides.RegisterTagPass(renderer.graph, output,
            presented_buffer, packet, renderer.sdk_presentation, 904);
    if (!tagged) return tagged;
    return Result::Success();
}
}
