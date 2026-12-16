#pragma once

#include "../AssetPipeline/action.hpp"

#include <hs/asset_manifest/selected_generation.hpp>
#include <hs/render_data/material_descriptor.hpp>
#include <hs/render_data/material_schema.hpp>
#include <hs/render_data/render_snapshot_values.hpp>

#include <map>
#include <span>
#include <stdexcept>
#include <vector>

namespace hs::app
{
class BakeProductInputs
{
public:
    BakeProductInputs(const std::filesystem::path &build, const SelectedGeneration &generation,
                      const std::filesystem::path &manifest)
        : build_(build), products_root_(build / "Products"), generation_(generation), manifest_(manifest) {}

    asset_pipeline::UpstreamProduct Verify(const std::string &id)
    {
        const auto found = generation_.product_paths.find(id);
        if (found == generation_.product_paths.end())
            throw std::runtime_error("Missing selected bake input: " + id);
        const auto &path = found->second;
        const auto owner = path.parent_path().lexically_relative(products_root_);
        if (owner.empty() || *owner.begin() == ".." || owner == ".")
            throw std::runtime_error("Selected bake input lies outside build Products: " + id);
        const auto name = owner.generic_string();
        auto receipt = receipts_.try_emplace(name, build_, name).first;
        const auto &metadata = receipt->second.ProductMetadata(id);
        const auto &digest = metadata.at("digest").get_ref<const std::string &>();
        const auto size = metadata.at("size").get<std::uint64_t>();
        if (generation_.product_digests.at(id) != digest || std::filesystem::file_size(path) != size ||
            asset_pipeline::Sha256File(path) != digest ||
            generation_.product_dependencies.at(id) != metadata.value("dependencies", std::vector<std::string>{}))
            throw std::runtime_error("Selected bake input differs from its Action product: " + id);
        // The selection command tracks producer receipts. Schedule this bake from its selected manifest.
        return {id, digest, size, manifest_};
    }

private:
    const std::filesystem::path &build_;
    std::filesystem::path products_root_;
    const SelectedGeneration &generation_;
    const std::filesystem::path &manifest_;
    std::map<std::string, asset_pipeline::ActionResultSnapshot> receipts_;
};

// Covers the instance fields the GPU bakes read, as built by the running executable.
inline std::string BakeInstanceDigest(std::span<const RenderInstance> instances)
{
    std::vector<std::byte> bytes;
    const auto add = [&](const auto &...values) {
        const auto append = [&](const auto &value) {
            const auto view = std::as_bytes(std::span(&value, 1));
            bytes.insert(bytes.end(), view.begin(), view.end());
        };
        (append(values), ...);
    };
    for (const auto &instance : instances)
        add(instance.position.x, instance.position.y, instance.position.z, instance.yaw,
            instance.scale.x, instance.scale.y, instance.scale.z, instance.color_rgba, instance.mesh,
            instance.environment_seed, instance.environment_variant,
            instance.asset_id.value, instance.material_id.value);
    return asset_pipeline::Sha256Bytes(bytes);
}

// The capture programs replace the runtime raster shaders of authored materials.
inline bool IsRuntimeSurfaceShaderDependency(std::string_view parent, std::string_view dependency)
{
    if (!dependency.starts_with("render/shader/")) return false;
    for (const auto name : render_data::kAuthoredMaterialNames)
    {
        if (parent != render_data::MaterialProduct(name)) continue;
        const auto prefix = "render/shader/" + std::string(name);
        return dependency == prefix + "_scene.dxil" || dependency == prefix + "_shadow.dxil";
    }
    return false;
}
}
