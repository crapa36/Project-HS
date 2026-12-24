#include "render_thread_diagnostics.hpp"

#include "frame_performance_schema.hpp"
#include "renderer_settings_projection.hpp"
#include "vfx_typed_frame_adapter.hpp"

#include <hs/asset_manifest/selected_generation.hpp>
#include <hs/core/fixed_step_clock.hpp>

#include <Windows.h>
#include <algorithm>
#include <format>
#include <ranges>

namespace hs::runtime_detail
{
namespace
{

Result WriteRendererStartup(const std::filesystem::path &path, double initialize_us, double audio_startup_us,
    bool succeeded, const RendererStartupTimings &timings,
    const RendererPsoCacheStats &cache)
{
    std::uint64_t step_ns{};
    for (const auto &sample : timings.steps) step_ns += sample.nanoseconds;
    std::string text = std::format(
        "{{\"initialize_us\":{},\"audio_startup_us\":{},\"succeeded\":{},\"detail_available\":{},"
        "\"completed\":{},\"begin_qpc\":{},\"end_qpc\":{},\"qpc_frequency\":{},"
        "\"initialize_ns\":{},\"step_wall_ns\":{},\"unclassified_wall_ns\":{},\"steps\":{{",
        initialize_us, audio_startup_us, succeeded, timings.captured, timings.completed,
        timings.begin_qpc, timings.end_qpc, timings.qpc_frequency, timings.total_ns,
        step_ns, timings.total_ns >= step_ns ? timings.total_ns - step_ns : 0);
    const auto append_samples = [&](const auto &names, const auto &samples) {
        for (std::size_t index = 0; index < names.size(); ++index)
        {
            if (index) text += ',';
            text += std::format("\"{}\":{{\"ns\":{},\"calls\":{}}}", names[index],
                samples[index].nanoseconds, samples[index].calls);
        }
    };
    append_samples(kRendererStartupStepNames, timings.steps);
    text += "},\"nested_operations\":{";
    append_samples(kRendererStartupOperationNames, timings.operations);
    text += std::format(
        "}},\"pso_at_initialize_return\":{{\"capture_timings\":{},\"hits\":{},\"misses\":{},"
        "\"native_creates\":{},\"loaded_bytes\":{},\"key_build_ns\":{},\"key_build_max_ns\":{},"
        "\"library_load_ns\":{},\"library_load_max_ns\":{},\"native_create_ns\":{},\"native_create_max_ns\":{},"
        "\"library_store_ns\":{},\"library_store_max_ns\":{},\"serialize_ns\":{},\"cache_write_ns\":{},"
        "\"mutex_wait_ns\":{},\"mutex_wait_max_ns\":{}}},",
        cache.capture_timings, cache.hits, cache.misses, cache.native_creates, cache.loaded_bytes,
        cache.key_build_ns, cache.key_build_max_ns, cache.library_load_ns, cache.library_load_max_ns,
        cache.native_create_ns, cache.native_create_max_ns, cache.library_store_ns, cache.library_store_max_ns,
        cache.serialize_ns, cache.cache_write_ns, cache.mutex_wait_ns, cache.mutex_wait_max_ns);
    text += "\"semantics\":\"wall ns; steps are sequential synchronous call intervals; nested operations and PSO intervals overlap steps and each other; do not sum with steps\","
        "\"read_coverage\":\"ReadBinary checked whole-file read plus local-probe and atlas reads; includes bounds/open/host allocation\","
        "\"hash_coverage\":\"explicit local-probe SHA256 only; package-internal validation/hash remains in decode; Runtime Generation verification precedes this Initialize\","
        "\"leaf_coverage\":\"character/environment decoders and geometry preparation; monster palette adoption and named animation decode; Impl allocation plus probe allocation; canonical/asset descriptors; host packing; utility submit and completion admission\","
        "\"leaf_limits\":\"other native service allocations/decoders remain inside their named step; async-worker internal work is not propagated into thread-local leaf samples; GPU/driver busy time unavailable\","
        "\"gpu_wait_semantics\":\"completion_admission includes fence setup/queue drain; gpu_fence_wait is only actual WaitForSingleObject calls; neither is GPU elapsed\","
        "\"native_device_internal_ns\":null,\"process_cold\":null,\"disk_cache_state\":\"unobserved\","
        "\"native_pipeline_cache_state\":\"observe loaded_bytes/hits/misses; cold/warm not forced or inferred\"}\n";
    std::ofstream stream(path, std::ios::binary | std::ios::trunc);
    stream.write(text.data(), static_cast<std::streamsize>(text.size()));
    stream.close();
    return stream ? Result::Success() : Result::Failure(ErrorCode::InvalidState, "hs_runtime",
        "Could not write renderer initialization diagnostics.");
}

bool ReadRenderThreadCpuTicks(std::uint64_t &ticks) noexcept
{
    FILETIME created{}, exited{}, kernel{}, user{};
    if (!GetThreadTimes(GetCurrentThread(), &created, &exited, &kernel, &user)) return false;
    ticks = (static_cast<std::uint64_t>(kernel.dwHighDateTime) << 32 | kernel.dwLowDateTime) +
        (static_cast<std::uint64_t>(user.dwHighDateTime) << 32 | user.dwLowDateTime);
    return true;
}

}

RenderThreadDiagnostics::RenderThreadDiagnostics(RenderThreadContext &context)
    : context_(context),
      devtools_visible_(!context.config.smoke && context.config.skill_vfx_capture >= kCombatSkillCount)
{
    preview_edit_.enabled = context.config.character_preview;
}

void RenderThreadDiagnostics::Configure(RendererConfig &renderer) const
{
    const auto &config = context_.config;
    renderer.warp = config.warp;
    renderer.validation = context_.validation_enabled;
    renderer.gpu_validation = config.gpu_validation;
    renderer.capture_timing_stream = config.capture_diagnostics;
    renderer.capture_gpu_timings = config.capture_gpu_timings;
    renderer.capture_translucency_diagnostics = config.capture_translucency_diagnostics;
    renderer.translucency_diagnostics_mode = config.translucency_diagnostics_mode;
    renderer.devtools_visible = devtools_visible_;
    renderer.barrier_mode = config.barrier_mode;
    renderer.artifact_directory = context_.artifact_directory;
    if (const auto &generation = context_.prepared_content.generation)
    {
        renderer.product_paths = generation->product_paths;
        renderer.product_digests = generation->product_digests;
    }
}

void RenderThreadDiagnostics::BeginRendererStartup()
{
    if (context_.capture_clock) startup_begin_ = context_.capture_clock();
}

void RenderThreadDiagnostics::EndRendererStartup(const D3D12Renderer &renderer, bool succeeded)
{
    if (!context_.capture_clock) return;
    const auto startup_ticks = PerformanceLogState::ElapsedTicks(startup_begin_, context_.capture_clock());
    if (auto written = WriteRendererStartup(context_.artifact_directory / "renderer_startup.json",
            startup_ticks * context_.capture_microseconds,
            context_.audio_startup_ticks * context_.capture_microseconds, succeeded,
            renderer.GetStartupTimings(), renderer.GetPipelineCacheStats()); !written)
        Fail(written);
}

void RenderThreadDiagnostics::OpenLogs()
{
    if (context_.config.capture_translucency_diagnostics)
    {
        hero_lines_ = std::make_unique<TranslucencyDiagnosticsLog>(context_.artifact_directory);
        if (hero_lines_->Failed()) Fail(Result::Failure(ErrorCode::InvalidState, "hs_runtime", "Could not initialize isolated Hero work capture."));
    }
    if (!context_.config.capture_diagnostics) return;
    status_started_ = WriteStatus("{\"complete\":false,\"reason\":\"running\"}\n");
    if (!status_started_)
        Fail(Result::Failure(ErrorCode::InvalidState, "hs_runtime", "Could not initialize diagnostic status."));
    graphics_settings_file_.open(context_.artifact_directory / "graphics_settings.csv", std::ios::binary);
    if (!graphics_settings_file_)
        Fail(Result::Failure(ErrorCode::InvalidState, "hs_runtime",
            "Could not initialize graphics settings capture."));
    graphics_settings_lines_.emplace(graphics_settings_file_, true,
        "config_revision,settings_generation,setting_id,key,requested,effective,requested_available,native_effective,native_reason\n");
    event_file_.open(context_.artifact_directory / "events.ndjson", std::ios::binary);
    event_lines_.emplace(event_file_, true);
    LARGE_INTEGER frequency{};
    if (!QueryPerformanceFrequency(&frequency) || frequency.QuadPart <= 0)
        Fail(Result::Failure(ErrorCode::InvalidState, "hs_runtime",
            "Could not calibrate performance capture clock."));
    else
        performance_frequency_ = static_cast<std::uint64_t>(frequency.QuadPart);
    performance_file_.open(context_.artifact_directory / "performance.csv", std::ios::binary);
    if (!performance_file_)
        Fail(Result::Failure(ErrorCode::InvalidState, "hs_runtime",
            "Could not initialize performance capture files."));
    performance_lines_.emplace(performance_file_, true,
        FramePerformanceCsvHeader() + "\n");
    if (context_.config.capture_gpu_timings)
    {
        gpu_live_file_.open(context_.artifact_directory / "gpu_live.csv", std::ios::binary);
        if (!gpu_live_file_)
            Fail(Result::Failure(ErrorCode::InvalidState, "hs_runtime",
                "Could not initialize GPU timing capture."));
        gpu_live_lines_.emplace(gpu_live_file_, true,
            "completed_frame,view_id,critical_path_ms,critical_path_valid,fence_completed,pass_id,queue,nanoseconds,measured,timestamp_frequency,begin_qpc,end_qpc,qpc_frequency,clock_calibrated,pass_name,gpu_timings_valid,cpu_qpc_frequency,cpu_record_begin_qpc,cpu_record_end_qpc,cpu_record_valid,cpu_provider_submit_begin_qpc,cpu_provider_submit_end_qpc,cpu_provider_submit_valid,frame_metric_kind,source_frame_sequence,is_generated_frame,source_ready_cadence_ms,calibration_valid,cadence_valid,gpu_backlog_proven,cadence_gap,cadence_exclusions_valid\n");
    }
}

Result RenderThreadDiagnostics::PrepareTestRoom(const D3D12Renderer &renderer)
{
    if (!context_.config.test_room) return Result::Success();
    test_room_.emplace(renderer.GetCharacterAnimationClips(), renderer.GetLegacyCharacterAnimationClips(),
                       context_.vfx_image);
    room_previous_clock_ = std::chrono::steady_clock::now();
    room_capture_session_ = std::chrono::system_clock::now().time_since_epoch().count();
    if (context_.config.test_room_capture && (*context_.config.test_room_capture == 0 ||
        *context_.config.test_room_capture > test_room_->entries.size()))
        return Result::Failure(ErrorCode::InvalidArgument, "hs_runtime",
            std::format("Test room station must be between 1 and {}.", test_room_->entries.size()));
    for (const auto &view : context_.config.capture_plan)
    {
        if (!view.effect.value) break;
        const auto station = test_room_->FindEffect(view.effect);
        if (!station) return Result::Failure(ErrorCode::InvalidArgument, "hs_runtime",
            std::format("Capture view '{}' names an effect without a test room exhibit.", view.name));
        capture_stations_.push_back(*station);
    }
    auto ground = std::make_shared<MeadowGroundQuery>();
    if (auto prepared = test_room_->PrepareGround(*ground); !prepared) return prepared;
    context_.channels.room_ground.store(std::move(ground), std::memory_order_release);
    room_labels_.clear();
    room_labels_.reserve(test_room_->entries.size());
    std::string catalog = "station,group,label,x,y,z,capture_distance,duration\n";
    std::string catalog_row;
    constexpr std::array groups{"animation", "model", "vfx"};
    std::size_t index{};
    for (const auto &entry : test_room_->entries)
    {
        auto anchor = entry.position;
        anchor.y += .15f;
        room_labels_.push_back({anchor, entry.name});
        catalog_row.clear();
        AppendCsvValues(catalog_row, ++index);
        AppendCsvText(catalog_row, groups[static_cast<std::size_t>(entry.group)]);
        AppendCsvText(catalog_row, entry.name);
        AppendCsvValues(catalog_row, entry.position.x, entry.position.y,
            entry.position.z, entry.capture_distance, entry.duration);
        catalog += catalog_row;
        catalog += '\n';
    }
    std::error_code directory_error;
    std::filesystem::create_directories(context_.artifact_directory, directory_error);
    if (directory_error)
        return Result::Failure(ErrorCode::TaskFailed, "hs_runtime", "Cannot create test room capture directory.");
    std::ofstream output(context_.artifact_directory / "test-room-catalog.csv", std::ios::binary | std::ios::trunc);
    output << catalog;
    output.close();
    if (!output)
        return Result::Failure(ErrorCode::TaskFailed, "hs_runtime", "Cannot write test room station catalog.");
    const auto title = std::format("Project HS gallery - {} simultaneous exhibits [right mouse: walk; Space: freeze; R: view; F12: capture]",
        test_room_->entries.size());
    const std::wstring wide(title.begin(), title.end());
    SetWindowTextW(context_.window.Handle(), wide.c_str());
    return Result::Success();
}

void RenderThreadDiagnostics::LogGraphicsSettings(const GraphicsSettings &graphics, std::uint64_t generation,
                                                  const SettingsApplyResult &canonical,
                                                  const GraphicsSettingsUiModel &receipt)
{
    if (!graphics_settings_lines_) return;
    std::vector<std::string> rows;
    std::string signature = std::format("{}\n", generation);
    for (const auto &descriptor : GraphicsSettingDescriptors())
    {
        const auto requested = GraphicsSettingToken(graphics, descriptor.id);
        const auto effective = canonical.actual_applied_available
            ? GraphicsSettingToken(canonical.actual_applied, descriptor.id) : std::string{};
        const auto choice = std::ranges::find_if(receipt.choices, [&](const auto &entry) {
            return entry.setting == descriptor.id && entry.token == requested;
        });
        constexpr std::array capability_settings{SettingId::ReconstructionProvider,
            SettingId::ReconstructionQuality, SettingId::FrameGenerationProvider,
            SettingId::FrameGenerationMode, SettingId::FrameGenerationMultiplier,
            SettingId::HdrMode, SettingId::LowLatency,
            SettingId::AoMode, SettingId::GiMode, SettingId::ReflectionMode, SettingId::ShadowMode,
            SettingId::AdaptiveShading};
        const bool capability_reported = std::ranges::find(capability_settings, descriptor.id) != capability_settings.end();
        const auto native = std::ranges::find(receipt.resolved, descriptor.id, &GraphicsUiStatus::setting);
        rows.push_back(std::format("{},{},{},{},{},{},{}\n",
            static_cast<unsigned>(descriptor.id), CsvField(descriptor.key),
            CsvField(requested), CsvField(effective),
            !capability_reported || choice == receipt.choices.end() ? -1 : choice->available ? 1 : 0,
            CsvField(native == receipt.resolved.end() ? std::string_view{} : native->effective),
            CsvField(native == receipt.resolved.end() ? std::string_view{} : native->reason)));
        signature += rows.back();
    }
    if (signature != graphics_config_signature_)
    {
        ++graphics_config_revision_;
        graphics_config_signature_ = std::move(signature);
        for (const auto &row : rows)
            graphics_settings_lines_->Append(std::format("{},{},{}", graphics_config_revision_,
                generation, row));
    }
}

void RenderThreadDiagnostics::LogResizeFailure(const Result &failure) const
{
    context_.log_error("resize_errors.log",
                       std::format("Recoverable display resize failed: {}\n", failure.Message()));
}

void RenderThreadDiagnostics::AppendGpuFrame(const GpuPassTimings &gpu)
{
    if (!performance_state_.AcceptGpuFrame(gpu.completed_frame_id, !gpu.passes.empty(), gpu.fence_completed)) return;
    if (!gpu.valid) ++invalid_gpu_frames_;
    gpu_live_prefix_.clear();
    AppendCsvValues(gpu_live_prefix_,
        gpu.completed_frame_id,
        gpu.view_id,
        gpu.critical_path_ms,
        static_cast<unsigned>(gpu.critical_path_valid),
        static_cast<unsigned>(gpu.fence_completed));
    gpu_live_suffix_.clear();
    AppendCsvText(gpu_live_suffix_,
        gpu.metric_kind == GpuFrameTimingKind::ReferenceGraphSpan ? "reference_graph_span" :
            gpu.metric_kind == GpuFrameTimingKind::OutputDependencyInterval ? "output_dependency_interval" :
            gpu.metric_kind == GpuFrameTimingKind::SourceOutputReady ? "source_output_ready" : "unavailable");
    AppendCsvValues(gpu_live_suffix_,
        gpu.source_frame_sequence,
        static_cast<unsigned>(gpu.generated_frame), gpu.source_ready_cadence_ms,
        static_cast<unsigned>(gpu.calibration_valid), static_cast<unsigned>(gpu.cadence_valid),
        static_cast<unsigned>(gpu.gpu_backlog_proven), static_cast<unsigned>(gpu.cadence_gap),
        static_cast<unsigned>(gpu.cadence_exclusions_valid));
    gpu_live_suffix_ += '\n';
    for (const auto &pass : gpu.passes)
    {
        gpu_live_row_ = gpu_live_prefix_;
        AppendCsvValues(gpu_live_row_,
            pass.pass_id,
            static_cast<unsigned>(pass.queue),
            pass.nanoseconds,
            static_cast<unsigned>(pass.measured),
            pass.timestamp_frequency,
            pass.begin_qpc,
            pass.end_qpc,
            pass.qpc_frequency,
            static_cast<unsigned>(pass.clock_calibrated));
        AppendCsvText(gpu_live_row_, pass.name);
        AppendCsvValues(gpu_live_row_,
            static_cast<unsigned>(gpu.valid),
            gpu.cpu_qpc_frequency,
            pass.cpu_record_begin_qpc,
            pass.cpu_record_end_qpc,
            static_cast<unsigned>(pass.cpu_record_valid),
            pass.cpu_provider_submit_begin_qpc,
            pass.cpu_provider_submit_end_qpc,
            static_cast<unsigned>(pass.cpu_provider_submit_valid));
        gpu_live_row_ += ',';
        gpu_live_row_ += gpu_live_suffix_;
        gpu_live_lines_->Append(gpu_live_row_);
        if (&pass == gpu.passes.data())
        {
            const auto comma_count = std::count(gpu_live_suffix_.begin(), gpu_live_suffix_.end(), ',');
            gpu_live_suffix_.assign(static_cast<std::size_t>(comma_count), ',');
            gpu_live_suffix_ += '\n';
        }
    }
}

Result RenderThreadDiagnostics::CollectGpuTimings(D3D12Renderer &renderer, bool drain)
{
    if (gpu_live_lines_)
    {
        std::vector<GpuPassTimings> completed;
        const auto collected = drain ? renderer.DrainGpuPassTimings(completed)
                                     : renderer.ConsumeCompletedGpuPassTimings(completed);
        if (!collected)
        {
            gpu_drain_succeeded_ = false;
            return collected;
        }
        for (const auto &gpu : completed) AppendGpuFrame(gpu);
    }
    if (hero_lines_)
    {
        try
        {
            std::vector<RendererTranslucencyDiagnosticsSample> samples;
            const auto captured = drain ? renderer.DrainTranslucencyDiagnostics(samples) : renderer.ConsumeCompletedTranslucencyDiagnostics(samples);
            if (!captured) { hero_drain_succeeded_ = false; return captured; }
            for (const auto &sample : samples) hero_lines_->Append(sample);
            if (hero_lines_->Failed()) return Result::Failure(ErrorCode::InvalidState, "hs_runtime", "Hero work capture write failed.");
        }
        catch (const std::exception &error)
        {
            hero_drain_succeeded_ = false;
            return Result::Failure(ErrorCode::TaskFailed, "hs_runtime", "Hero work capture failed: " + std::string(error.what()));
        }
    }
    return Result::Success();
}

void RenderThreadDiagnostics::BeginFrame() noexcept
{
    if (!performance_lines_) return;
    loop_start_qpc_ = ReadDiagnosticQpc();
    wait_ticks_ = {};
}

void RenderThreadDiagnostics::LogEvent(const PresentationEvent &event)
{
    if (!event_lines_) return;
    event_lines_->Append(std::format(
        "{{\"sequence\":{},\"tick\":{},\"kind\":{},\"asset\":{},\"position\":[{},{},{}]}}\n",
        event.sequence, event.tick, static_cast<unsigned>(event.kind), event.asset.value,
        event.position.x, event.position.y, event.position.z));
}

void RenderThreadDiagnostics::ReplaceWithTestRoom(RenderSnapshotPair &snapshots,
                                                  std::shared_ptr<const UiFrame> &ui_frame)
{
    if (!test_room_) return;
    const Tick source_snapshot_tick = snapshots.current.header.tick;
    const auto now = std::chrono::steady_clock::now();
    const auto actions = context_.window.ConsumeTestRoomActions();
    if (actions & 1u) room_paused_ = !room_paused_;
    room_capture_ = (actions & 4u) != 0;
    if (context_.config.test_room_capture)
    {
        const auto station = capture_stations_.empty() ? *context_.config.test_room_capture - 1
            : capture_stations_[std::min(capture_view_, capture_stations_.size() - 1)];
        if (captured_station_ != station)
        {
            if (captured_station_) ++room_session_;
            captured_station_ = station;
            captured_station_start_ = source_snapshot_tick;
            test_room_->RestartCycles();
        }
        room_time_ = (static_cast<double>(source_snapshot_tick - captured_station_start_) -
            static_cast<double>(kTestRoomCaptureLeadTicks)) / 60.0;
    }
    else if (!room_paused_)
        room_time_ += std::chrono::duration<double>(now - room_previous_clock_).count();
    room_previous_clock_ = now;
    const double display_seconds = captured_station_ ? static_cast<double>(source_snapshot_tick) / 60.0 : room_time_;
    snapshots.current.header.tick = captured_station_ ? source_snapshot_tick : 1 + static_cast<Tick>(room_time_ * 60.0);
    snapshots.current.header.simulation_time = std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::duration<double>(display_seconds));
    if (snapshots.has_previous)
    {
        snapshots.previous.header.tick = room_previous_display_tick_ ? room_previous_display_tick_ : snapshots.current.header.tick;
        snapshots.previous.header.simulation_time = room_previous_display_tick_
            ? room_previous_simulation_time_ : snapshots.current.header.simulation_time;
    }
    room_previous_display_tick_ = snapshots.current.header.tick;
    room_previous_simulation_time_ = snapshots.current.header.simulation_time;
    snapshots.current.header.session_id = room_session_;
    if (snapshots.has_previous) snapshots.previous.header.session_id = room_session_;
    test_room_->Prepare(room_time_, snapshots.current.header.tick, snapshots, captured_station_);
    ui_frame.reset();
    if (room_paused_) snapshots.current.header.clock.mode = RenderClockMode::Frozen;
    snapshots.current.header.dynamic_pair_revision = ++room_revision_;
    if (snapshots.has_previous) snapshots.previous.header.dynamic_pair_revision = room_revision_ > 1 ? room_revision_ - 1 : room_revision_;
}

