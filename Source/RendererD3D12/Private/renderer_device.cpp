#include "renderer_impl.hpp"
#include "renderer_reconstruction.hpp"

namespace hs
{

Result D3D12Renderer::Impl::CreateDevice(RendererConfig &&configuration, OwnedView &view)
{
    if (configuration.ribbon_history_points < renderer_detail::kRibbonHistorySamples)
        return Result::Failure(ErrorCode::InvalidArgument, "hs_renderer_d3d12",
            "Ribbon point budget must provide at least one 64-sample slot");
    config = std::move(configuration);
#if !defined(HS_DEVELOPMENT_TOOLS)
    config.validation = false;
    config.gpu_validation = false;
    config.single_queue = false;
    config.capture_timing_stream = false;
    config.capture_gpu_timings = false;
    config.capture_translucency_diagnostics = false;
#endif
    graph.SetFoldComputeQueue(config.single_queue);
    validation_status = {};
    validation_status.debug_layer_requested = config.validation;
    validation_status.gpu_validation_requested = config.gpu_validation;
    native_graphics_capabilities = {};
    view.view_id = kMainRenderViewId;
    view.role = RenderViewRole::Main;
    view.width = std::max(config.width, 1u);
    view.height = std::max(config.height, 1u);
    // Native feature admission is not known until the device capability query
    // below, so this bootstrap plan must not allocate for requested DRS yet.
    ViewExtent capacity;
    if (auto resolved = ResolveNativeReconstruction(config, false, {view.width, view.height},
            view.reconstruction_plan, capacity); !resolved) return resolved;
    config.temporal_reconstruction = view.reconstruction_plan.temporal_enabled;
    view.render_width = capacity.width;
    view.render_height = capacity.height;
    (void)UpdateViewState(view.state, {view.width, view.height}, {view.render_width, view.render_height},
                          view.reconstruction_plan.render_active);
    view.dynamic_resolution_controller.Reset();

    // Bootstrap every runtime-selectable Streamline feature before any DXGI or
    // device creation, independently of the initial requested settings.
    if (auto started = InitializeReconstructionSessionsBeforeDevice(); !started) return started;

    const auto com_result = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    com_initialized = SUCCEEDED(com_result);
    if (FAILED(com_result) && com_result != RPC_E_CHANGED_MODE)
    {
        return HResultFailure("CoInitializeEx", com_result);
    }

#if defined(HS_DEVELOPMENT_TOOLS)
    if (config.validation || config.gpu_validation)
    {
        ComPtr<ID3D12Debug> debug;
        validation_status.debug_interface_acquisition_attempted = true;
        const auto debug_result = D3D12GetDebugInterface(IID_PPV_ARGS(&debug));
        validation_status.debug_interface_acquired = SUCCEEDED(debug_result);
        if (FAILED(debug_result))
            return HResultFailure(config.gpu_validation
                ? "D3D12GetDebugInterface required for GPU-based validation"
                : "D3D12GetDebugInterface required for debug layer", debug_result);
        debug->EnableDebugLayer();
        if (config.gpu_validation)
        {
            ComPtr<ID3D12Debug1> debug1;
            const auto query_result = debug.As(&debug1);
            validation_status.gpu_validation_interface_queried = SUCCEEDED(query_result);
            if (FAILED(query_result))
                return HResultFailure("ID3D12Debug1 required for GPU-based validation", query_result);
            debug1->SetEnableGPUBasedValidation(TRUE);
        }
    }

    ComPtr<ID3D12DeviceRemovedExtendedDataSettings1> dred_settings;
    const bool diagnostic_device = config.validation || config.gpu_validation || config.capture_timing_stream;
    const bool write_device_report = diagnostic_device && !config.artifact_directory.empty();
    if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&dred_settings))))
    {
        // Ordinary play leaves crash instrumentation to Windows policy.
        const auto mode = diagnostic_device ? D3D12_DRED_ENABLEMENT_FORCED_ON
                                            : D3D12_DRED_ENABLEMENT_SYSTEM_CONTROLLED;
        dred_settings->SetAutoBreadcrumbsEnablement(mode);
        dred_settings->SetPageFaultEnablement(mode);
        dred_settings->SetBreadcrumbContextEnablement(mode);
    }
#endif

#if defined(HS_DEVELOPMENT_TOOLS)
    const auto factory_flags = config.validation || config.gpu_validation ? DXGI_CREATE_FACTORY_DEBUG : 0u;
#else
    constexpr UINT factory_flags = 0;
#endif
    auto result = CreateDXGIFactory2(factory_flags, IID_PPV_ARGS(&factory));
    if (FAILED(result))
    {
        return HResultFailure("CreateDXGIFactory2", result);
    }

    if (config.warp)
    {
        ComPtr<IDXGIAdapter> warp;
        result = factory->EnumWarpAdapter(IID_PPV_ARGS(&warp));
        if (SUCCEEDED(result))
        {
            result = warp.As(&adapter);
        }
    }
    else
    {
        for (UINT index = 0; ; ++index)
        {
            result = factory->EnumAdapterByGpuPreference(index, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE,
                                                         IID_PPV_ARGS(&adapter));
            if (result == DXGI_ERROR_NOT_FOUND) break;
            if (FAILED(result)) return HResultFailure("EnumAdapterByGpuPreference", result);
            DXGI_ADAPTER_DESC3 description{};
            if (auto described = adapter->GetDesc3(&description); FAILED(described))
                return HResultFailure("Get adapter description", described);
            if (!(description.Flags & DXGI_ADAPTER_FLAG3_SOFTWARE) &&
                SUCCEEDED(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_12_0,
                                            __uuidof(ID3D12Device), nullptr)))
            {
                break;
            }
            adapter.Reset();
        }
        result = adapter ? S_OK : DXGI_ERROR_NOT_FOUND;
    }
    if (FAILED(result) || !adapter)
    {
        return HResultFailure("SelectAdapter", result);
    }

    DXGI_ADAPTER_DESC3 adapter_description{};
    const bool adapter_memory_capacity_known = SUCCEEDED(adapter->GetDesc3(&adapter_description));
#if defined(HS_DEVELOPMENT_TOOLS)
    if (write_device_report)
    {
        LARGE_INTEGER driver_version{};
        const auto has_driver = SUCCEEDED(
            adapter->CheckInterfaceSupport(__uuidof(IDXGIDevice), &driver_version));
        const auto driver = static_cast<std::uint64_t>(driver_version.QuadPart);
        std::ofstream(config.artifact_directory / "adapter.txt", std::ios::trunc)
            << Utf8(adapter_description.Description) << '\n'
            << (has_driver
                    ? std::format("{}.{}.{}.{}", (driver >> 48) & 0xFFFF,
                                  (driver >> 32) & 0xFFFF, (driver >> 16) & 0xFFFF,
                                  driver & 0xFFFF)
                    : std::string("unknown"))
            << '\n';
    }
#endif

    result = D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&device));
    if (FAILED(result))
    {
        return HResultFailure("D3D12CreateDevice FL12_0", result);
    }
    adapter_unified_memory = false;
    bool bootstrap_architecture_known = false;
    D3D12_FEATURE_DATA_ARCHITECTURE1 bootstrap_architecture{};
    bootstrap_architecture.NodeIndex = 0;
    if (SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_ARCHITECTURE1,
        &bootstrap_architecture, sizeof(bootstrap_architecture))))
    {
        adapter_unified_memory = bootstrap_architecture.UMA != FALSE;
        bootstrap_architecture_known = true;
    }
    else
    {
        D3D12_FEATURE_DATA_ARCHITECTURE legacy_bootstrap_architecture{};
        legacy_bootstrap_architecture.NodeIndex = 0;
        if (SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_ARCHITECTURE,
            &legacy_bootstrap_architecture, sizeof(legacy_bootstrap_architecture))))
        {
            adapter_unified_memory = legacy_bootstrap_architecture.UMA != FALSE;
            bootstrap_architecture_known = true;
        }
    }
    adapter_architecture_observed = bootstrap_architecture_known;
    // These DXGI descriptor fields are maximum adapter capacities, not current
    // free memory. They bound essential bootstrap only; optional admission uses
    // the independent dynamic budget observations.
    if (!essential_bootstrap_admission.Configure(
        adapter_memory_capacity_known && bootstrap_architecture_known
            ? (adapter_unified_memory ? adapter_description.SharedSystemMemory
                                      : adapter_description.DedicatedVideoMemory) : 0,
        adapter_memory_capacity_known && bootstrap_architecture_known && !adapter_unified_memory
            ? adapter_description.SharedSystemMemory : 0,
        adapter_unified_memory))
        return Result::Failure(ErrorCode::InvalidState, "hs_renderer_d3d12",
            "Essential bootstrap policy still owns allocations from a prior device; shut down before reinitializing.");
    if (auto bound = BindReconstructionSessionsToDevice(); !bound) return bound;
    if (streamline_session && streamline_session->Initialized() &&
        streamline_session->Availability(StreamlineFeature::FrameGeneration) == ReconstructionAvailability::Available)
    {
        streamline_device_proxy = device;
        void *proxy = streamline_device_proxy.Detach();
        const auto upgraded = streamline_session->UpgradeDevice(&proxy);
        streamline_device_proxy.Attach(static_cast<ID3D12Device *>(proxy));
        if (!upgraded)
        {
#if defined(HS_DEVELOPMENT_TOOLS)
            OutputDebugStringA((std::string(upgraded.Message()) + "\n").c_str());
#endif
            streamline_device_proxy.Reset();
        }
    }
    feature_capabilities.hardware = QueryRendererFeatureHardware(device.Get());
