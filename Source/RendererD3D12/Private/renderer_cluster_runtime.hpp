#pragma once

#include "renderer_asset_source.hpp"
#include "renderer_asset_io.hpp"

#include "renderer_cluster_catalog.hpp"
#include <hs/render_data/material_schema.hpp>
#include <hs/render_data/geometry_descriptor.hpp>
#include "d3d12_resources.hpp"
#include "residency_manager.hpp"
#include "streaming_manager.hpp"

#include <array>
#include <functional>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>

namespace hs
{
namespace renderer_detail { struct GeometryPageGpu; }
inline constexpr std::uint32_t kClusterRuntimeFrames = 3;
inline constexpr std::uint32_t kClusterRuntimeCatalogs = static_cast<std::uint32_t>(render_data::kEnvironmentMaterialNames.size());
inline constexpr std::uint32_t kClusterCutSrvCount = 11;
inline constexpr std::uint32_t kClusterCutUavCount = 18;
inline constexpr std::uint32_t kClusterCutDescriptorCount = 30;
inline constexpr std::uint32_t kClusterCutClearOffset = kClusterCutDescriptorCount;
inline constexpr std::uint32_t kClusterOcclusionPhases = 2;
inline constexpr std::uint32_t kClusterConstantStride = 768;
inline constexpr std::uint32_t kClusterOcclusionConstantStride = 256;

struct alignas(16) GpuClusterOcclusionConstants
{
    std::array<float, 16> current_view_projection{}, previous_view_projection{};
    std::array<float, 4> extent_near_far{};
    std::uint32_t level_count{}, element_count{}, history_valid{}, phase{};
};
static_assert(sizeof(GpuClusterOcclusionConstants) == 160);

struct ClusterPageStream
{
    ClusterPageStream();
    ~ClusterPageStream();
    ClusterPageStream(ClusterPageStream &&) noexcept;
    ClusterPageStream &operator=(ClusterPageStream &&) noexcept;
    ClusterPageStream(const ClusterPageStream &) = delete;
    ClusterPageStream &operator=(const ClusterPageStream &) = delete;
    std::uint32_t catalog{}, local_page{}, logical_slot{}, priority{};
    std::string source_id, logical_id;
    RendererAssetSource source;
    std::shared_ptr<const RendererDevelopmentCatalog> development_catalog;
    std::optional<render_data::GeometryDescriptor> compiled;
    std::function<Result(std::span<const std::byte>, render_data::GeometryData &)> decode;
    std::uint32_t physical_slot{UINT32_MAX}, version{};
    bool pinned{}, upload_pending{}, upload_submitted{}, retiring{};
    bool hlod_admitted{};
    std::uint64_t last_demand_epoch{};
    std::uint64_t read_bytes{};
    StreamingRequestId request;
    AssetReadBuffer read_storage;
    render_data::GeometryData decoded;
    std::shared_ptr<render_data::GeometryData> decoded_result;
    ResidencyTicket decoded_residency, read_residency, upload_residency;
    std::unique_ptr<renderer_detail::GeometryPageGpu> page;
    AllocationResource upload;
    CompletionSet upload_completion{}, last_use{}, retirement{};
    [[nodiscard]] std::array<std::uint64_t, 4> UploadSizes() const noexcept
    {
        if (compiled)
            return {compiled->chunks[0].byte_count, compiled->chunks[1].byte_count, compiled->chunks[3].byte_count,
                compiled->chunks[4].byte_count + compiled->chunks[5].byte_count + compiled->chunks[6].byte_count};
        return {decoded.vertices.size() * sizeof(render_data::ExpandedVertex), decoded.indices.size() * 4u,
            decoded.meshlets.size() * render_data::kGeometryMeshletStride,
            (decoded.meshlet_vertex_refs.size() + decoded.meshlet_triangles.size() + decoded.canonical_primitive_remap.size()) * 4u};
    }
};
struct ClusterCatalogRange
{
    std::uint32_t group_base{}, group_count{}, child_base{}, child_count{}, first_root{};
    std::uint32_t cluster_base{}, cluster_count{}, page_base{}, page_count{};
    std::uint32_t worst_cut_records{};
    bool static_error{}, roots_ready{};
};
struct ClusterCutBuffers
{
    AllocationResource candidates, constants, occlusion_constants;
    std::shared_ptr<const std::vector<GpuClusterCandidate>> candidate_owner;
    std::uint32_t candidate_generation{};
    bool candidate_static_error{};
    AllocationResource counts, offsets, block_sums, block_offsets, demand, status;
    AllocationResource draw_commands, mesh_commands, command_counts;
    AllocationResource history_bits, history_generations;
    AllocationResource selected_bounds, previous_rejected, retest_draw_commands, retest_mesh_commands;
    AllocationResource readback;
    ResidencyTicket residency, staging_residency;
    CompletionSet completion{}, readback_completion{};
    std::uint32_t candidate_capacity{}, output_capacity{}, candidate_count{};
    std::uint32_t allocated_output_capacity{};
    std::uint32_t geometry_draw_base{}, generation{}, required_capacity{};
    std::uint32_t geometry_frontend_flags{};
    std::uint32_t history_instance_capacity{}, history_words_per_instance{};
    std::uint32_t previous_history_slot{UINT32_MAX};
    std::uint64_t actual_frame_id{};
    bool readback_pending{};
    bool descriptors_initialized{};
    GpuClusterCutStatus last_status{};
};
inline constexpr std::array kClusterCutClearMembers{&ClusterCutBuffers::demand, &ClusterCutBuffers::status,
    &ClusterCutBuffers::command_counts, &ClusterCutBuffers::history_bits};
inline constexpr std::uint32_t kClusterCutClearCount = static_cast<std::uint32_t>(kClusterCutClearMembers.size());
inline constexpr std::uint32_t kClusterCutBankStride = kClusterCutClearOffset + kClusterCutClearCount;
struct ClusterFrameRuntime
{
    AllocationResource pages, page_upload;
    AllocationResource refs;
    ResidencyTicket refs_residency;
    std::uint32_t ref_capacity{};
    ResidencyTicket pages_residency, page_upload_residency;
    std::vector<GpuClusterPage> snapshot;
    std::vector<GpuClusterPage> snapshot_scratch;
    std::array<ClusterCutBuffers, kClusterRuntimeCatalogs> cuts;
    CompletionSet completion{};
    std::uint64_t epoch{};
    std::uint64_t history_frame_id{};
    std::uint64_t history_generation{};
    std::array<float, 4> history_extent_depth{};
    bool page_upload_pending{};
    bool page_table_current{};
};
struct ClusterCutInput
{
    std::shared_ptr<const std::vector<GpuClusterCandidate>> candidates;
    GpuClusterRefinementConstants constants;
    std::uint32_t max_instance_count{};
};
struct ClusterViewRuntime
{
    std::array<ClusterFrameRuntime, kClusterRuntimeFrames> frames;
    Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> descriptors;
    // UAV clear CPU handles must come from a non shader visible heap. The
    // offsets match descriptors so each waited frame/catalog/phase bank agrees.
    Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> clear_descriptors;
};
struct ClusterRuntimeState : ClusterViewRuntime
{
    AllocationResource groups, children, clusters, representation_pages, history_zero;
    std::array<ResidencyTicket, 5> tables_residency;
    ClusterGpuTables cpu;
    std::array<ClusterCatalogRange, kClusterRuntimeCatalogs> catalogs;
    std::vector<ClusterPageStream> streams;
    std::vector<std::size_t> streaming_order;
    std::array<ResidencyTicket, kClusterRuntimeFrames> geometry_records_residency;
    std::array<std::uint32_t, render_data::kGeometryPageCapacity> physical_owner{}, physical_versions{};
    std::uint32_t generation{}, first_physical_slot{};
    std::uint64_t epoch{}, requests{}, uploads{}, publications{}, evictions{};
    std::string content_generation;
    std::vector<AllocationResource> initial_uploads;
    std::vector<ResidencyTicket> initial_upload_residency;
};
}