void RenderThreadDiagnostics::DescribeFrame(DevToolsFrameData &devtools) const
{
    const auto &channels = context_.channels;
    if (devtools_visible_)
    {
        devtools.worker_count = static_cast<std::uint32_t>(context_.task_system.WorkerCount());
        devtools.input_queue_depth = static_cast<std::uint32_t>(channels.action_edges.Size());
        devtools.presentation_queue_depth = static_cast<std::uint32_t>(channels.presentation_events.Size());
        devtools.resize_queue_depth = static_cast<std::uint32_t>(channels.resize_commands.Size());
        devtools.debug_queue_depth = static_cast<std::uint32_t>(channels.debug_commands.Size());
        devtools.dropped_input = channels.dropped_input_edges.load(std::memory_order_relaxed);
        devtools.dropped_presentation = channels.dropped_presentation_events.load(std::memory_order_relaxed);
    }
    devtools.preview = preview_edit_;
    devtools.test_room = test_room_.has_value();
    devtools.station_labels = room_labels_;
    if (context_.config.smoke_render_lockstep)
        devtools.delta_seconds = std::chrono::duration<float>(FixedStepClock::kFixedStep).count();
    devtools.wait_for_streaming = context_.config.smoke_render_lockstep;
}

void RenderThreadDiagnostics::AppendTestRoomInputs(const RenderSnapshot &snapshot, VfxTypedFrameInputs &inputs)
{
    if (!test_room_) return;
    test_room_->AppendInputs(context_.vfx_image, room_time_, snapshot.header.tick, inputs,
        snapshot.instances.empty() ? Float3{} : snapshot.instances.front().position, captured_station_);
}