#if defined(HS_DEVELOPMENT_TOOLS)
    D3D12_FEATURE_DATA_D3D12_OPTIONS3 options3{};
    copy_queue_timestamp_queries_supported =
        SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS3, &options3,
                                              sizeof(options3))) &&
        options3.CopyQueueTimestampQueriesSupported != FALSE;
#else
    copy_queue_timestamp_queries_supported = false;
#endif
    D3D12_FEATURE_DATA_D3D12_OPTIONS texture_options{};
    D3D12_FEATURE_DATA_D3D12_OPTIONS7 feedback_options{};
    // The feedback support bit describes the opaque map. Its paired texture is sampled through an SRV.
    D3D12_FEATURE_DATA_FORMAT_SUPPORT feedback_map_format{DXGI_FORMAT_SAMPLER_FEEDBACK_MIN_MIP_OPAQUE};
    D3D12_FEATURE_DATA_SHADER_MODEL feedback_shader_model{D3D_SHADER_MODEL_6_5};
    ComPtr<ID3D12Device8> feedback_device;
    const bool texture_options_available = SUCCEEDED(device->CheckFeatureSupport(
        D3D12_FEATURE_D3D12_OPTIONS, &texture_options, sizeof(texture_options)));
    texture_streaming_capabilities.tiled_resources = texture_options_available &&
        texture_options.TiledResourcesTier >= D3D12_TILED_RESOURCES_TIER_2;
    texture_streaming_capabilities.sampler_feedback =
        texture_options_available && texture_options.ResourceBindingTier >= D3D12_RESOURCE_BINDING_TIER_3 &&
        SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS7, &feedback_options, sizeof(feedback_options))) &&
        feedback_options.SamplerFeedbackTier != D3D12_SAMPLER_FEEDBACK_TIER_NOT_SUPPORTED &&
        SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_FORMAT_SUPPORT, &feedback_map_format, sizeof(feedback_map_format))) &&
        (feedback_map_format.Support2 & D3D12_FORMAT_SUPPORT2_SAMPLER_FEEDBACK) != 0 &&
        SUCCEEDED(device.As(&feedback_device)) &&
        SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_SHADER_MODEL, &feedback_shader_model, sizeof(feedback_shader_model))) &&
        feedback_shader_model.HighestShaderModel >= D3D_SHADER_MODEL_6_5;
    texture_streaming_capabilities.packed_mip_arrays = texture_streaming_capabilities.tiled_resources &&
        texture_options.TiledResourcesTier >= D3D12_TILED_RESOURCES_TIER_4;
    const auto has_shader = [&](const auto &id) {
        return config.product_paths.contains(id) || FindRendererBulk(config, id);
    };
    const bool has_classifier = has_shader("render/shader/adaptive_shading_classify_cs.dxil");
    feature_capabilities.adaptive_raster_consumer =
        has_classifier && has_shader("render/shader/adaptive_shading_rate_cs.dxil");
    feature_capabilities.adaptive_compute_consumer = has_classifier && has_shader(kAoAdaptiveShaderProduct);
    const bool dynamic_resolution = config.dynamic_resolution;
    if (auto resolved = ResolveNativeReconstruction(config, dynamic_resolution,
            {view.width, view.height}, view.reconstruction_plan, capacity); !resolved) return resolved;
    view.render_width = capacity.width;
    view.render_height = capacity.height;
    (void)UpdateViewState(view.state, {view.width, view.height}, capacity,
        view.reconstruction_plan.render_active);
    // GPU-validation PSOs stay in memory; other runs share device/driver cache identity.
    if (auto cached = pipeline_cache.Initialize(device.Get(), adapter.Get(),
                config.gpu_validation ? std::filesystem::path{} :
                !config.pipeline_cache_directory.empty() ? config.pipeline_cache_directory :
                config.artifact_directory.empty() ? std::filesystem::path{} :
                config.artifact_directory / "pso-cache", config.capture_timing_stream); !cached) return cached;
    if (auto prepared = PrepareReconstructionProvider(config.reconstruction_request
            ? &*config.reconstruction_request : nullptr, dynamic_resolution,
            config.dynamic_min_percent, config.dynamic_max_percent, {view.width, view.height},
            view.reconstruction_plan, capacity, view.reconstruction_provider, &config); !prepared) return prepared;
    if (view.reconstruction_provider)
        if (auto configured = view.reconstruction_provider->ConfigureAfterCompletion(capacity); !configured)
        {
            const auto removed = device->GetDeviceRemovedReason();
            if (FAILED(removed)) return CheckDevice(removed, "Configure reconstruction provider");
            const auto unavailable = view.reconstruction_provider->Availability();
            const auto reason = std::string(configured.Message());
            if (auto released = view.reconstruction_provider->ResetAfterCompletion(); !released) return released;
            view.reconstruction_provider.reset();
            // Targets have not been allocated yet, so initial native context
            // failure can resolve the complete InternalTAAU fallback extent.
            if (auto resolved = ResolveNativeReconstruction(config, dynamic_resolution, {view.width, view.height},
                    view.reconstruction_plan, capacity); !resolved) return resolved;
            view.reconstruction_plan.requested_availability = unavailable;
            view.reconstruction_plan.fallback = ReconstructionFallback::ProviderUnavailable;
            view.reconstruction_plan.fallback_reason = reason;
        }
    config.temporal_reconstruction = view.reconstruction_plan.temporal_enabled;
    view.render_width = capacity.width;
    view.render_height = capacity.height;
    (void)UpdateViewState(view.state, {view.width, view.height}, capacity, view.reconstruction_plan.render_active);

#if defined(HS_DEVELOPMENT_TOOLS)
    if (config.validation || config.gpu_validation)
    {
        const auto acquired = device.As(&validation_info_queue);
        if (FAILED(acquired))
        {
            validation_status.message_collection_attempted = true;
            validation_status.message_collection_hresult = acquired;
            return HResultFailure("Acquire D3D12 validation message queue", acquired);
        }
        validation_info_queue->SetBreakOnSeverity(D3D12_MESSAGE_SEVERITY_CORRUPTION, FALSE);
        validation_info_queue->SetBreakOnSeverity(D3D12_MESSAGE_SEVERITY_ERROR, FALSE);
    }
#endif

    D3D12_FEATURE_DATA_D3D12_OPTIONS12 options12{};
    const auto supports_enhanced =
        SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS12, &options12,
                                              sizeof(options12))) &&
        options12.EnhancedBarriersSupported;
    if (config.barrier_mode == BarrierMode::Enhanced && !supports_enhanced)
    {
        return Result::Failure(ErrorCode::InvalidState, "hs_renderer_d3d12",
                               "Enhanced barriers requested but unsupported.");
    }
    enhanced = supports_enhanced && config.barrier_mode != BarrierMode::Legacy;

    D3D12_FEATURE_DATA_D3D12_OPTIONS7 options7{};
    D3D12_FEATURE_DATA_SHADER_MODEL shader_model{D3D_SHADER_MODEL_6_5};
    ComPtr<ID3D12Device2> mesh_device;
    mesh_shader_supported =
        SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS7,
            &options7, sizeof(options7))) &&
        options7.MeshShaderTier >= D3D12_MESH_SHADER_TIER_1 &&
        SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_SHADER_MODEL,
            &shader_model, sizeof(shader_model))) &&
        shader_model.HighestShaderModel >= D3D_SHADER_MODEL_6_5 &&
        SUCCEEDED(device.As(&mesh_device));
    if (config.geometry_frontend == GeometryFrontend::MeshShader &&
        !mesh_shader_supported)
        return Result::Failure(ErrorCode::InvalidState, "hs_renderer_d3d12",
            "Mesh Shader frontend requested but the device lacks mesh tier 1/SM 6.5 support.");
    // Automatic keeps the indexed profile until end-to-end frontend costs are measured.
    mesh_shader_enabled = config.geometry_frontend == GeometryFrontend::MeshShader;
