#include "renderer_frame_post.hpp"

#include "vfx_ribbon_gpu.hpp"

#if defined(HS_DEVELOPMENT_TOOLS)
#include <imgui.h>
#include <imgui_impl_dx12.h>
#include <imgui_impl_win32.h>
#endif

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <optional>

namespace hs
{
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
} // namespace hs