void RenderThreadDiagnostics::CountUnsupportedInputs(const VfxTypedFrameInputs &inputs) noexcept
{
    if (context_.config.capture_diagnostics) typed_vfx_unsupported_inputs_ += inputs.unsupported_input_count;
}

void RenderThreadDiagnostics::KeepActiveStationScreenEffects(std::vector<VfxScreenInput> &screen) const
{
    if (!test_room_) return;
    std::erase_if(screen, [&](const VfxScreenInput &input) {
        const auto identity = input.event_sequence ? input.event_sequence : input.owner_id;
        const auto domain = identity >> 60;
        if (domain != 6 && domain != 7) return false;
        const auto station = static_cast<std::size_t>((identity >> 32) & 0xfffff);
        return station == 0 || test_room_->active_screen_station != station - 1;
    });
}

void RenderThreadDiagnostics::BeginRender() noexcept
{
    if (!performance_lines_) return;
    render_start_qpc_ = ReadDiagnosticQpc();
    render_cpu_available_ = ReadRenderThreadCpuTicks(render_cpu_begin_);
}

bool RenderThreadDiagnostics::OverrideView(RenderSnapshotPair &snapshots, CameraView &camera)
{
    const auto &config = context_.config;
    preview_scene_ = {};
    if (!test_room_) preview_scene_.Prepare(config, preview_edit_, snapshots);
    if (test_room_ && captured_station_)
    {
        const auto &subject = test_room_->entries[*captured_station_];
        camera.target = subject.position;
        camera.target.y += PreviewScene::TargetHeight(subject.mesh);
        camera.distance = subject.capture_distance;
        camera.yaw_degrees = 180.0f;
        camera.pitch_degrees = 25.0f;
    }
    const auto *preview_camera = capture_view_ < config.capture_plan.size()
        ? &config.capture_plan[capture_view_].camera
        : config.preview_camera ? &*config.preview_camera : nullptr;
    camera = PreviewScene::Camera(config, preview_camera, preview_edit_, camera);
    return test_room_ || preview_camera;
}