#if defined(HS_DEVELOPMENT_TOOLS)
    if (write_device_report)
    {
        std::ofstream(config.artifact_directory / "adapter.txt", std::ios::app)
        << "mesh_shader_supported=" << mesh_shader_supported << '\n'
        << "geometry_frontend=" << (mesh_shader_enabled ? "mesh" : "indexed") << '\n'
        << "surface_frontend="
        << (config.surface_frontend == SurfaceFrontend::VisibilityBuffer ? "visibility"
                                                                                 : "compact")
        << '\n';
    }
#endif

    D3D12_COMMAND_QUEUE_DESC queue_description{};
    queue_description.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    if (streamline_device_proxy)
    {
        result = streamline_device_proxy->CreateCommandQueue(&queue_description, IID_PPV_ARGS(&streamline_queue_proxy));
        if (SUCCEEDED(result))
        {
            void *native{};
            if (auto unwrapped = streamline_session->GetNativeInterface(streamline_queue_proxy.Get(), &native); unwrapped)
                queue.Attach(static_cast<ID3D12CommandQueue *>(native));
            else
                streamline_session->ReportPresentationBootstrapFailure(unwrapped.Message());
        }
        else streamline_session->ReportPresentationBootstrapFailure(
            HResultFailure("Create Streamline presentation proxy queue", result).Message());
        if (!queue)
        {
            const auto removed = device->GetDeviceRemovedReason();
            if (FAILED(removed)) return CheckDevice(removed, "Create Streamline presentation proxy queue");
            streamline_queue_proxy.Reset();
            result = device->CreateCommandQueue(&queue_description, IID_PPV_ARGS(&queue));
        }
    }
    else result = device->CreateCommandQueue(&queue_description, IID_PPV_ARGS(&queue));
    if (FAILED(result))
    {
        return HResultFailure("CreateCommandQueue", result);
    }
    if (auto queue_result =
            graph_queue_executor.Initialize(device.Get(), queue.Get(), kFrameCount * 2,
                                            copy_queue_timestamp_queries_supported);
        !queue_result)
    {
        return queue_result;
    }

    D3D12MA::ALLOCATOR_DESC allocator_description{};
    allocator_description.pDevice = device.Get();
    allocator_description.pAdapter = adapter.Get();
    result = D3D12MA::CreateAllocator(&allocator_description, &allocator);
    if (FAILED(result))
    {
        return HResultFailure("D3D12MA::CreateAllocator", result);
    }

    for (auto &frame : frames)
    {
        result =
            device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&frame.allocator));
        if (FAILED(result))
        {
            return HResultFailure("CreateCommandAllocator", result);
        }

        D3D12MA::ALLOCATION_DESC upload_allocation{};
        upload_allocation.HeapType = D3D12_HEAP_TYPE_UPLOAD;
        const auto upload_description = BufferDescription(kFrameUploadSize);
        if (auto created = CreateAllocation(frame.upload, upload_allocation, upload_description,
                                            D3D12_RESOURCE_STATE_GENERIC_READ);
            !created)
        {
            return created;
        }
        D3D12_RANGE no_read{};
        result = frame.upload.resource->Map(0, &no_read, reinterpret_cast<void **>(&frame.mapped));
        if (FAILED(result))
        {
            return HResultFailure("Map frame upload", result);
        }
    }

    result = device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT,
                                       frames[0].allocator.Get(), nullptr,
                                       IID_PPV_ARGS(&command_list));
    if (FAILED(result))
    {
        return HResultFailure("CreateCommandList", result);
    }
    if (enhanced && FAILED(command_list.As(&enhanced_command_list)))
    {
        return Result::Failure(ErrorCode::InvalidState, "hs_renderer_d3d12",
                               "Enhanced barrier command list interface unavailable.");
    }
    command_list->Close();

    result = device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence));
    if (FAILED(result))
    {
        return HResultFailure("CreateFence", result);
    }
    fence_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!fence_event)
    {
        return Result::Failure(ErrorCode::InvalidState, "hs_renderer_d3d12",
                               "CreateEventW failed.");
    }

    return Result::Success();
}

ResidencySegment D3D12Renderer::Impl::ResidencySegmentForHeap(D3D12_HEAP_TYPE type) const noexcept
{
    return adapter_unified_memory || type == D3D12_HEAP_TYPE_DEFAULT || type == D3D12_HEAP_TYPE_GPU_UPLOAD
        ? ResidencySegment::Local : ResidencySegment::NonLocal;
}

bool D3D12Renderer::Impl::ResidencySegmentForAllocation(
    const D3D12MA::ALLOCATION_DESC &allocation, ResidencySegment &segment) const noexcept
{
    if (adapter_unified_memory)
    {
        segment = ResidencySegment::Local;
        return true;
    }
    if (!allocation.CustomPool)
    {
        if (allocation.HeapType == D3D12_HEAP_TYPE_CUSTOM) return false;
        segment = ResidencySegmentForHeap(allocation.HeapType);
        return true;
    }

    const auto properties = allocation.CustomPool->GetDesc().HeapProperties;
    if (properties.Type != D3D12_HEAP_TYPE_CUSTOM)
    {
        segment = ResidencySegmentForHeap(properties.Type);
        return true;
    }
    if (properties.MemoryPoolPreference == D3D12_MEMORY_POOL_L0)
    {
        segment = ResidencySegment::NonLocal;
        return true;
    }
    if (properties.MemoryPoolPreference == D3D12_MEMORY_POOL_L1)
    {
        segment = ResidencySegment::Local;
        return true;
    }
    return false;
}

void D3D12Renderer::Impl::SampleAllocatorBudgetStats(bool local_absorbed,
    bool nonlocal_absorbed) noexcept
{
    residency.SampleAllocatorStats(allocator, local_absorbed, nonlocal_absorbed);
}

ResidencyTicket D3D12Renderer::Impl::RegisterNativeAllocation(std::uint64_t bytes, bool pinned, ResidencySegment segment)
{
    SampleAllocatorBudgetStats(false, false);
    return residency.Register(bytes, pinned, ResidencyStorage::GpuAllocation, segment);
}

void D3D12Renderer::Impl::UpdateResidencyBudget(std::chrono::milliseconds interval)
{
    const auto now = std::chrono::steady_clock::now();
    if (last_budget_poll != std::chrono::steady_clock::time_point{} && now - last_budget_poll < interval) return;
    last_budget_poll = now;
    if (!adapter_architecture_observed)
    {
        D3D12_FEATURE_DATA_ARCHITECTURE1 architecture{};
        architecture.NodeIndex = 0;
        if (device && SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_ARCHITECTURE1,
            &architecture, sizeof(architecture))))
            adapter_unified_memory = architecture.UMA != FALSE;
        else
        {
            D3D12_FEATURE_DATA_ARCHITECTURE legacy_architecture{};
            legacy_architecture.NodeIndex = 0;
            if (device && SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_ARCHITECTURE,
                &legacy_architecture, sizeof(legacy_architecture))))
                adapter_unified_memory = legacy_architecture.UMA != FALSE;
        }
        adapter_architecture_observed = true;
    }
    texture_streaming_capabilities.unified_memory = adapter_unified_memory;

    ResidencyBudgetSnapshot snapshot;
    snapshot.unified_memory = adapter_unified_memory;
    const auto observe = [&](DXGI_MEMORY_SEGMENT_GROUP group, std::uint64_t &budget, std::uint64_t &usage) {
        DXGI_QUERY_VIDEO_MEMORY_INFO current{};
        if (!adapter || FAILED(adapter->QueryVideoMemoryInfo(0, group, &current))) return false;
        budget = current.Budget;
        usage = current.CurrentUsage;
        return true;
    };
    snapshot.valid = observe(DXGI_MEMORY_SEGMENT_GROUP_LOCAL, snapshot.local_budget, snapshot.local_usage);
    snapshot.nonlocal_valid = !adapter_unified_memory &&
        observe(DXGI_MEMORY_SEGMENT_GROUP_NON_LOCAL, snapshot.nonlocal_budget, snapshot.nonlocal_usage);
    MEMORYSTATUSEX host{};
    host.dwLength = sizeof(host);
    if (GlobalMemoryStatusEx(&host))
    {
        snapshot.host_budget_valid = true;
        snapshot.host_staging_budget = std::min<std::uint64_t>(host.ullAvailPhys / 8u, kMaximumHostStagingBudgetBytes);
    }
    SampleAllocatorBudgetStats(snapshot.valid, snapshot.nonlocal_valid);
    residency.UpdateBudget(snapshot);
}

