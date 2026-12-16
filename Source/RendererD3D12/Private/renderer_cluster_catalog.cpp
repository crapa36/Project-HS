#include "renderer_cluster_catalog.hpp"
#include "renderer_content.hpp"
#include <hs/core/cooked_format.hpp>
#include <hs/render_data/geometry_descriptor.hpp>
#include <hs/render_data/material_schema.hpp>

#include <algorithm>
#include <limits>
#include <stdexcept>
#include <utility>

namespace hs
{
namespace
{
namespace rd = render_data;
void Require(bool condition, const char *reason)
{
    if (!condition) throw std::runtime_error(reason);
}
Result Failure(std::string message)
{
    return Result::Failure(ErrorCode::InvalidState, "hs_renderer_d3d12", std::move(message));
}
void RebasedRange(std::uint32_t base, std::size_t count)
{
    Require(count <= std::numeric_limits<std::uint32_t>::max() - base, "GPU cluster table range overflow");
}
} // namespace

Result EnvironmentClusterCatalog::Load(const RendererConfig &config,
    const rd::PackageView &main_package, std::string_view main_product_id)
{
    try
    {
        Require(!config.content_generation_id.empty(), "cluster catalog requires a selected Generation");
        const auto reference = std::ranges::find(main_package.chunks, rd::ChunkType::GeometryHierarchyReference, &rd::ChunkView::type);
        Require(reference != main_package.chunks.end() &&
                reference->required && reference->version == 1 && reference->count == 1 &&
                reference->stride == rd::kGeometryHierarchyReferenceStride,
                "LOD0 hierarchy reference is missing or invalid");
        const auto dependency = rd::DecodeGeometryHierarchyReference(reference->bytes, main_package.dependencies, main_product_id);
        const auto &logical_id = main_package.dependencies[dependency];
        if (generation_ == config.content_generation_id && logical_id_ == logical_id) return Result::Success();
        const auto metadata_chunk = std::ranges::find(main_package.chunks, rd::ChunkType::GeometryMetadata, &rd::ChunkView::type);
        Require(metadata_chunk != main_package.chunks.end() && metadata_chunk->required &&
                metadata_chunk->version == 1 && metadata_chunk->count == 1 &&
                metadata_chunk->stride == rd::kGeometryMetadataStride, "cluster catalog main geometry metadata is invalid");
        const auto metadata = rd::DecodeGeometryMetadata(metadata_chunk->bytes, main_package.dependencies, main_product_id);
        Require(metadata.lod == 0, "hierarchy reference belongs to an authored fallback LOD");
        const auto stem = main_product_id.substr(7, main_product_id.size() - 12);
        const auto source_id = "environment/environment_" + std::string(stem) + ".meshbin";
        Require(std::ranges::find(main_package.dependencies, source_id) != main_package.dependencies.end(), "cluster catalog omits original mesh dependency");
        RendererAssetSource hierarchy_path;
        if (auto resolved = ResolveRendererGeometrySource(config, logical_id, hierarchy_path); !resolved) return resolved;
        std::vector<std::byte> bytes;
        if (auto loaded = hierarchy_path.Read(bytes); !loaded) return loaded;
        EnvironmentClusterCatalog prepared;
        prepared.hierarchy_.emplace(bytes);
        Require(prepared.Hierarchy().geometry_flags == metadata.flags &&
                prepared.Hierarchy().source_triangle_count == metadata.index_count / 3,
                "hierarchy flags/source count differ from main LOD0 header");
        Require((metadata.flags & (rd::kGeometryFlagWind | rd::kGeometryFlagSkinned)) == 0 ||
                prepared.Hierarchy().error_domain == rd::GeometryHierarchyErrorDomain::ReferencePose,
                "deforming hierarchy cannot claim a qualified static geometric-error domain");
        Require(std::ranges::all_of(prepared.Hierarchy().groups, [&](const auto &group) {
            return group.material_partition == 0 && group.material_selector <= metadata.max_material_index;
        }), "environment hierarchy crosses its actual material or authored selector range");
        prepared.generation_ = config.content_generation_id;
        prepared.logical_id_ = logical_id;
        prepared.source_id_ = source_id;
        const auto page_prefix = logical_id.substr(0, logical_id.size() - 6) + "/";
        for (std::size_t index = 0; index < prepared.Hierarchy().pages.size(); ++index)
        {
            const auto &page = prepared.Hierarchy().pages[index];
            Require(page.logical_id.starts_with(page_prefix), "hierarchy page belongs to another catalog");
            ClusterCatalogPage directory;
            directory.logical_id = page.logical_id;
            if (auto resolved = ResolveRendererGeometrySource(config, page.logical_id, directory.source); !resolved) return resolved;
            directory.pinned = (page.flags & rd::kGeometryHierarchyPagePinned) != 0;
            const auto local_index = static_cast<std::uint32_t>(index);
            Require(prepared.page_indices_.emplace(page.logical_id, local_index).second, "duplicate cluster page ID");
            if (directory.pinned) prepared.pinned_pages_.push_back(local_index);
            prepared.pages_.push_back(std::move(directory));
        }
        Require(!prepared.pinned_pages_.empty(), "cluster hierarchy has no pinned root pages");
        *this = std::move(prepared);
        return Result::Success();
    }
    catch (const std::exception &error)
    {
        return Failure("Invalid cluster catalog for " + std::string(main_product_id) + ": " + error.what());
    }
}

Result EnvironmentClusterCatalog::DecodePage(std::uint32_t page_index, std::span<const std::byte> bytes,
    rd::GeometryData &output,
    const std::function<void(const rd::PackageView &, const rd::GeometryData &)> &admit) const
{
    try
    {
        Require(!generation_.empty() && hierarchy_ && page_index < pages_.size(), "cluster page has no catalog/generation");
        const auto &page = pages_[page_index];
        auto prepared = rd::PrepareGeometryPagePayload(bytes, MakeAssetId(page.logical_id), Hierarchy().geometry_flags);
        Require(prepared.package.dependencies == std::vector<std::string>{source_id_}, "cluster page source dependency mismatch");
        hierarchy_->ValidatePage(page_index, prepared);
        if (admit) admit(prepared.package, prepared.geometry);
        output = std::move(prepared.geometry);
        return Result::Success();
    }
    catch (const std::exception &error) { return Failure("Invalid streamed cluster page: " + std::string(error.what())); }
}

Result EnvironmentClusterCatalog::PrepareGpu(std::uint32_t catalog_ordinal, std::uint32_t generation_tag,
    std::uint32_t group_base, std::uint32_t child_base, std::uint32_t cluster_base,
    std::uint32_t page_base, std::uint32_t material_base, ClusterGpuTables &output) const
{
    try
    {
        Require(!generation_.empty() && catalog_ordinal < rd::kEnvironmentMaterialNames.size() && generation_tag != 0, "GPU catalog identity is invalid");
        const auto &hierarchy = Hierarchy();
        // Load decoded and validated this privately owned, immutable hierarchy.
        RebasedRange(group_base, hierarchy.groups.size()); RebasedRange(child_base, hierarchy.child_groups.size());
        RebasedRange(cluster_base, hierarchy.clusters.size()); RebasedRange(page_base, hierarchy.pages.size());
        ClusterGpuTables prepared;
        prepared.groups.reserve(hierarchy.groups.size());
        prepared.clusters.resize(hierarchy.clusters.size());
        prepared.pages.resize(hierarchy.pages.size());
        for (std::size_t id = 0; id < hierarchy.groups.size(); ++id)
        {
            const auto &group = hierarchy.groups[id];
            Require(group.material_partition <= UINT32_MAX - material_base, "GPU material partition overflow");
            GpuClusterGroup record;
            record.parent = group.parent == rd::kNoGeometryHierarchyGroup ? UINT32_MAX : group_base + group.parent;
            record.first_child = group.child_count ? child_base + group.first_child : 0;
            record.child_count = group.child_count; record.first_cluster = cluster_base + group.first_cluster;
            record.cluster_count = group.cluster_count; record.material_partition = material_base + group.material_partition;
            record.flags = hierarchy.error_domain == rd::GeometryHierarchyErrorDomain::ReferencePose ? kClusterGroupReferencePose : 0;
            record.material_selector = group.material_selector; record.sphere = group.bounds.sphere;
            record.minimum_error = {group.bounds.minimum[0], group.bounds.minimum[1], group.bounds.minimum[2], group.geometric_error};
            record.representation_pages[0] = static_cast<std::uint32_t>(prepared.representation_pages.size());
            for (std::uint32_t offset = 0; offset < group.cluster_count; ++offset)
                prepared.representation_pages.push_back(page_base + hierarchy.clusters[group.first_cluster + offset].page_index);
            auto first = prepared.representation_pages.begin() + record.representation_pages[0];
            auto last = prepared.representation_pages.end();
            std::sort(first, last);
            last = std::unique(first, last);
            prepared.representation_pages.erase(last, prepared.representation_pages.end());
            record.representation_pages[1] = static_cast<std::uint32_t>(prepared.representation_pages.size()) -
                record.representation_pages[0];
            record.catalog_index = catalog_ordinal; record.generation = generation_tag;
            prepared.groups.push_back(record);
            for (std::uint32_t offset = 0; offset < group.cluster_count; ++offset)
            {
                const auto cluster_id = group.first_cluster + offset;
                const auto &cluster = hierarchy.clusters[cluster_id];
                prepared.clusters[cluster_id] = {page_base + cluster.page_index, cluster.first_index,
                    cluster.index_count, cluster.first_meshlet, cluster.meshlet_count, cluster.material_selector,
                    group_base + static_cast<std::uint32_t>(id), material_base + cluster.material_partition};
            }
        }
        for (const auto child : hierarchy.child_groups) prepared.children.push_back(group_base + child);
        // The admitted tree supplies depth while its GPU successor links are built.
        struct Link { std::uint32_t id, next, depth; };
        std::vector<Link> pending;
        for (std::size_t root = 0; root < hierarchy.root_groups.size(); ++root)
            pending.push_back({hierarchy.root_groups[root], root + 1 < hierarchy.root_groups.size()
                ? hierarchy.root_groups[root + 1] : UINT32_MAX, 1});
        while (!pending.empty())
        {
            const auto [id, next, depth] = pending.back();
            pending.pop_back();
            auto &group = prepared.groups[id];
            group.ancestor_steps = depth;
            prepared.max_ancestor_steps = std::max(prepared.max_ancestor_steps, depth);
            group.next_subtree = next == UINT32_MAX ? UINT32_MAX : group_base + next;
            for (std::uint32_t child = 0; child < group.child_count; ++child)
                pending.push_back({hierarchy.child_groups[group.first_child - child_base + child],
                    child + 1 < group.child_count
                        ? hierarchy.child_groups[group.first_child - child_base + child + 1] : next, depth + 1});
        }
        // These links are newly rebased GPU data, unlike the admitted source tree.
        std::size_t visited{};
        for (auto id = group_base + hierarchy.root_groups.front(); id != UINT32_MAX;)
        {
            Require(id >= group_base && id - group_base < prepared.groups.size() &&
                visited++ < prepared.groups.size(), "invalid GPU hierarchy traversal link or cycle");
            const auto &group = prepared.groups[id - group_base];
            id = group.child_count ? prepared.children[group.first_child - child_base] : group.next_subtree;
        }
        Require(visited == prepared.groups.size(), "GPU hierarchy traversal loses a subtree");
        std::vector<std::uint32_t> level_width(prepared.max_ancestor_steps + 1);
        for (const auto &group : prepared.groups) ++level_width[group.ancestor_steps];
        Require(std::ranges::max(level_width) <= HS_CLUSTER_TRAVERSAL_WIDTH,
            "cluster hierarchy level exceeds the GPU traversal width");
        for (auto &page : prepared.pages) page.generation = generation_tag;
        output = std::move(prepared);
        return Result::Success();
    }
    catch (const std::exception &error) { return Failure("Cannot prepare GPU cluster catalog: " + std::string(error.what())); }
}

void EnvironmentClusterCatalog::Reset() noexcept
{
    hierarchy_.reset(); pages_.clear(); pinned_pages_.clear(); page_indices_.clear();
    generation_.clear(); logical_id_.clear(); source_id_.clear();
}
std::uint32_t EnvironmentClusterCatalog::FindPage(std::string_view logical_id) const
{
    const auto found = page_indices_.find(std::string(logical_id));
    return found == page_indices_.end() ? UINT32_MAX : found->second;
}
} // namespace hs
