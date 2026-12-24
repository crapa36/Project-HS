#include "../Environment/producer_inputs.hpp"
#include "../Content/environment_mesh_cooker.hpp"

#include <iostream>
#include <string_view>

namespace
{
namespace fs = std::filesystem;
namespace ap = hs::asset_pipeline;
using namespace hs::environment_producer;

void Produce(const fs::path &source_root, const fs::path &build_root, const std::string &mesh)
{
    Require(source_root.is_absolute() && build_root.is_absolute(), "source and build roots must be absolute");
    ap::RequireDirectory(source_root);
    ap::MakeDirectory(build_root);
    const auto source = fs::path("ContentSource/Models/Environment/Meshes") / (mesh + ".hsmesh");
    const auto plant_encoding = fs::path("Content/Shaders/grass_plant_abi.hlsli");
    ap::ActionSpec spec;
    spec.action_id = "environment.mesh." + mesh;
    spec.recipe_id = "project-hs.environment.mesh";
    spec.recipe_version = 3;
    spec.namespace_path = "environment/meshes/" + mesh;
    const auto names = hs::content::EnvironmentMeshProducts(mesh);
    AddInputs(spec, source_root, {source_root / plant_encoding, source_root / source});
    if (IsCurrent(build_root, spec, names)) {
        return;
    }
    const auto input_stage = ap::CreateStage(build_root / "Actions" / spec.namespace_path);
    try {
        InputSnapshot snapshot{source_root, input_stage, {}};
        snapshot.SetInputs(spec, {input_stage / source, input_stage / plant_encoding});
        if (IsCurrent(build_root, spec, names)) {
            ap::RemoveStage(input_stage);
            return;
        }
        const auto stage = ap::CreateStage(build_root / "Actions" / spec.namespace_path);
        try {
            hs::content::CookEnvironmentMesh(input_stage / source, mesh, stage);
            std::vector<ap::Product> products;
            for (const auto &name : names) products.push_back(ap::HashProduct("environment/" + name, name, stage / name));
            ap::Publish(build_root, spec, stage, std::move(products));
        } catch (...) {
            ap::RemoveStageAfterFailure(stage);
            throw;
        }
        ap::RemoveStage(stage);
        ap::RemoveStage(input_stage);
        std::cout << spec.action_id << " published\n";
    } catch (...) {
        ap::RemoveStageAfterFailure(input_stage);
        throw;
    }
}
}

int wmain(int argc, wchar_t **argv)
{
    fs::path source_root, build_root;
    std::string mesh;
    try {
        for (int i = 1; i < argc; ++i) {
            const std::wstring_view arg = argv[i];
            if (arg == L"--source-root" && source_root.empty() && ++i < argc)
                source_root = fs::path(argv[i]);
            else if (arg == L"--build-root" && build_root.empty() && ++i < argc)
                build_root = fs::path(argv[i]);
            else if (arg == L"--mesh" && mesh.empty() && ++i < argc)
                mesh = fs::path(argv[i]).string();
            else throw std::runtime_error("hs_environment_mesh_cook: invalid command line");
        }
        Require(!source_root.empty() && !build_root.empty() && !mesh.empty(),
            "usage: hs_environment_mesh_cook --mesh <name> --source-root <absolute> --build-root <absolute>");
        Produce(source_root.lexically_normal(), build_root.lexically_normal(), mesh);
        return 0;
    } catch (const std::exception &error) {
        ap::ReportFailure("hs_environment_mesh_cook", error.what(),
            {{"action_id", "environment.mesh." + mesh}, {"source_root", ap::DiagnosticPath(source_root)},
             {"build_root", ap::DiagnosticPath(build_root)}});
        return 1;
    }
}
