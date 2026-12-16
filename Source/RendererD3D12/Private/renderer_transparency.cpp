#include "renderer_transparency_targets.hpp"

#include <algorithm>
#include <utility>

namespace hs
{
using namespace translucency_detail;

namespace
{
void ReadMotion(PassBuilder &pass, const LayeredTranslucencyInputs &inputs)
{
    if (inputs.previous_instances.resource) pass.Read(inputs.previous_instances, Access::VertexShaderRead);
    if (inputs.previous_skin.resource) pass.Read(inputs.previous_skin, Access::VertexShaderRead);
}
bool Fits(const LayeredTranslucencyGuide &guide, ViewExtent active, DXGI_FORMAT format)
{
    if (!guide.resource || !guide.version.resource || guide.version.resource.kind != ResourceKind::Texture)
        return false;
    const auto desc = guide.resource->GetDesc();
    return desc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D && desc.DepthOrArraySize == 1 &&
        desc.SampleDesc.Count == 1 && desc.Width >= active.width && desc.Height >= active.height && desc.Format == format;
}
bool FitsDepth(const LayeredTranslucencyGuide &guide, ViewExtent active)
{
    if (!guide.resource || !guide.version.resource || guide.version.resource.kind != ResourceKind::Texture)
        return false;
    const auto desc = guide.resource->GetDesc();
    return desc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D && desc.DepthOrArraySize == 1 &&
        desc.SampleDesc.Count == 1 && desc.Width >= active.width && desc.Height >= active.height &&
        (desc.Format == DXGI_FORMAT_R32_TYPELESS || desc.Format == DXGI_FORMAT_D32_FLOAT ||
         desc.Format == DXGI_FORMAT_R32_FLOAT);
}
} // namespace

Result TranslucencySystem::RegisterLayers(RenderGraphBuilder &graph,
    const LayeredTranslucencyInputs &inputs, LayeredTranslucencyOutputs &outputs,
    LayeredTranslucencyLayout &layout)
{
    return RegisterLayersImpl(graph, inputs, outputs, &layout, nullptr);
}

Result TranslucencySystem::BindRetainedLayers(RenderGraphBuilder &graph,
    const LayeredTranslucencyInputs &inputs, const LayeredTranslucencyLayout &layout,
    LayeredTranslucencyOutputs &outputs)
{
    return RegisterLayersImpl(graph, inputs, outputs, nullptr, &layout);
}

Result TranslucencySystem::RegisterComposition(RenderGraphBuilder &graph,
    const LayeredTranslucencyGuide &background, LayeredTranslucencyOutputs &outputs,
    LayeredTranslucencyLayout &layout)
{
    return RegisterCompositionImpl(graph, background, outputs, &layout, nullptr);
}

Result TranslucencySystem::BindRetainedComposition(RenderGraphBuilder &graph,
    const LayeredTranslucencyGuide &background, const LayeredTranslucencyLayout &layout,
    LayeredTranslucencyOutputs &outputs)
{
    return RegisterCompositionImpl(graph, background, outputs, nullptr, &layout);
}

bool TranslucencySystem::MatchesShape(const LayeredTranslucencyLayout &layout,
    bool has_water, bool has_slimes, std::size_t diagnostic_contributor_count) const noexcept
{
    const auto storage = impl_->targets;
#if defined(HS_DEVELOPMENT_TOOLS)
    const bool capture_work = storage && static_cast<bool>(storage->work);
#else
    constexpr bool capture_work = false;
#endif
    if (!storage || !storage->enabled || !storage->usable ||
        !layout.target_generation || layout.target_generation != storage->generation ||
        layout.layer_count != storage->layer_count ||
        layout.capture_work != capture_work ||
        layout.has_water != has_water ||
        layout.has_slimes != has_slimes)
        return false;
#if defined(HS_DEVELOPMENT_TOOLS)
    if (storage->work)
    {
        if (diagnostic_contributor_count != layout.work.contributor_count ||
            diagnostic_contributor_count > layout.work.argument_versions.size()) return false;
    }
#else
    (void)diagnostic_contributor_count;
#endif
    return true;
}

Result TranslucencySystem::RegisterLayersImpl(RenderGraphBuilder &graph,
    const LayeredTranslucencyInputs &inputs, LayeredTranslucencyOutputs &outputs,
    LayeredTranslucencyLayout *layout, const LayeredTranslucencyLayout *retained)
{
    outputs = {};
    auto storage = impl_->targets;
    if (!storage) return Failure(ErrorCode::InvalidState, "Prepare and commit translucency before registration.");
    if (!storage->enabled || (!inputs.has_water && !inputs.has_slimes)) return Result::Success();
    if (impl_->pending.graph || !storage->usable)
        return Failure(ErrorCode::InvalidState, "Translucency is pending or its previous graph failed.");
    const auto active = inputs.render_active;
#if defined(HS_DEVELOPMENT_TOOLS)
    const bool capture_work = static_cast<bool>(storage->work);
#else
    constexpr bool capture_work = false;
#endif
    if (retained)
    {
        const std::array current{inputs.opaque_depth.version, inputs.hdr.version};
        if (retained->target_generation != storage->generation ||
            retained->layer_count != storage->layer_count ||
            retained->capture_work != capture_work ||
            retained->has_water != inputs.has_water ||
            retained->has_slimes != inputs.has_slimes ||
            inputs.previous_instances != retained->previous_instances ||
            inputs.previous_skin != retained->previous_skin ||
            !std::ranges::equal(inputs.scene_reads, retained->scene_reads))
            return Failure(ErrorCode::InvalidState, "Translucency retained topology variant changed.");
        if (current != retained->inputs)
            return Failure(ErrorCode::InvalidState, "Translucency retained input version changed.");
    }
    if (!ValidExtent(active) || active.width > storage->capacity.width || active.height > storage->capacity.height ||
        inputs.frame_slot >= storage->frame_slot_count || !storage->slot_completion[inputs.frame_slot].IsSatisfiedBy(inputs.completed) ||
        !FitsDepth(inputs.opaque_depth, active) || !Fits(inputs.hdr, active, kColor) ||
        !inputs.opaque_readonly_dsv.ptr || !inputs.shader_heap ||
        !inputs.table_gpu.ptr || inputs.descriptor_stride != storage->srv_stride || !inputs.draw)
        return Failure(ErrorCode::InvalidArgument, "Translucency frame, guides, native table or draw callback is invalid.");
    const auto heap = inputs.shader_heap->GetDesc();
    const auto heapGpu = inputs.shader_heap->GetGPUDescriptorHandleForHeapStart().ptr;
    const auto heapBytes = UINT64(heap.NumDescriptors) * inputs.descriptor_stride;
    if (heap.Type != D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV || !(heap.Flags & D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE) ||
        inputs.table_gpu.ptr < heapGpu || (inputs.table_gpu.ptr - heapGpu) % inputs.descriptor_stride != 0 ||
        heapBytes < UINT64(kLayeredTranslucencyDescriptorsPerFrame) * inputs.descriptor_stride ||
        inputs.table_gpu.ptr - heapGpu > heapBytes - UINT64(kLayeredTranslucencyDescriptorsPerFrame) * inputs.descriptor_stride)
        return Failure(ErrorCode::InvalidArgument, "Translucency descriptor suffix does not fit its native shader heap.");

    Impl::Pending pending;
    pending.graph = &graph;
    pending.targets = storage;
    pending.inputs = inputs;
    pending.shader_heap = inputs.shader_heap;
    pending.will_init_mlab_count = inputs.has_slimes && !storage->mlab_count_initialized;
    pending.will_init_guides = (inputs.has_water || inputs.has_slimes) && !storage->guides_initialized;
    pending.will_init_color = (inputs.has_water || inputs.has_slimes) && !storage->color_initialized;

    if (layout)
    {
        *layout = {};
        layout->target_generation = storage->generation;
        layout->layer_count = storage->layer_count;
        layout->capture_work = capture_work;
        layout->has_water = inputs.has_water;
        layout->has_slimes = inputs.has_slimes;
        layout->inputs = {inputs.opaque_depth.version, inputs.hdr.version};
        layout->scene_reads.assign(inputs.scene_reads.begin(), inputs.scene_reads.end());
        layout->previous_instances = inputs.previous_instances;
        layout->previous_skin = inputs.previous_skin;
    }

    const auto certify = [&](AllocationResource &resource) {
        return resource.EnsureNativeContract(storage->device.Get());
    };
    if (inputs.has_slimes)
        for (auto *resource : {&storage->mlab_nodes, &storage->mlab_count})
            if (auto certified = certify(*resource); !certified) return certified;
    for (auto &guide : storage->guides)
        if (auto certified = certify(guide); !certified) return certified;
    if (auto certified = certify(storage->color); !certified) return certified;

#if defined(HS_DEVELOPMENT_TOOLS)
    if (storage->work)
    {
        if (auto collected = storage->work->Collect(inputs.completed, impl_->completed_work); !collected) return collected;
        const auto begun = retained
            ? storage->work->BindRetainedBegin(graph, inputs, retained->work)
            : storage->work->Begin(graph, inputs, layout ? &layout->work : nullptr);
        if (!begun) return begun;
    }
#endif

    bool imports_valid = true;
    auto import = [&](AllocationResource &resource, std::string_view name, TextureHandle saved = {}) {
        const auto external = ExternalTexture{resource.resource.Get(), resource.graph_completion,
            resource.graph_queue, {}, resource.NativeContract()};
        const auto handle = retained ? saved : graph.ImportTexture(external, resource.graph_access, name);
        if (retained && !graph.BindTexture(handle, external, resource.graph_access))
            imports_valid = false;
        pending.imports.push_back({&resource, handle});
        return graph.Version(handle);
    };

    std::array<ResourceVersion, 6> guide_versions;
    static constexpr std::array<const char *, 6> kGuideNames{
        "Translucency.GuideDepth", "Translucency.GuideMotion", "Translucency.GuideHistory",
        "Translucency.GuideClass", "Translucency.GuideMetadata", "Translucency.GuideTransport"};
    for (std::uint32_t i = 0; i < 6; ++i)
    {
        guide_versions[i] = import(storage->guides[i], kGuideNames[i], retained ? retained->guides[i] : TextureHandle{});
        if (layout) layout->guides[i] = guide_versions[i].resource;
    }

    auto color_version = import(storage->color, "Translucency.Color", retained ? retained->color : TextureHandle{});
    if (layout) layout->color = color_version.resource;

    ResourceVersion mlab_nodes_v, mlab_count_v;
    if (inputs.has_slimes)
    {
        mlab_nodes_v = import(storage->mlab_nodes, "Translucency.MlabNodes", retained ? retained->mlab_nodes : TextureHandle{});
        mlab_count_v = import(storage->mlab_count, "Translucency.MlabCount", retained ? retained->mlab_count : TextureHandle{});
        if (layout)
        {
            layout->mlab_nodes = mlab_nodes_v.resource;
            layout->mlab_count = mlab_count_v.resource;
        }
    }
    if (!imports_valid)
        return Failure(ErrorCode::InvalidState, "Translucency retained import bindings changed.");

    auto *dev = storage->device.Get();
    if (inputs.has_water)
    {
        WriteTextureSrv(dev, inputs.hdr.resource, kColor,
            storage->Cpu(kWaterPhase, 1 + HS_TRANSLUCENCY_SRV_BACKGROUND));

        if (layout) layout->copy_pass = graph.PassCount();
        auto copy_pass = retained ? graph.BindPass(retained->copy_pass, 90)
            : graph.AddPass(90, "Translucency.CopyBackground", QueueHint::Direct);
        if (!copy_pass) return Failure(ErrorCode::InvalidState, "Translucency retained copy pass changed.");
        if (!retained)
        {
            copy_pass->Read(inputs.hdr.version, Access::CopySource);
            color_version = copy_pass->Write(color_version, Access::CopyDest);
        }
        else color_version = {color_version.resource, 1};
        copy_pass->SetExecute([storage, hdr = inputs.hdr.resource, active](RenderPassContext &context) {
            auto *commands = static_cast<ID3D12GraphicsCommandList *>(context.NativeCommandList());
            D3D12_TEXTURE_COPY_LOCATION dst{}, src{};
            dst.pResource = storage->color.resource.Get();
            dst.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
            src.pResource = hdr;
            src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
            const D3D12_BOX box{0u, 0u, 0u, active.width, active.height, 1u};
            commands->CopyTextureRegion(&dst, 0, 0, 0, &src, &box);
        });

        if (layout) layout->water_pass = graph.PassCount();
        auto water_pass = retained ? graph.BindPass(retained->water_pass, 91)
            : graph.AddPass(91, "Translucency.Water", QueueHint::Direct);
        if (!water_pass) return Failure(ErrorCode::InvalidState, "Translucency retained water pass changed.");
        if (!retained)
        {
            water_pass->Read(inputs.opaque_depth.version, Access::DepthShaderRead);
            water_pass->Read(inputs.hdr.version, Access::ShaderRead);
            ReadMotion(*water_pass, inputs);
            for (const auto &read : inputs.scene_reads)
                water_pass->Read(read.version, read.access);
            color_version = water_pass->ReadWrite(color_version, Access::RenderTarget);
            for (std::uint32_t i = 0; i < 6; ++i)
                guide_versions[i] = water_pass->Write(guide_versions[i], Access::RenderTarget);
        }
        else
        {
            color_version = {color_version.resource, 2};
            for (std::uint32_t i = 0; i < 6; ++i) guide_versions[i] = {guide_versions[i].resource, 1};
        }
#if defined(HS_DEVELOPMENT_TOOLS)
        if (storage->work)
        {
            const auto bound = retained
                ? storage->work->BindRetainedPhase(graph, inputs.frame_slot, kWaterPhase, retained->work)
                : Result::Success();
            if (!bound) return bound;
            if (!retained) storage->work->DeclarePhase(graph, *water_pass, inputs.frame_slot, kWaterPhase,
                layout ? &layout->work : nullptr);
        }
#endif
        water_pass->SetExecute([storage, inputs](RenderPassContext &context) {
            auto *commands = static_cast<ID3D12GraphicsCommandList *>(context.NativeCommandList());
            constexpr float zero[]{0, 0, 0, 0};
            commands->ClearRenderTargetView(storage->GuideRtv(0), zero, 0, nullptr);
            if (!storage->guides_initialized)
                for (std::uint32_t i = 1; i < 6; ++i)
                    commands->ClearRenderTargetView(storage->GuideRtv(i), zero, 0, nullptr);
            const D3D12_CPU_DESCRIPTOR_HANDLE targets[]{
                storage->Rtv(0),
                storage->GuideRtv(0), storage->GuideRtv(1), storage->GuideRtv(2),
                storage->GuideRtv(3), storage->GuideRtv(4), storage->GuideRtv(5)};
            commands->OMSetRenderTargets(static_cast<UINT>(std::size(targets)), targets, FALSE, &inputs.opaque_readonly_dsv);
#if defined(HS_DEVELOPMENT_TOOLS)
            if (storage->work)
                storage->work->Record(commands, storage->pipelines[TranslucencyPipelineWater].Get(), inputs, LayeredTranslucencyPhase::Water,
                    0, kWaterPhase, storage->Gpu(inputs, kWaterPhase));
            else
#endif
                inputs.draw(commands, storage->pipelines[TranslucencyPipelineWater].Get(), LayeredTranslucencyPhase::Water,
                    0, storage->Gpu(inputs, kWaterPhase));
        });

        outputs.water_hdr = color_version;
    }

    pending.color_version = color_version;
    pending.guide_versions = guide_versions;
    pending.mlab_nodes_v = mlab_nodes_v;
    pending.mlab_count_v = mlab_count_v;

    outputs.depth = guide_versions[0];
    outputs.motion = guide_versions[1];
    outputs.history = guide_versions[2];
    outputs.classification = guide_versions[3];
    outputs.metadata = guide_versions[4];
    outputs.transport = guide_versions[5];
    outputs.depth_resource = storage->guides[0].resource.Get();
    outputs.motion_resource = storage->guides[1].resource.Get();
    outputs.history_resource = storage->guides[2].resource.Get();
    outputs.classification_resource = storage->guides[3].resource.Get();
    outputs.metadata_resource = storage->guides[4].resource.Get();
    outputs.descriptors = storage->Cpu(0, 0);

    impl_->pending = std::move(pending);
    return Result::Success();
}

Result TranslucencySystem::RegisterCompositionImpl(RenderGraphBuilder &graph,
    const LayeredTranslucencyGuide &background, LayeredTranslucencyOutputs &outputs,
    LayeredTranslucencyLayout *layout, const LayeredTranslucencyLayout *retained)
{
    auto &pending = impl_->pending;
    if (pending.graph != &graph || pending.composition_registered)
        return Failure(ErrorCode::InvalidState, "Translucency composition requires an active pending submission.");
    auto storage = pending.targets;
    const auto &inputs = pending.inputs;
    if (!inputs.has_slimes)
        return Failure(ErrorCode::InvalidState, "Translucency composition requires slime contributors.");
    if (!Fits(background, inputs.render_active, kColor))
        return Failure(ErrorCode::InvalidArgument, "Translucency composition background is invalid.");
    if (retained)
    {
        if (retained->target_generation != storage->generation ||
            retained->composition_background != background.version)
            return Failure(ErrorCode::InvalidState, "Translucency retained composition background changed.");
    }
    else if (layout)
    {
        layout->composition_background = background.version;
    }

    auto *dev = storage->device.Get();
    WriteTextureSrv(dev, background.resource, kColor,
        storage->Cpu(kMlabResolvePhase, 1 + HS_TRANSLUCENCY_SRV_BACKGROUND));

    auto &guide_versions = pending.guide_versions;
    auto &color_version = pending.color_version;
    auto &mlab_nodes_v = pending.mlab_nodes_v;
    auto &mlab_count_v = pending.mlab_count_v;

    if (layout) layout->mlab_raster_pass = graph.PassCount();
    auto raster_pass = retained ? graph.BindPass(retained->mlab_raster_pass, 92)
        : graph.AddPass(92, "Translucency.MlabRaster", QueueHint::Direct);
    if (!raster_pass) return Failure(ErrorCode::InvalidState, "Translucency retained MLAB raster pass changed.");
    if (!retained)
    {
        raster_pass->Read(inputs.opaque_depth.version, Access::DepthShaderRead);
        for (const auto &read : inputs.scene_reads)
            raster_pass->Read(read.version, read.access);
        mlab_nodes_v = raster_pass->Write(mlab_nodes_v, Access::UnorderedWrite);
        mlab_count_v = raster_pass->Write(mlab_count_v, Access::UnorderedWrite);
    }
    else
    {
        mlab_nodes_v = {mlab_nodes_v.resource, 1};
        mlab_count_v = {mlab_count_v.resource, 1};
    }
#if defined(HS_DEVELOPMENT_TOOLS)
    if (storage->work)
    {
        const auto bound = retained
            ? storage->work->BindRetainedPhase(graph, inputs.frame_slot, kMlabRasterPhase, retained->work)
            : Result::Success();
        if (!bound) return bound;
        if (!retained) storage->work->DeclarePhase(graph, *raster_pass, inputs.frame_slot, kMlabRasterPhase,
            layout ? &layout->work : nullptr);
    }
#endif
    const auto mlab_count_handle = mlab_count_v.resource;
    raster_pass->SetExecute([storage, inputs, mlab_count_handle](RenderPassContext &context) {
        auto *commands = static_cast<ID3D12GraphicsCommandList *>(context.NativeCommandList());
        if (!storage->mlab_count_initialized)
        {
            ID3D12DescriptorHeap *heaps[]{inputs.shader_heap};
            commands->SetDescriptorHeaps(1, heaps);
            const auto slot = 1u + kLayeredTranslucencySrvCount + HS_TRANSLUCENCY_UAV_MLAB_COUNT;
            constexpr UINT zero_uint[4]{};
            commands->ClearUnorderedAccessViewUint(storage->Gpu(inputs, kMlabRasterPhase, slot),
                storage->Cpu(kMlabRasterPhase, slot), storage->mlab_count.resource.Get(), zero_uint, 0, nullptr);
            context.UavBarrier(mlab_count_handle);
        }
        commands->OMSetRenderTargets(0, nullptr, FALSE, &inputs.opaque_readonly_dsv);
#if defined(HS_DEVELOPMENT_TOOLS)
        if (storage->work)
            storage->work->Record(commands, storage->pipelines[TranslucencyPipelineMlabRaster].Get(), inputs, LayeredTranslucencyPhase::MlabRaster,
                0, kMlabRasterPhase, storage->Gpu(inputs, kMlabRasterPhase));
        else
#endif
            inputs.draw(commands, storage->pipelines[TranslucencyPipelineMlabRaster].Get(), LayeredTranslucencyPhase::MlabRaster,
                0, storage->Gpu(inputs, kMlabRasterPhase));
    });

    if (layout) layout->mlab_resolve_pass = graph.PassCount();
    auto resolve_pass = retained ? graph.BindPass(retained->mlab_resolve_pass, 93)
        : graph.AddPass(93, "Translucency.MlabResolve", QueueHint::Direct);
    if (!resolve_pass) return Failure(ErrorCode::InvalidState, "Translucency retained MLAB resolve pass changed.");
    if (!retained)
    {
        resolve_pass->Read(mlab_nodes_v, Access::ComputeRead);
        resolve_pass->Read(background.version, Access::ComputeRead);
        resolve_pass->Read(inputs.opaque_depth.version, Access::DepthShaderRead);
        ReadMotion(*resolve_pass, inputs);
        for (const auto &read : inputs.scene_reads)
            if (read.access != Access::IndirectArgs)
                resolve_pass->Read(read.version, read.access == Access::ShaderRead ? Access::AllShaderRead : read.access);
        mlab_count_v = resolve_pass->ReadWrite(mlab_count_v, Access::UnorderedWrite);
        for (std::uint32_t i = 0; i < 6; ++i)
            guide_versions[i] = inputs.has_water
                ? resolve_pass->ReadWrite(guide_versions[i], Access::UnorderedWrite)
                : resolve_pass->Write(guide_versions[i], Access::UnorderedWrite);
        color_version = resolve_pass->Write(color_version, Access::UnorderedWrite);
    }
    else
    {
        mlab_count_v = {mlab_count_v.resource, 2};
        for (std::uint32_t i = 0; i < 6; ++i)
            guide_versions[i] = {guide_versions[i].resource, inputs.has_water ? 2u : 1u};
        color_version = {color_version.resource, inputs.has_water ? 3u : 1u};
    }
    const auto target_color_handle = color_version.resource;
    const std::array<ResourceHandle, 6> guide_handles{
        guide_versions[0].resource, guide_versions[1].resource, guide_versions[2].resource,
        guide_versions[3].resource, guide_versions[4].resource, guide_versions[5].resource};
    resolve_pass->SetExecute([storage, inputs, target_color_handle, guide_handles](RenderPassContext &context) {
        auto *commands = static_cast<ID3D12GraphicsCommandList *>(context.NativeCommandList());
        if (!inputs.has_water)
        {
            ID3D12DescriptorHeap *heaps[]{inputs.shader_heap};
            commands->SetDescriptorHeaps(1, heaps);
            const std::uint32_t uav_base = 1u + kLayeredTranslucencySrvCount;
            constexpr UINT zero_uint[4]{};
            constexpr float zero_float[4]{};
            const auto clear = [&](std::uint32_t slot, ID3D12Resource *resource, ResourceHandle handle, bool uint_view) {
                const auto gpu = storage->Gpu(inputs, kMlabResolvePhase, uav_base + slot);
                const auto cpu = storage->Cpu(kMlabResolvePhase, uav_base + slot);
                if (uint_view) commands->ClearUnorderedAccessViewUint(gpu, cpu, resource, zero_uint, 0, nullptr);
                else commands->ClearUnorderedAccessViewFloat(gpu, cpu, resource, zero_float, 0, nullptr);
                context.UavBarrier(handle);
            };
            if (!storage->color_initialized)
                clear(HS_TRANSLUCENCY_UAV_RESOLVED_HDR, storage->color.resource.Get(), target_color_handle, false);
            if (!storage->guides_initialized)
                for (std::uint32_t i = 1; i < 6; ++i)
                    clear(HS_TRANSLUCENCY_UAV_GUIDE_DEPTH + i, storage->guides[i].resource.Get(), guide_handles[i], i == 4);
            clear(HS_TRANSLUCENCY_UAV_GUIDE_DEPTH, storage->guides[0].resource.Get(), guide_handles[0], false);
        }
        inputs.draw(commands, storage->pipelines[TranslucencyPipelineMlabResolve].Get(), LayeredTranslucencyPhase::MlabResolve,
            0, storage->Gpu(inputs, kMlabResolvePhase));
    });

    outputs.depth = guide_versions[0];
    outputs.motion = guide_versions[1];
    outputs.history = guide_versions[2];
    outputs.classification = guide_versions[3];
    outputs.metadata = guide_versions[4];
    outputs.transport = guide_versions[5];
    outputs.corrected = color_version;
    outputs.corrected_resource = storage->color.resource.Get();
    outputs.corrected_srv = storage->Export();
    pending.composition_registered = true;
    return Result::Success();
}

Result TranslucencySystem::CompleteSubmission(const RenderGraphBuilder &graph, const CompletionSet &completion, bool success)
{
    auto &pending = impl_->pending;
    if (!pending.graph)
    {
        if (impl_->targets && !impl_->targets->enabled) return Result::Success();
        return Failure(ErrorCode::InvalidState, "Translucency has no registered submission.");
    }
    if (pending.graph != &graph) return Failure(ErrorCode::InvalidArgument, "Translucency completion refers to another graph.");
    if (success && pending.inputs.has_slimes && !pending.composition_registered)
        return Failure(ErrorCode::InvalidState, "Translucency submission omitted required MLAB composition.");
    auto storage = pending.targets;
    storage->completion.Merge(completion);
    storage->slot_completion[pending.inputs.frame_slot].Merge(completion);
    for (const auto &imported : pending.imports)
    {
        const auto resourceCompletion = graph.ResourceCompletion(imported.handle);
        storage->completion.Merge(resourceCompletion);
        storage->slot_completion[pending.inputs.frame_slot].Merge(resourceCompletion);
        imported.allocation->graph_completion.Merge(completion);
        imported.allocation->graph_completion.Merge(resourceCompletion);
        if (success)
        {
            imported.allocation->graph_access = graph.FinalAccess(imported.handle);
            imported.allocation->graph_queue = graph.FinalQueue(imported.handle);
        }
    }
    if (success && pending.will_init_mlab_count)
        storage->mlab_count_initialized = true;
    if (success && pending.will_init_guides)
        storage->guides_initialized = true;
    if (success && pending.will_init_color)
        storage->color_initialized = true;
    if (!success) storage->usable = false;
#if defined(HS_DEVELOPMENT_TOOLS)
    if (storage->work) storage->work->Submitted(graph, pending.inputs.frame_slot, completion, success);
    impl_->diagnostic_submission_valid = success;
#endif
    pending = {};
    return Result::Success();
}
} // namespace hs