void RenderThreadDiagnostics::OverrideEffects(RenderPackage &package)
{
    const auto &config = context_.config;
    if (config.slime_family_preview_count)
    {
        package.vfx.emitters = {};
        package.vfx.lights = {};
    }
    if (!config.slime_family_preview_count && config.monster_preview_asset >= kEnemyArchetypeCount &&
        !config.environment_preview)
        return;
    preview_surfaces_.clear();
    for (const auto &surface : package.vfx.entity_surfaces)
        if (std::ranges::contains(package.snapshots.current.instances, surface.render_instance_id,
                                  &RenderInstance::stable_id))
            preview_surfaces_.push_back(surface);
    package.vfx.entity_surfaces = preview_surfaces_;
}

Result RenderThreadDiagnostics::Render(D3D12Renderer &renderer, const RenderPackage &package,
                                       RendererFrameResult &frame)
{
    auto rendered = context_.config.capture_diagnostics ? renderer.Render(package, frame, frame_capture_)
                                                        : renderer.Render(package, frame);
    preview_edit_ = frame.preview;
    return rendered;
}

Result RenderThreadDiagnostics::CaptureViews(D3D12Renderer &renderer, Tick source_tick)
{
    if (std::exchange(room_capture_, false))
        if (auto captured = renderer.Capture({.path = context_.artifact_directory /
                std::format("test-room-{}-{:05}.png", room_capture_session_, ++room_capture_index_)}); !captured)
            return captured;
    const auto &plan = context_.config.capture_plan;
    if (capture_view_ >= plan.size() || source_tick < plan[capture_view_].tick) return Result::Success();
    return renderer.Capture({.path = context_.artifact_directory / (plan[capture_view_++].name + ".png")});
}

