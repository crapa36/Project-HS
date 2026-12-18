#include "renderer_frame_graph.hpp"

#include <algorithm>
#include <cassert>
#include <ranges>
#include <string>

namespace hs
{
namespace
{
std::uint64_t HashImportName(std::string_view name) noexcept
{
    std::uint64_t hash = 14695981039346656037ull;
    for (const unsigned char c : name) hash = (hash ^ c) * 1099511628211ull;
    return hash;
}
} // namespace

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

ResourceHandle FrameGraphImports::Import(AllocationResource &resource, Access initial, std::string_view name,
    ResourceKind kind)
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

void DeclareMaterialSampling(PassBuilder &pass, const MaterialSamplingReads &reads, bool feedback_writer,
    MaterialSampling domain, Access sampling)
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

void DeclareGeometryPageReads(PassBuilder &pass, std::span<const GeometryPageGraph> pages, bool skin_only)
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
} // namespace hs