Result D3D12Renderer::Impl::PrepareFrameTimestamps(FrameContext &frame, std::uint32_t pass_count,
                                                   bool include_copy_queue)
{
    // Render has already waited this slot's complete producer/reader requirements.
    // A topology change grows only this slot's query storage.
    include_copy_queue = include_copy_queue && copy_queue_timestamp_queries_supported;
    if (pass_count <= frame.timestamp_capacity &&
        (!include_copy_queue || frame.mapped_timestamps[static_cast<std::size_t>(QueueHint::Copy)]))
        return Result::Success();
    if (pass_count > std::numeric_limits<UINT>::max() / 2)
        return Result::Failure(ErrorCode::InvalidArgument, "hs_renderer_d3d12",
                               "Timestamp query capacity overflow.");
    D3D12_QUERY_HEAP_DESC description{};
    description.Count = pass_count * 2;
    std::array<ComPtr<ID3D12QueryHeap>, 3> next_heaps;
    std::array<AllocationResource, 3> next_readbacks;
    std::array<std::uint64_t *, 3> next_mapped{};
    D3D12MA::ALLOCATION_DESC allocation{};
    allocation.HeapType = D3D12_HEAP_TYPE_READBACK;
    D3D12_RANGE range{0, static_cast<SIZE_T>(description.Count) * sizeof(std::uint64_t)};
    const std::size_t queue_count = include_copy_queue ? 3 : 2;
    for (std::size_t queue = 0; queue < queue_count; ++queue)
    {
        description.Type = queue == static_cast<std::size_t>(QueueHint::Copy)
            ? D3D12_QUERY_HEAP_TYPE_COPY_QUEUE_TIMESTAMP
            : D3D12_QUERY_HEAP_TYPE_TIMESTAMP;
        auto result = device->CreateQueryHeap(&description, IID_PPV_ARGS(&next_heaps[queue]));
        if (FAILED(result)) return HResultFailure("Create frame timestamp query heap", result);
        if (auto created = CreateAllocation(next_readbacks[queue], allocation,
                BufferDescription(static_cast<UINT64>(description.Count) * sizeof(std::uint64_t)),
                D3D12_RESOURCE_STATE_COPY_DEST); !created) return created;
    }
    for (std::size_t queue = 0; queue < queue_count; ++queue)
    {
        const auto result = next_readbacks[queue].resource->Map(
            0, &range, reinterpret_cast<void **>(&next_mapped[queue]));
        if (FAILED(result))
        {
            D3D12_RANGE no_write{};
            for (std::size_t mapped = 0; mapped < queue; ++mapped)
                next_readbacks[mapped].resource->Unmap(0, &no_write);
            return HResultFailure("Map frame timestamp readback", result);
        }
    }
    D3D12_RANGE no_write{};
    for (std::size_t queue = 0; queue < frame.mapped_timestamps.size(); ++queue)
        if (frame.mapped_timestamps[queue])
            frame.timestamp_readbacks[queue].resource->Unmap(0, &no_write);
    frame.timestamp_heaps = std::move(next_heaps);
    frame.timestamp_readbacks = std::move(next_readbacks);
    frame.mapped_timestamps = next_mapped;
    frame.timestamp_capacity = pass_count;
    return Result::Success();
}

#if defined(HS_DEVELOPMENT_TOOLS)
Result D3D12Renderer::Impl::PrepareTextureUploadTimestamps(FrameContext &frame)
{
    auto &timing = frame.texture_upload_timing;
    if (timing.mapped) return Result::Success();
    ComPtr<ID3D12QueryHeap> heap;
    D3D12_QUERY_HEAP_DESC description{};
    description.Type = D3D12_QUERY_HEAP_TYPE_COPY_QUEUE_TIMESTAMP;
    description.Count = static_cast<UINT>(timing.passes.size() * 2);
    auto result = device->CreateQueryHeap(&description, IID_PPV_ARGS(&heap));
    if (FAILED(result)) return HResultFailure("Create texture upload timestamp heap", result);
    AllocationResource readback;
    D3D12MA::ALLOCATION_DESC allocation{};
    allocation.HeapType = D3D12_HEAP_TYPE_READBACK;
    if (auto created = CreateAllocation(readback, allocation, BufferDescription(timing.passes.size() * 2 * sizeof(std::uint64_t)),
            D3D12_RESOURCE_STATE_COPY_DEST); !created) return created;
    D3D12_RANGE range{0, timing.passes.size() * 2 * sizeof(std::uint64_t)};
    std::uint64_t *mapped{};
    result = readback.resource->Map(0, &range, reinterpret_cast<void **>(&mapped));
    if (FAILED(result)) return HResultFailure("Map texture upload timestamp readback", result);
    timing.heap = std::move(heap);
    timing.readback = std::move(readback);
    timing.mapped = mapped;
    return Result::Success();
}
#endif