Result RenderThreadDiagnostics::LogFrame(D3D12Renderer &renderer, const RendererFrameResult &frame,
                                         const RenderSnapshotPair &snapshots, const GraphicsSettings &active_graphics,
                                         std::uint64_t frame_settings_generation, std::uint32_t active_frame_cap,
                                         bool native_latency)
{
    if (!performance_lines_) return Result::Success();
    const auto &channels = context_.channels;
    const auto loop_start_qpc = loop_start_qpc_, render_start_qpc = render_start_qpc_;
    const auto [latency_begin_ticks, input_wait_ticks, simulation_wait_ticks] = wait_ticks_;
    const auto previous_capture_log_ticks = previous_capture_log_ticks_;
    const auto frame_config_revision = graphics_config_revision_;
    const auto &frame_capture = frame_capture_;
    const auto render_end_qpc = ReadDiagnosticQpc();
    std::uint64_t render_cpu_end{};
    const bool render_thread_cpu_valid = render_cpu_available_ &&
        ReadRenderThreadCpuTicks(render_cpu_end) && render_cpu_end >= render_cpu_begin_;
    const double render_thread_cpu_us = render_thread_cpu_valid
        ? static_cast<double>(render_cpu_end - render_cpu_begin_) * 0.1 : 0.0;
    const auto qpc_microseconds = performance_frequency_
        ? 1'000'000.0 / static_cast<double>(performance_frequency_) : 0.0;
    const auto &cpu = frame_capture.cpu_timings;
    const auto &gpu = renderer.LastCompletedGpuFrameTiming();
    const auto &diagnostic = renderer.LastRenderedFrameDiagnostics();
    const auto &memory = diagnostic.memory;
    const auto &queues = diagnostic.queues;
    const auto capture_log_begin = ReadDiagnosticQpc();
    performance_row_.clear();
#define HS_FRAME_PERFORMANCE_FIELD(name, expression) \
    AppendCsvValue(performance_row_, expression);
#include "frame_performance_fields.inc"
#undef HS_FRAME_PERFORMANCE_FIELD
    performance_row_ += '\n';
    performance_lines_->Append(performance_row_);
    if (!performance_ready_published_ && (!context_.config.capture_gpu_timings || (gpu.valid && gpu.fence_completed)))
    {
        performance_ready_published_ = true;
        if (!performance_lines_->Flush())
            return Result::Failure(ErrorCode::InvalidState, "hs_runtime",
                                   "Could not publish GPU-ready performance capture.");
    }
    if (auto collected = CollectGpuTimings(renderer, false); !collected) return collected;
    const auto capture_log_end = ReadDiagnosticQpc();
    previous_capture_log_ticks_ = PerformanceLogState::ElapsedTicks(
        capture_log_begin, capture_log_end);
    return Result::Success();
}

void RenderThreadDiagnostics::UpdateSettingsTelemetry(D3D12Renderer &renderer)
{
    if (!context_.config.capture_diagnostics) return;
    auto &channels = context_.channels;
    const auto diagnostics = renderer.GetDiagnostics();
    const auto receipt = channels.renderer_graphics_ui.load(std::memory_order_acquire);
    if (receipt && diagnostics.newest_presented_frame_id > telemetry_completed_frame_)
    {
        auto updated = std::make_shared<GraphicsSettingsUiModel>(*receipt);
        UpdateGraphicsTelemetry(*updated, diagnostics, context_.validation_enabled);
        channels.renderer_graphics_ui.store(std::move(updated), std::memory_order_release);
        channels.NotifyMain();
        telemetry_completed_frame_ = diagnostics.newest_presented_frame_id;
    }
}

void RenderThreadDiagnostics::ForwardDebugCommand(const RendererFrameResult &frame) const
{
    if (frame.debug_command == 0) return;
    (void)context_.channels.debug_commands.TryPush(
        {static_cast<DebugCommandKind>(frame.debug_command - 1), frame.debug_value, frame.debug_secondary, {}});
}

bool RenderThreadDiagnostics::WaitForSimulationTick() const
{
    if (!context_.config.smoke_render_lockstep) return false;
    const auto &channels = context_.channels;
    std::unique_lock lock(context_.smoke_mutex);
    context_.smoke_cv.wait(lock, [&] {
        return channels.completed_tick.load(std::memory_order_acquire) >
                   context_.rendered_tick.load(std::memory_order_acquire) ||
               channels.stop_requested.load(std::memory_order_acquire) ||
               channels.simulation_done.load(std::memory_order_acquire);
    });
    return true;
}