GpuFrameTiming D3D12Renderer::Impl::ReadFrameGpuTimings(const FrameContext &frame) const
{
    GpuPassTimings timings;
    if (!frame.mapped_timestamps[static_cast<std::size_t>(QueueHint::Direct)] ||
        !frame.mapped_timestamps[static_cast<std::size_t>(QueueHint::Compute)] ||
        !frame.timestamps_recorded || frame.timing_mode == GpuTimingMode::Off ||
        frame.timing_layout_generation == 0 || frame.timing_layout_capacity > frame.timestamp_capacity ||
        !frame.completion.IsSatisfiedBy(graph_queue_executor.Completed()))
        return timings;

    const auto publish = [&]() -> GpuFrameTiming {
#if defined(HS_DEVELOPMENT_TOOLS)
        if (frame.timing_mode == GpuTimingMode::Full && timings.completed_frame_id &&
            frame.timing_stream_published_frame_id != timings.completed_frame_id)
        {
            constexpr std::size_t frame_limit = 240, pass_limit = 262144;
            frame.timing_stream_published_frame_id = frame.submitted_frame_id;
            if (gpu_timing_stream_overflowed || pending_gpu_timings.size() >= frame_limit ||
                timings.passes.size() > pass_limit - pending_gpu_timing_passes)
                gpu_timing_stream_overflowed = true;
            else
            {
                pending_gpu_timing_passes += timings.passes.size();
                pending_gpu_timings.push_back(std::move(timings));
                return pending_gpu_timings.back();
            }
        }
#endif
        return timings;
    };
    timings.cpu_qpc_frequency = frame.cpu_qpc_frequency;
    timings.fence_completed = true;
    timings.completed_frame_id = frame.submitted_frame_id;
    timings.source_frame_id = frame.submitted_frame_id;
    timings.source_frame_sequence = frame.timing_source_sequence;
    timings.view_id = frame.submitted_view_id;
    timings.metric_kind = frame.timing_kind;
    timings.mode = frame.timing_mode;
    timings.metric_generation = frame.timing_generation;
    timings.timing_layout_generation = frame.timing_layout_generation;
    timings.resize_epoch = frame.timing_resize_epoch;
    timings.render_active = frame.timing_render_active;
    timings.quality_generation = frame.timing_quality_generation;
    timings.provider_generation = frame.timing_provider_generation;
    timings.main_view = frame.timing_main_view;
    timings.frame_generation_enabled = frame.timing_frame_generation_enabled;
    timings.cpu_recording_ms = frame.cpu_recording_ms;
    timings.cpu_recording_valid = frame.cpu_recording_ms_valid &&
        std::isfinite(frame.cpu_recording_ms) && frame.cpu_recording_ms >= 0.0f;
    timings.passes = frame.timestamp_passes;
    if (timings.passes.empty() || timings.passes.size() > frame.timestamp_capacity)
    {
        for (auto &pass : timings.passes) pass.measured = false;
        return publish();
    }

#if defined(HS_DEVELOPMENT_TOOLS)
    const auto regular_pass_count = timings.passes.size();
    if (frame.texture_upload_timing.recorded)
        timings.passes.insert(timings.passes.end(), frame.texture_upload_timing.passes.begin(),
            frame.texture_upload_timing.passes.begin() + frame.texture_upload_timing.count);
#endif
    constexpr std::uint32_t critical_begin_pass = 37;
    constexpr std::uint32_t critical_end_pass = 38;
    std::size_t begin_slot = timings.passes.size(), end_slot = timings.passes.size();
    bool duplicate_endpoint = false;
    bool pass_timings_valid = true;
    struct ClockCalibration
    {
        UINT64 gpu{}, cpu{};
        bool available{};
    };
    std::array<ClockCalibration, 3> calibrations{};
    LARGE_INTEGER qpc_frequency{};
    const bool qpc_available = frame.timing_mode == GpuTimingMode::Full &&
        QueryPerformanceFrequency(&qpc_frequency) && qpc_frequency.QuadPart > 0;
    // GetClockCalibration samples CPU/GPU counters together. No timestamps from
    // separate queue clocks are aligned without this actual native calibration.
    if (qpc_available)
        for (std::size_t index = 0; index < calibrations.size(); ++index)
        {
            auto &clock = calibrations[index];
            auto *native = graph_queue_executor.NativeQueue(static_cast<QueueHint>(index));
            clock.available = native && SUCCEEDED(native->GetClockCalibration(&clock.gpu, &clock.cpu));
        }
    for (std::size_t slot = 0; slot < timings.passes.size(); ++slot)
    {
        auto &pass = timings.passes[slot];
        if (pass.pass_id == critical_begin_pass)
        {
            duplicate_endpoint |= begin_slot != timings.passes.size();
            begin_slot = slot;
        }
        if (pass.pass_id == critical_end_pass)
        {
            duplicate_endpoint |= end_slot != timings.passes.size();
            end_slot = slot;
        }
        if (pass.queue == RenderQueue::Copy &&
            (frame.timing_mode != GpuTimingMode::Full || !copy_queue_timestamp_queries_supported))
        {
            pass.measured = false;
            continue; // Copy queue timestamps require OPTIONS3 support and Full capture.
        }
        if (!pass.measured) continue;
        const auto queue_index = static_cast<std::size_t>(pass.queue);
        std::uint32_t query_slot{}, capacity = frame.timing_layout_capacity;
        const std::uint64_t *mapped{};
        std::uint64_t frequency{};
#if defined(HS_DEVELOPMENT_TOOLS)
        if (slot >= regular_pass_count)
        {
            query_slot = static_cast<std::uint32_t>(slot - regular_pass_count);
            capacity = frame.texture_upload_timing.count;
            mapped = frame.texture_upload_timing.mapped;
            frequency = pass.timestamp_frequency;
        }
        else
#endif
        {
            query_slot = static_cast<std::uint32_t>(slot);
            if (queue_index < frame.mapped_timestamps.size()) mapped = frame.mapped_timestamps[queue_index];
            frequency = graph_queue_executor.TimestampFrequency(static_cast<QueueHint>(pass.queue));
        }
        if (query_slot >= capacity || !mapped)
        {
            pass.measured = false;
            pass_timings_valid = false;
            continue;
        }
        const auto begin = mapped[query_slot * 2];
        const auto end = mapped[query_slot * 2 + 1];
        pass.begin_ticks = begin;
        pass.end_ticks = end;
        pass.timestamp_frequency = frequency;
        if (end < begin || frequency == 0)
        {
            pass.measured = false;
            pass_timings_valid = false;
            continue;
        }
        const auto nanoseconds = static_cast<long double>(end - begin) *
            1'000'000'000.0L / frequency;
        if (!std::isfinite(nanoseconds) ||
            nanoseconds > static_cast<long double>(std::numeric_limits<std::uint64_t>::max()))
        {
            pass.measured = false;
            pass_timings_valid = false;
            continue;
        }
        pass.nanoseconds = static_cast<std::uint64_t>(nanoseconds);
        if (queue_index < calibrations.size() && calibrations[queue_index].available)
        {
            const auto &clock = calibrations[queue_index];
            const auto aligned = [&](UINT64 tick) {
                return static_cast<long double>(clock.cpu) +
                    (static_cast<long double>(tick) - static_cast<long double>(clock.gpu)) *
                    static_cast<long double>(qpc_frequency.QuadPart) / frequency;
            };
            const auto aligned_begin = aligned(begin), aligned_end = aligned(end);
            if (std::isfinite(aligned_begin) && std::isfinite(aligned_end) &&
                aligned_begin >= 0 && aligned_end >= aligned_begin &&
                aligned_end <= static_cast<long double>(std::numeric_limits<std::uint64_t>::max()))
            {
                pass.begin_qpc = static_cast<std::uint64_t>(aligned_begin);
                pass.end_qpc = static_cast<std::uint64_t>(aligned_end);
                pass.qpc_frequency = static_cast<std::uint64_t>(qpc_frequency.QuadPart);
                pass.clock_calibrated = true;
            }
        }
    }
    // Preserve independent pass diagnostics even when the critical-path sample
    // is unavailable. DRS requires critical_path_valid as well as completion.
    timings.pass_timings_valid = frame.timing_mode == GpuTimingMode::Full && pass_timings_valid;
    timings.valid = frame.timing_mode == GpuTimingMode::Full && pass_timings_valid;
#if defined(HS_DEVELOPMENT_TOOLS)
    if (timings.metric_kind == GpuFrameTimingKind::SourceOutputReady)
    {
        if (!duplicate_endpoint && end_slot != timings.passes.size())
        {
            const auto &ready = timings.passes[end_slot];
            if (ready.queue == RenderQueue::Direct && ready.measured && ready.timestamp_frequency)
            {
                timings.output_ready_ticks = ready.end_ticks;
                timings.output_ready_frequency = ready.timestamp_frequency;
                timings.output_ready_valid = true;
                timings.output_ready_qpc = ready.end_qpc;
                timings.output_ready_qpc_frequency = ready.qpc_frequency;
                timings.output_ready_clock_calibrated = ready.clock_calibrated;
                if (calibrations[0].available && qpc_available)
                {
                    timings.clock_gpu_after = calibrations[0].gpu;
                    timings.clock_cpu_after = calibrations[0].cpu;
                    timings.clock_gpu_frequency = ready.timestamp_frequency;
                    timings.clock_cpu_frequency = static_cast<std::uint64_t>(qpc_frequency.QuadPart);
                }
            }
        }
        const auto &before = frame.timing_clock_before[0];
        timings.clock_gpu_before = before.gpu;
        timings.clock_cpu_before = before.cpu;
        timings.clock_anchors_valid = before.valid && calibrations[0].available &&
            before.gpu_frequency == timings.clock_gpu_frequency &&
            before.cpu_frequency == timings.clock_cpu_frequency;

        std::vector<std::pair<std::uint64_t, std::uint64_t>> closure_intervals;
        bool closure_measured = frame.timing_closure_imports_ready && !frame.timing_closure_slots.empty();
        bool ready_in_closure = false;
        for (const auto slot : frame.timing_closure_slots)
        {
            if (slot >= timings.passes.size()) { closure_measured = false; break; }
            const auto &pass = timings.passes[slot];
            ready_in_closure |= slot == end_slot;
            const auto queue_index = static_cast<std::size_t>(pass.queue);
            if (!pass.measured || !pass.clock_calibrated ||
                queue_index >= frame.timing_clock_before.size() ||
                !frame.timing_clock_before[queue_index].valid ||
                !calibrations[queue_index].available ||
                !qpc_available || pass.qpc_frequency != static_cast<std::uint64_t>(qpc_frequency.QuadPart))
            {
                closure_measured = false;
                break;
            }
            const auto &anchor = frame.timing_clock_before[queue_index];
            const GpuClockCalibrationEvidence clock{anchor.gpu, anchor.cpu,
                calibrations[queue_index].gpu, calibrations[queue_index].cpu,
                anchor.gpu_frequency, anchor.cpu_frequency};
            if (anchor.gpu_frequency != pass.timestamp_frequency ||
                !QualifiedGpuClockInterval(clock, pass.begin_ticks, pass.end_ticks))
            {
                closure_measured = false;
                break;
            }
            closure_intervals.emplace_back(pass.begin_qpc, pass.end_qpc);
        }
        timings.closure_clock_valid = closure_measured && ready_in_closure;
        if (timings.closure_clock_valid)
        {
            std::sort(closure_intervals.begin(), closure_intervals.end());
            const auto first = closure_intervals.front().first;
            if (first < timings.output_ready_qpc && timings.output_ready_qpc_frequency)
            {
                timings.output_dependency_span_ms = static_cast<double>(
                    static_cast<long double>(timings.output_ready_qpc - first) * 1000.0L /
                    timings.output_ready_qpc_frequency);
                timings.closure_gap_checked = std::isfinite(timings.output_dependency_span_ms) &&
                    timings.output_dependency_span_ms > 0.0;
                timings.span_valid = timings.closure_gap_checked;
                const auto tolerance = std::max<std::uint64_t>(1, timings.output_ready_qpc_frequency / 20'000);
                auto covered_until = closure_intervals.front().second;
                timings.closure_span_gap = false;
                for (std::size_t index = 1; index < closure_intervals.size(); ++index)
                {
                    const auto [begin, end] = closure_intervals[index];
                    if (begin > covered_until && begin - covered_until > tolerance)
                        timings.closure_span_gap = true;
                    covered_until = std::max(covered_until, end);
                }
                if (covered_until < timings.output_ready_qpc &&
                    timings.output_ready_qpc - covered_until > tolerance)
                    timings.closure_span_gap = true;
            }
        }

        SourceTimingEndpoint current;
        current.view_id = timings.view_id;
        current.source_frame_id = timings.source_frame_id;
        current.source_frame_sequence = timings.source_frame_sequence;
        current.metric_generation = timings.metric_generation;
        current.quality_generation = timings.quality_generation;
        current.provider_generation = timings.provider_generation;
        current.render_active = timings.render_active;
        current.completed = timings.fence_completed;
        current.main_view = timings.main_view;
        current.generated = timings.generated_frame;
        current.ready_tick = timings.output_ready_ticks;
        current.ready_frequency = timings.output_ready_frequency;
        current.ready_qpc = timings.output_ready_qpc;
        current.qpc_frequency = timings.output_ready_qpc_frequency;
        current.ready_valid = timings.output_ready_valid;
        current.clock_anchors_valid = timings.clock_anchors_valid;
        current.clock = {timings.clock_gpu_before, timings.clock_cpu_before,
            timings.clock_gpu_after, timings.clock_cpu_after,
            timings.clock_gpu_frequency, timings.clock_cpu_frequency};
        current.gpu_backlog_proven = frame.timing_backlog_at_submit;
        current.closure_span_valid = timings.span_valid;
        current.closure_clock_valid = timings.closure_clock_valid;
        current.closure_gap_checked = timings.closure_gap_checked;
        current.closure_span_gap = timings.closure_span_gap;
        current.closure_span_ms = timings.output_dependency_span_ms;
        auto &history = timing_previous_source_endpoints[timings.view_id];
        if (history.latest.source_frame_id &&
            history.latest.qpc_frequency == current.qpc_frequency &&
            history.latest.ready_qpc && frame.timing_execute_begin_qpc &&
            frame.timing_execute_end_qpc >= frame.timing_execute_begin_qpc)
        {
            const auto prior_ready = history.latest.ready_qpc;
            if (frame.timing_execute_end_qpc <= prior_ready)
                current.cadence_exclusions_valid = true;
            else if (frame.timing_execute_begin_qpc >= prior_ready)
            {
                current.cadence_exclusions_valid = true;
                current.cpu_supply_gap = true;
            }
        }
        DynamicResolutionSample sample;
        if (history.latest.source_frame_id == current.source_frame_id)
            sample = history.qualified;
        else if (history.latest.source_frame_id < current.source_frame_id)
        {
            sample = QualifySourceTiming(current,
                history.latest.source_frame_id ? &history.latest : nullptr);
            history = {current, sample};
        }
        else
            sample = QualifySourceTiming(current, nullptr);
        timings.calibration_valid = sample.calibration_valid;
        timings.calibration_drift = sample.calibration_drift;
        timings.cadence_valid = sample.cadence_valid;
        timings.source_ready_cadence_ms = sample.source_ready_cadence_ms;
        timings.span_valid = sample.span_valid;
        timings.output_dependency_span_ms = sample.output_dependency_span_ms;
        timings.gpu_backlog_proven = sample.gpu_backlog_proven;
        timings.cadence_gap = sample.cadence_gap;
        timings.closure_span_gap = sample.closure_span_gap;
        timings.cadence_exclusions_valid = current.cadence_exclusions_valid;
        timings.cpu_supply_gap = current.cpu_supply_gap;
        timings.pacing_gap = current.pacing_gap;
        return publish();
    }
#endif
    if (timings.metric_kind != GpuFrameTimingKind::ReferenceGraphSpan &&
        timings.metric_kind != GpuFrameTimingKind::OutputDependencyInterval)
        return publish();
    if (!pass_timings_valid || duplicate_endpoint || begin_slot == timings.passes.size() ||
        end_slot == timings.passes.size())
        return publish();

    const auto &begin_pass = timings.passes[begin_slot];
    const auto &end_pass = timings.passes[end_slot];
    if (begin_pass.queue != RenderQueue::Direct || end_pass.queue != RenderQueue::Direct ||
        !begin_pass.measured || !end_pass.measured)
        return publish();
    const auto direct_frequency = begin_pass.timestamp_frequency;
    if (direct_frequency == 0 || end_pass.timestamp_frequency != direct_frequency)
        return publish();

    // Both endpoints share the Direct queue clock. ReferenceGraphSpan is retained
    // for explicit legacy diagnostics. OutputDependencyInterval ends at the
    // Present read of the output and excludes unrelated work outside its closure.
    const auto begin = begin_pass.begin_ticks;
    const auto end = end_pass.end_ticks;
    if (end <= begin) return publish();
    timings.critical_path_ms = static_cast<double>(
        static_cast<long double>(end - begin) * 1000.0L / direct_frequency);
    timings.critical_path_valid = std::isfinite(timings.critical_path_ms) &&
        timings.critical_path_ms > 0.0;
    timings.gpu_limited = timings.critical_path_valid && timings.cpu_recording_valid &&
        timings.critical_path_ms >= timings.cpu_recording_ms;
    if (frame.timing_mode == GpuTimingMode::Critical)
        timings.valid = timings.critical_path_valid;
    return publish();
}

Result D3D12Renderer::Impl::WaitForFrame(FrameContext &frame)
{
    if (static_scene_fence_unreliable)
        return Result::Failure(ErrorCode::InvalidState, "hs_renderer_d3d12",
                               "A submitted frame has no reliable completion fence.");
    auto completion = frame.completion;
    completion.Merge(frame.skin_cache_use_completion);
    return graph_queue_executor.Wait(completion);
}

void D3D12Renderer::Impl::InitializeCanonicalDescriptors(ID3D12DescriptorHeap *heap) const noexcept
{
    for (const auto &bank : geometry_page_descriptor_banks) bank.publish_dirty = true;
    StartupOperationScope startup_timing(RendererStartupOperation::DescriptorWrite);
    D3D12_SHADER_RESOURCE_VIEW_DESC empty{};
    empty.Format = DXGI_FORMAT_R32_UINT;
    empty.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
    empty.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    empty.Buffer.NumElements = 1;
    const auto heap_start = heap->GetCPUDescriptorHandleForHeapStart();
    auto destination = heap_start;
    const auto stride = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    // SRV is the default for texture/geometry slots. Root tables also declare
    // CBVs and UAVs even when their feature is inactive; initialize those types
    // below before a complete-bank copy can publish or clone the table.
    for (UINT index = 0; index < kTextureDescriptorCount; ++index)
    {
        device->CreateShaderResourceView(nullptr, &empty, destination);
        destination.ptr += stride;
    }

    // These are the non-SRV slots of root table32 in CreatePipelines. Active
    // services replace the nulls with their native resource views, retaining
    // the existing waited frame-bank leases and immutable pass suffixes.
    struct UavRange { UINT offset, count; };
    constexpr std::array uav_ranges{
        UavRange{kVisibilityUavDescriptorOffset, kVisibilityUavDescriptorCount},
        UavRange{kTextureFeedbackDescriptorOffset + 1, kTextureFeedbackBindingCount},
        UavRange{kDecalSurfaceDescriptorOffset + kDecalSurfaceUavOffset, kDecalSurfaceUavCount}};
    D3D12_UNORDERED_ACCESS_VIEW_DESC empty_uav{};
    empty_uav.Format = DXGI_FORMAT_R32_UINT;
    empty_uav.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
    empty_uav.Buffer.NumElements = 1;
    const auto cpu = [&](UINT offset) {
        auto handle = heap_start;
        handle.ptr += SIZE_T(offset) * stride;
        return handle;
    };
    const auto create_null_texture = [&](UINT offset, D3D12_SRV_DIMENSION dimension,
                                         DXGI_FORMAT format) {
        D3D12_SHADER_RESOURCE_VIEW_DESC view{};
        view.Format = format;
        view.ViewDimension = dimension;
        view.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        if (dimension == D3D12_SRV_DIMENSION_TEXTURE2D)
            view.Texture2D.MipLevels = 1;
        else if (dimension == D3D12_SRV_DIMENSION_TEXTURE2DARRAY)
        {
            view.Texture2DArray.MipLevels = 1;
            view.Texture2DArray.ArraySize = 1;
        }
        else if (dimension == D3D12_SRV_DIMENSION_TEXTURE3D)
            view.Texture3D.MipLevels = 1;
        device->CreateShaderResourceView(nullptr, &view, cpu(offset));
    };

    create_null_texture(kDecalSurfaceDescriptorOffset + kDecalSurfaceExportOffset + 3u,
        D3D12_SRV_DIMENSION_TEXTURE2D, DXGI_FORMAT_R16G16B16A16_FLOAT);
    D3D12_SHADER_RESOURCE_VIEW_DESC terrain_sections_null{};
    terrain_sections_null.Shader4ComponentMapping=D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    terrain_sections_null.ViewDimension=D3D12_SRV_DIMENSION_BUFFER;
    terrain_sections_null.Buffer.NumElements=1;terrain_sections_null.Buffer.StructureByteStride=sizeof(GpuTerrainSection);
    device->CreateShaderResourceView(nullptr,&terrain_sections_null,cpu(kTerrainPageDescriptorOffset+HS_TERRAIN_SECTION_SRV));
    terrain_sections_null.Buffer.StructureByteStride=sizeof(GpuTerrainPlaneMip);
    device->CreateShaderResourceView(nullptr,&terrain_sections_null,cpu(kTerrainPageDescriptorOffset+HS_TERRAIN_MIP_SRV));
    for (UINT plane = 0; plane < kTerrainPagePlaneCapacity; ++plane)
        create_null_texture(kTerrainPageDescriptorOffset+HS_TERRAIN_PLANE_SRV+plane,D3D12_SRV_DIMENSION_TEXTURE2D,
            plane%3==0 ? DXGI_FORMAT_BC7_UNORM_SRGB : DXGI_FORMAT_BC7_UNORM);
    D3D12_UNORDERED_ACCESS_VIEW_DESC terrain_requests_null{};
    terrain_requests_null.Format=DXGI_FORMAT_R32_UINT;
    terrain_requests_null.ViewDimension=D3D12_UAV_DIMENSION_BUFFER;
    terrain_requests_null.Buffer.NumElements=HS_TERRAIN_PAGE_TILE_CAPACITY;
    device->CreateUnorderedAccessView(nullptr,nullptr,&terrain_requests_null,
        cpu(kTerrainPageDescriptorOffset+HS_TERRAIN_REQUEST_DESCRIPTOR));
    constexpr std::array post_table_offsets{
        0u, kToneMapInputDescriptorOffset, kFxaaInputDescriptorOffset};
    for (const auto table_offset : post_table_offsets)
        for (UINT index = 0; index < kPostTextureDescriptorCount; ++index)
            create_null_texture(table_offset + index, D3D12_SRV_DIMENSION_TEXTURE2D,
                                kPostTextureSrvFormats[index]);

    UINT texture_offset = kPostTextureDescriptorCount;
    for (UINT index = 0; index < kCharacterDescriptorCount; ++index)
        create_null_texture(texture_offset++, kCharacterSrvDimensions[index],
                            kCharacterSrvFormats[index]);
    for (UINT index = 0; index < kMonsterPbrDescriptorCount; ++index)
        create_null_texture(texture_offset++, kMonsterPbrSrvDimensions[index],
                            kMonsterPbrSrvFormats[index]);
    for (UINT index = 0; index < kEnvironmentDescriptorCount; ++index)
        create_null_texture(texture_offset++, kEnvironmentSrvDimensions[index],
                            kEnvironmentSrvFormats[index]);
    create_null_texture(texture_offset++, D3D12_SRV_DIMENSION_TEXTURE2D,
                        DXGI_FORMAT_R8G8B8A8_UNORM); // VfxGradientLut
    create_null_texture(texture_offset++, D3D12_SRV_DIMENSION_TEXTURE2DARRAY,
                        DXGI_FORMAT_R8G8B8A8_UNORM); // RibbonDetail
    create_null_texture(texture_offset++, D3D12_SRV_DIMENSION_TEXTURE2DARRAY,
                        DXGI_FORMAT_R8_UNORM); // VfxAuthoredMask
    create_null_texture(texture_offset++, D3D12_SRV_DIMENSION_TEXTURE2D,
                        DXGI_FORMAT_R8G8B8A8_UNORM); // VfxNoiseBasis
    for (UINT index = 0; index < 3; ++index)
        create_null_texture(texture_offset++, D3D12_SRV_DIMENSION_TEXTURE2DARRAY,
                            index == 2 ? DXGI_FORMAT_R16G16_FLOAT
                                       : DXGI_FORMAT_R8G8B8A8_UNORM); // VfxSmoke

    device->CreateConstantBufferView(nullptr, cpu(kVolumetricDescriptorOffset));
    for (const auto range : uav_ranges)
        for (UINT index = 0; index < range.count; ++index)
            device->CreateUnorderedAccessView(nullptr, nullptr, &empty_uav, cpu(range.offset + index));

    for (UINT index = VmSrvDepth; index < VmSrvHeroes; ++index)
    {
        const UINT offset = kVolumetricDescriptorOffset + index + VmSrvDescriptorDepth;
        const auto format = index == VmSrvDepth || index == VmSrvPhase || index == VmSrvPreviousDepth ||
                            index == VmSrvCompactShadow || index == VmSrvColumnDepth
            ? DXGI_FORMAT_R32_FLOAT : DXGI_FORMAT_R32G32B32A32_FLOAT;
        if (index == VmSrvVolumes)
        {
            D3D12_SHADER_RESOURCE_VIEW_DESC view{};
            view.Format = DXGI_FORMAT_UNKNOWN;
            view.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
            view.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
            view.Buffer.NumElements = 1;
            view.Buffer.StructureByteStride = sizeof(VolumetricVolume);
            device->CreateShaderResourceView(nullptr, &view, cpu(offset));
        }
        else
        {
            const auto dimension = index == VmSrvDepth || index == VmSrvHdr || index == VmSrvPreviousDepth ||
                                   index == VmSrvCompactShadow || index == VmSrvColumnDepth
                ? D3D12_SRV_DIMENSION_TEXTURE2D : D3D12_SRV_DIMENSION_TEXTURE3D;
            create_null_texture(offset, dimension, index == VmSrvHdr
                ? DXGI_FORMAT_R16G16B16A16_FLOAT : format);
        }
    }
    for (UINT index = VmSrvHeroes; index < VmSrvCount; ++index)
    {
        const UINT offset = kVolumetricDescriptorOffset + VmSrvDescriptorHeroes + index - VmSrvHeroes;
        if (index == VmSrvHeroes)
        {
            D3D12_SHADER_RESOURCE_VIEW_DESC view{};
            view.Format = DXGI_FORMAT_UNKNOWN;
            view.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
            view.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
            view.Buffer.NumElements = 1;
            view.Buffer.StructureByteStride = sizeof(VolumetricHeroVolume);
            device->CreateShaderResourceView(nullptr, &view, cpu(offset));
        }
        else
            create_null_texture(offset, index == VmSrvBlueNoise ? D3D12_SRV_DIMENSION_TEXTURE2DARRAY
                                                                 : D3D12_SRV_DIMENSION_TEXTURE3D,
                index == VmSrvBlueNoise ? DXGI_FORMAT_R8_UNORM : DXGI_FORMAT_R8G8B8A8_UNORM);
    }
    for (UINT index = 0; index < VmUavCount; ++index)
    {
        D3D12_UNORDERED_ACCESS_VIEW_DESC view{};
        view.Format = index == VmUavPhase || index == VmUavColumnDepth
            ? DXGI_FORMAT_R32_FLOAT : DXGI_FORMAT_R32G32B32A32_FLOAT;
        if (index == VmUavResolved) view.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
        view.ViewDimension = index == VmUavColumnDepth || index == VmUavResolved
            ? D3D12_UAV_DIMENSION_TEXTURE2D : D3D12_UAV_DIMENSION_TEXTURE3D;
        if (view.ViewDimension == D3D12_UAV_DIMENSION_TEXTURE3D) view.Texture3D.WSize = 1;
        device->CreateUnorderedAccessView(nullptr, nullptr, &view,
            cpu(kVolumetricDescriptorOffset + VmUavDescriptorMedium + index));
    }

    for (const auto &copy : kVolumetricFrameInputCopies)
        device->CopyDescriptorsSimple(copy.count, cpu(kVolumetricDescriptorOffset + copy.target),
            cpu(copy.source), D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);

    InitializeNullTranslucencyDescriptors(device.Get(), cpu(kLayeredTranslucencyDescriptorOffset), stride);

    // Every frame starts with the same typed descriptors in the CPU heap.
    for (UINT frame = 1; frame < kFrameCount; ++frame)
        device->CopyDescriptorsSimple(kTextureDescriptorCount, cpu(frame * kTextureDescriptorCount),
            heap_start, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
}
void D3D12Renderer::Impl::PublishFrameDescriptors(std::uint32_t slot, D3D12_CPU_DESCRIPTOR_HANDLE decals,
    D3D12_CPU_DESCRIPTOR_HANDLE translucency, D3D12_CPU_DESCRIPTOR_HANDLE volumetrics) const noexcept
{
    StartupOperationScope startup_timing(RendererStartupOperation::DescriptorWrite);
    auto source = srv_cpu_heap->GetCPUDescriptorHandleForHeapStart();
    auto destination = srv_heap->GetCPUDescriptorHandleForHeapStart();
    const auto offset = static_cast<SIZE_T>(slot) * kTextureDescriptorCount * srv_stride;
    source.ptr += offset; destination.ptr += offset;
    const auto frame = [&](UINT index) { return D3D12_CPU_DESCRIPTOR_HANDLE{source.ptr + SIZE_T(index) * srv_stride}; };
    // Geometry page views change only when pages do; skip republishing that
    // range (UE keeps bindless descriptors persistent the same way).
    constexpr UINT geometry_begin = kGeometryDescriptorOffset + 1;
    constexpr UINT geometry_end = kGeometryDescriptorOffset + kGeometryDescriptorCount;
    static_assert(geometry_end <= kVolumetricDescriptorOffset);
    const auto &bank = geometry_page_descriptor_banks[slot];
    const bool skip_geometry = !bank.publish_dirty;
    bank.publish_dirty = false;
    if (skip_geometry)
    {
        auto tail_destination = destination;
        tail_destination.ptr += SIZE_T(geometry_end) * srv_stride;
        device->CopyDescriptorsSimple(geometry_begin, destination, source,
            D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
        destination = tail_destination;
    }
    const UINT first = skip_geometry ? geometry_end : 0u;
    if (!decals.ptr && !translucency.ptr && !volumetrics.ptr)
    {
        device->CopyDescriptorsSimple(kTextureDescriptorCount - first, destination, frame(first),
            D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
        return;
    }
    constexpr UINT after_volume = kVolumetricDescriptorOffset + kVolumetricDescriptorCount;
    const D3D12_CPU_DESCRIPTOR_HANDLE sources[]{frame(first), volumetrics.ptr ? volumetrics : frame(kVolumetricDescriptorOffset),
        frame(after_volume), decals.ptr ? decals : frame(kDecalSurfaceDescriptorOffset),
        translucency.ptr ? translucency : frame(kLayeredTranslucencyDescriptorOffset), frame(kViewSkinDescriptorOffset)};
    const UINT counts[]{kVolumetricDescriptorOffset - first, kVolumetricDescriptorCount, kDecalSurfaceDescriptorOffset - after_volume,
        kDecalSurfaceDescriptorCount, kLayeredTranslucencyDescriptorsPerFrame, kTextureDescriptorCount - kViewSkinDescriptorOffset};
    const UINT destination_count = kTextureDescriptorCount - first;
    device->CopyDescriptors(1, &destination, &destination_count, static_cast<UINT>(std::size(sources)), sources, counts,
        D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
}

Result D3D12Renderer::Impl::WaitForGpu()
{
    StartupOperationScope startup_timing(RendererStartupOperation::GpuCompletionAdmission);
    // Utility upload/capture work uses a separate Direct fence; destruction
    // additionally requires the graph's Compute and Copy timelines to drain.
    if (graph_queue_executor.NativeQueue(QueueHint::Direct))
        if (auto result = graph_queue_executor.Drain(); !result) return result;
    // Initialization may fail after creating a provider but before utility
    // queue/fence creation. No utility submission can exist in that state.
    if (!queue || !fence) return Result::Success();
    const auto value = next_fence++;
    auto result = queue->Signal(fence.Get(), value);
    if (FAILED(result))
    {
        return CheckDevice(result, "Queue signal");
    }
    auto completed = fence->GetCompletedValue();
    if (completed == UINT64_MAX)
        return CheckDevice(DXGI_ERROR_DEVICE_REMOVED, "Read utility completion fence");
    if (completed < value)
    {
        result = fence->SetEventOnCompletion(value, fence_event);
        if (FAILED(result))
        {
            return HResultFailure("SetEventOnCompletion", result);
        }
        const auto waited = MeasureStartupOperation(RendererStartupOperation::GpuFenceWait, [&] { return WaitForSingleObject(fence_event, INFINITE); });
        if (waited != WAIT_OBJECT_0)
            return HResultFailure("Wait for utility completion fence",
                waited == WAIT_FAILED ? HRESULT_FROM_WIN32(GetLastError()) : E_FAIL);
    }
    if (device && FAILED(device->GetDeviceRemovedReason()))
        return CheckDevice(device->GetDeviceRemovedReason(), "Complete utility queue drain");
    completed = fence->GetCompletedValue();
    if (completed == UINT64_MAX || completed < value)
        return Result::Failure(ErrorCode::InvalidState, "hs_renderer_d3d12",
                               "Utility queue drain has no reliable post-work fence completion.");
    return Result::Success();
}

void D3D12Renderer::Impl::TransitionTexture(ID3D12Resource *resource,
                                            D3D12_RESOURCE_STATES before,
                                            D3D12_RESOURCE_STATES after,
                                            D3D12_BARRIER_LAYOUT before_layout,
                                            D3D12_BARRIER_LAYOUT after_layout)
{
    if (enhanced)
    {
        const auto texture_access = [](D3D12_RESOURCE_STATES state) {
            auto access = D3D12_BARRIER_ACCESS_COMMON;
            if ((state & D3D12_RESOURCE_STATE_RENDER_TARGET) != 0)
                access |= D3D12_BARRIER_ACCESS_RENDER_TARGET;
            if ((state & D3D12_RESOURCE_STATE_UNORDERED_ACCESS) != 0)
                access |= D3D12_BARRIER_ACCESS_UNORDERED_ACCESS;
            if ((state & D3D12_RESOURCE_STATE_COPY_SOURCE) != 0)
                access |= D3D12_BARRIER_ACCESS_COPY_SOURCE;
            if ((state & D3D12_RESOURCE_STATE_COPY_DEST) != 0)
                access |= D3D12_BARRIER_ACCESS_COPY_DEST;
            if ((state & D3D12_RESOURCE_STATE_DEPTH_READ) != 0)
                access |= D3D12_BARRIER_ACCESS_DEPTH_STENCIL_READ;
            if ((state & D3D12_RESOURCE_STATE_DEPTH_WRITE) != 0)
                access |= D3D12_BARRIER_ACCESS_DEPTH_STENCIL_WRITE;
            if ((state & D3D12_RESOURCE_STATE_SHADING_RATE_SOURCE) != 0)
                access |= D3D12_BARRIER_ACCESS_SHADING_RATE_SOURCE;
            if ((state & (D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE |
                          D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE)) != 0)
                access |= D3D12_BARRIER_ACCESS_SHADER_RESOURCE;
            return access;
        };
        D3D12_TEXTURE_BARRIER barrier{};
        // COMMON and PRESENT alias zero; either can follow earlier copy work.
        barrier.SyncBefore = D3D12_BARRIER_SYNC_ALL;
        barrier.SyncAfter = D3D12_BARRIER_SYNC_ALL;
        barrier.AccessBefore = texture_access(before);
        barrier.AccessAfter = texture_access(after);
        barrier.LayoutBefore = before_layout;
        barrier.LayoutAfter = after_layout;
        barrier.pResource = resource;
        const auto description = resource->GetDesc();
        barrier.Subresources = {0, description.MipLevels, 0, description.DepthOrArraySize, 0, 1};
        D3D12_BARRIER_GROUP group{D3D12_BARRIER_TYPE_TEXTURE, 1};
        group.pTextureBarriers = &barrier;
        enhanced_command_list->Barrier(1, &group);
    }
    else
    {
        D3D12_RESOURCE_BARRIER barrier{};
        barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        barrier.Transition = {resource, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, before, after};
        command_list->ResourceBarrier(1, &barrier);
    }
}

void D3D12Renderer::Impl::TransitionBuffer(ID3D12Resource *resource,
                                           D3D12_RESOURCE_STATES before,
                                           D3D12_RESOURCE_STATES after,
                                           D3D12_BARRIER_SYNC before_sync,
                                           D3D12_BARRIER_SYNC after_sync,
                                           D3D12_BARRIER_ACCESS before_access,
                                           D3D12_BARRIER_ACCESS after_access)
{
    if (enhanced)
    {
        D3D12_BUFFER_BARRIER barrier{};
        barrier.SyncBefore = before_sync;
        barrier.SyncAfter = after_sync;
        barrier.AccessBefore = before_access;
        barrier.AccessAfter = after_access;
        barrier.pResource = resource;
        barrier.Offset = 0;
        barrier.Size = UINT64_MAX;
        D3D12_BARRIER_GROUP group{D3D12_BARRIER_TYPE_BUFFER, 1};
        group.pBufferBarriers = &barrier;
        enhanced_command_list->Barrier(1, &group);
    }
    else
    {
        D3D12_RESOURCE_BARRIER barrier{};
        barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        barrier.Transition = {resource, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, before, after};
        command_list->ResourceBarrier(1, &barrier);
    }
}


} // namespace hs