Result RenderThreadDiagnostics::FinishSmoke(D3D12Renderer &renderer, bool has_snapshot)
{
    const auto &config = context_.config;
    if (!config.smoke || smoke_finished_ || !has_snapshot ||
        !context_.channels.simulation_done.load(std::memory_order_acquire) ||
        last_tick_ < context_.channels.completed_tick.load(std::memory_order_acquire))
        return Result::Success();
    if (config.capture_smoke_frame)
    {
        auto capture_name = config.smoke_capture_name;
        if (config.test_room_capture)
            capture_name = std::format("test-room-station-{}-time-{:.3f}.png", *config.test_room_capture,
                                       config.test_room_time);
        else if (capture_name.empty())
            capture_name = std::format("capture_tick_{}.png", last_tick_);
        if (auto capture = renderer.Capture({.path = context_.artifact_directory / capture_name}); !capture)
            return capture;
        if (config.capture_diagnostics)
            if (auto surfaces = renderer.Capture({.path = context_.artifact_directory / "surfaces" / "surfaces.json",
                    .kind = CaptureKind::SurfaceDiagnostics}); !surfaces)
                return surfaces;
        if (config.test_room_capture)
        {
            std::ofstream receipt(context_.artifact_directory / "test-room-capture.json",
                                  std::ios::binary | std::ios::trunc);
            receipt << std::format(
                "{{\"scene\":\"asset-test-room\",\"station\":{},\"requested_time_seconds\":{},"
                "\"effective_time_seconds\":{},\"generation\":\"{}\",\"image\":\"{}\"}}\n",
                *config.test_room_capture, config.test_room_time, room_time_, context_.deployment_id, capture_name);
            receipt.close();
            if (!receipt)
                return Result::Failure(ErrorCode::TaskFailed, "hs_runtime",
                                       "Cannot write test room capture receipt.");
        }
    }
    smoke_finished_ = true;
    context_.control.request_stop();
    return Result::Success();
}

void RenderThreadDiagnostics::BeforeRendererShutdown(D3D12Renderer &renderer)
{
    enhanced_barriers_ = renderer.UsesEnhancedBarriers();
    if (context_.config.capture_translucency_diagnostics) hero_status_ = renderer.TranslucencyDiagnosticsStatus();
    if (context_.config.capture_diagnostics) shadow_cache_ = renderer.GetLightingStatus().shadow_cache;
}

bool RenderThreadDiagnostics::WriteStatus(std::string_view text) const
{
    std::ofstream status(context_.artifact_directory / "diagnostics.json", std::ios::binary);
    status.write(text.data(), static_cast<std::streamsize>(text.size()));
    status.close();
    return !status.fail();
}

void RenderThreadDiagnostics::Finish(D3D12Renderer &renderer)
{
    const auto validation_errors = renderer.ValidationErrorCount();
    const auto validation_status = renderer.ValidationStatus();
    if (!validation_status.MessageCollectionValid())
    {
        Fail(Result::Failure(ErrorCode::InvalidState, "hs_renderer_d3d12",
            "D3D12 validation message collection was incomplete."));
    }
    else if (validation_errors != 0)
    {
        Fail(Result::Failure(ErrorCode::InvalidState, "hs_renderer_d3d12",
                                    std::format("{} validation errors.", validation_errors)));
    }
    if (!context_.config.capture_diagnostics) return;

    const auto cache_stats = renderer.GetPipelineCacheStats();
    WriteText(context_.artifact_directory / "pipeline_cache.json", std::format(
        "{{\"hits\":{},\"misses\":{},\"native_creates\":{},\"stores\":{},\"store_failures\":{},"
        "\"load_failures\":{},\"io_failures\":{},\"discarded_files\":{},\"unsupported_libraries\":{},"
        "\"uncached_mesh_creates\":{},\"root_registrations\":{},\"loaded_bytes\":{},\"serialized_bytes\":{},"
        "\"last_cache_hresult\":{},\"last_io_error\":{},"
        "\"key_build_ns\":{},\"key_build_max_ns\":{},\"library_load_ns\":{},\"library_load_max_ns\":{},"
        "\"native_create_ns\":{},\"native_create_max_ns\":{},\"library_store_ns\":{},\"library_store_max_ns\":{},"
        "\"serialize_ns\":{},\"cache_write_ns\":{},\"mutex_wait_ns\":{},\"mutex_wait_max_ns\":{},"
        "\"capture_timings\":{}}}\n",
        cache_stats.hits, cache_stats.misses, cache_stats.native_creates, cache_stats.stores,
        cache_stats.store_failures, cache_stats.load_failures, cache_stats.io_failures, cache_stats.discarded_files,
        cache_stats.unsupported_libraries, cache_stats.uncached_mesh_creates, cache_stats.root_registrations,
        cache_stats.loaded_bytes, cache_stats.serialized_bytes, cache_stats.last_cache_hresult, cache_stats.last_io_error,
        cache_stats.key_build_ns, cache_stats.key_build_max_ns, cache_stats.library_load_ns, cache_stats.library_load_max_ns,
        cache_stats.native_create_ns, cache_stats.native_create_max_ns, cache_stats.library_store_ns, cache_stats.library_store_max_ns,
        cache_stats.serialize_ns, cache_stats.cache_write_ns, cache_stats.mutex_wait_ns, cache_stats.mutex_wait_max_ns, cache_stats.capture_timings));
    const bool events_written = event_lines_->Finish();
    const bool performance_written = performance_lines_->Finish();
    const bool gpu_live_written = !gpu_live_lines_ || gpu_live_lines_->Finish();
    const bool graphics_settings_written = graphics_settings_lines_->Finish();
    bool hero_written = true;
    if (hero_lines_)
    {
        try { hero_written = hero_lines_->Finish(hero_status_, hero_drain_succeeded_); }
        catch (const std::exception &) { hero_written = false; }
    }
    event_file_.close();
    performance_file_.close();
    if (gpu_live_lines_) gpu_live_file_.close();
    graphics_settings_file_.close();
    const bool io_ok = events_written &&
        performance_written && gpu_live_written && graphics_settings_written && hero_written &&
        !event_file_.fail() &&
        !performance_file_.fail() && !gpu_live_file_.fail() &&
        !graphics_settings_file_.fail();
    const auto expected_gpu_frames = gpu_live_lines_ ? performance_lines_->Records() : 0;
    const bool gpu_frame_coverage_complete = !gpu_live_lines_ ||
        performance_state_.GpuFrameCoverageComplete(expected_gpu_frames);
    const bool complete = io_ok && gpu_drain_succeeded_ && gpu_frame_coverage_complete &&
        event_lines_->Complete() &&
        performance_lines_->Complete() &&
        (!gpu_live_lines_ || gpu_live_lines_->Complete()) &&
        graphics_settings_lines_->Complete();
    const bool status_written = WriteStatus(std::format(
        "{{\"schema\":1,\"mode\":\"{}\",\"complete\":{},\"io_failed\":{},"
        "\"event_records\":{},\"event_dropped\":{},"
        "\"performance_records\":{},\"gpu_live_records\":{},\"graphics_settings_records\":{},"
        "\"gpu_frames_written\":{},\"gpu_expected_frames\":{},\"gpu_last_frame\":{},\"gpu_timing_requested\":{},"
        "\"gpu_frame_coverage_complete\":{},\"gpu_drain_succeeded\":{},\"gpu_invalid_frames\":{}}}\n",
        "capture", complete ? "true" : "false",
        io_ok ? "false" : "true", event_lines_->Records(), event_lines_->Dropped(),
        performance_lines_->Records(),
        gpu_live_lines_ ? gpu_live_lines_->Records() : 0,
        graphics_settings_lines_->Records(),
        performance_state_.GpuFrames(), expected_gpu_frames, performance_state_.LastGpuFrame(),
        gpu_live_lines_ ? "true" : "false",
        gpu_frame_coverage_complete ? "true" : "false", gpu_drain_succeeded_ ? "true" : "false", invalid_gpu_frames_));
    if (!status_started_ || !status_written || !complete)
        Fail(Result::Failure(ErrorCode::InvalidState, "hs_runtime",
            "Diagnostic output incomplete: GPU frame coverage, metadata, write, flush or close failed."));
    WriteText(context_.artifact_directory / "render.json",
              std::format("{{\"enhanced_barriers\":{},\"validation_errors\":{},"
                          "\"validation_message_collection_attempted\":{},"
                          "\"validation_message_collection_hresult\":{},"
                          "\"last_tick\":{},"
                          "\"virtual_shadow_cpu_plan_prepared\":{},"
                          "\"typed_vfx_unsupported_inputs\":{}}}\n",
                          enhanced_barriers_ ? "true" : "false", validation_errors,
                          validation_status.message_collection_attempted ? "true" : "false",
                          validation_status.message_collection_hresult, last_tick_,
                          shadow_cache_.cpu_plan_prepared,
                          typed_vfx_unsupported_inputs_));
}

}
