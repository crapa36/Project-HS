#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "../AssetPipeline/action.hpp"
#include "../Content/arena_layout_payload.hpp"
#include "../Content/game_data_cooker.hpp"
#include "../Content/content_paths.hpp"

#include <hs/core/cooked_format.hpp>
#include <hs/core/process_info.hpp>
#include <hs/game_rules/simulation_rules_io.hpp>
#include <hs/presentation/presentation_catalog_io.hpp>

#include <charconv>
#include <cstring>
#include <iostream>
#include <limits>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>

namespace
{
namespace fs = std::filesystem;
namespace ap = hs::asset_pipeline;

void Require(bool condition, std::string_view message)
{
    if (!condition)
        throw std::runtime_error("hs_game_data: " + std::string(message));
}

std::span<const std::byte> Bytes(std::string_view value)
{
    return std::as_bytes(std::span(value.data(), value.size()));
}

std::uint64_t ParseLegacyHash(std::string_view text)
{
    if (text.ends_with('\n'))
        text.remove_suffix(1);
    std::uint64_t value = 0;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    Require(error == std::errc{} && end == text.data() + text.size(),
            "invalid legacy source hash product");
    return value;
}

std::string BuildCooked(std::string_view payload, std::uint64_t schema_hash,
                        std::uint64_t source_hash)
{
    Require(payload.size() <= std::numeric_limits<std::uint32_t>::max(),
            "semantic payload exceeds cooked ABI size");
    hs::CookedHeader header;
    header.schema_hash = schema_hash;
    header.source_hash = source_hash;
    header.table_count = 1;
    header.payload_size = static_cast<std::uint32_t>(payload.size());
    header.payload_crc32 = hs::Crc32(Bytes(payload));
    std::string cooked(sizeof(header) + payload.size(), '\0');
    std::memcpy(cooked.data(), &header, sizeof(header));
    std::memcpy(cooked.data() + sizeof(header), payload.data(), payload.size());
    return cooked;
}

void RequireConfiguredRoots(const fs::path &source_root, const fs::path &build_root)
{
    Require(source_root.is_absolute() && build_root.is_absolute(),
            "source and build roots must be absolute");
    Require(source_root == hs::content::paths::SourceRoot() &&
            build_root == hs::CurrentExecutableDirectory().parent_path(),
            "source or build directory does not match this cooker");
    ap::RequireDirectory(source_root);
}

void ValidateOnly(const fs::path &source_root, const fs::path &build_root)
{
    RequireConfiguredRoots(source_root, build_root);
    const auto sources = hs::content::LoadAndValidateGameDataDocuments();
    const auto camera = hs::content::ReadPresentationCamera(sources);
    const auto arena = hs::content::BuildArenaLayout(sources.documents.at("level").at("entries").at(0));
    static_cast<void>(hs::content::BuildSimulationRules(sources, camera, arena));
    static_cast<void>(hs::content::BuildPresentationCatalog(sources, camera, arena));
    std::cout << "game-data.validated documents=" << sources.documents.size() << '\n';
}

void Produce(std::string_view mode, const fs::path &source_root,
             const fs::path &build_root)
{
    RequireConfiguredRoots(source_root, build_root);
    ap::MakeDirectory(build_root);

    ap::ActionSpec spec;
    spec.action_id = "game-data." + std::string(mode);
    spec.recipe_id = "project-hs.game-data." + std::string(mode);
    spec.recipe_version = mode == "simulation-payload" ? 7 :
                          mode == "presentation-payload" ? 5 :
                          mode == "finalize-simulation" ? 3 :
                          mode == "arena-layout" ? 3 :
                          mode == "finalize-presentation" ? 2 : 1;
    spec.namespace_path = "game-data/" + std::string(mode);
    std::string filename;
    std::string logical_id;
    std::string bytes;
    if (mode == "arena-layout")
    {
        std::vector<fs::path> mesh_inputs;
        bytes = hs::content::EncodeArenaLayoutPayload(hs::content::LoadArenaLayout(&mesh_inputs));
        filename = "arena_layout.json";
        logical_id = "game-data/arena-layout";
        spec.inputs.push_back({"level/arena", hs::content::GameDataCategoryPath("level"),
                               ap::Sha256Bytes(Bytes(bytes))});
        for (const auto &mesh_path : mesh_inputs)
            spec.inputs.push_back({"environment-mesh/" + mesh_path.stem().string(), mesh_path,
                                   ap::Sha256File(mesh_path)});
    }
    else if (mode == "simulation-payload" || mode == "presentation-payload")
    {
        const bool simulation = mode == "simulation-payload";
        const auto sources = hs::content::LoadScopedGameDataSources(simulation, spec.inputs);
        const auto camera = hs::content::ReadPresentationCamera(sources);
        ap::UpstreamProduct layout_dependency;
        const ap::ActionResultSnapshot layout_result(build_root, "game-data/arena-layout");
        const auto arena = hs::content::DecodeArenaLayoutPayload(
            layout_result.ReadProductBytes("game-data/arena-layout", layout_dependency));
        spec.upstream.push_back(std::move(layout_dependency));
        if (simulation)
        {
            const auto rules = hs::content::BuildSimulationRules(sources, camera, arena);
            const auto payload = hs::EncodeSimulationRules(rules);
            bytes.assign(reinterpret_cast<const char *>(payload.data()), payload.size());
            filename = "simulation_rules.payload";
            logical_id = "game-data/simulation-payload";
        }
        else
        {
            const auto presentation = hs::content::BuildPresentationCatalog(sources, camera, arena);
            const auto payload = hs::EncodePresentationCatalog(presentation);
            bytes.assign(reinterpret_cast<const char *>(payload.data()), payload.size());
            filename = "presentation_catalog.payload";
            logical_id = "game-data/presentation-payload";
        }
    }
    else if (mode == "gameplay-identity" || mode == "content-identity")
    {
        const auto full = mode == "content-identity";
        bytes = std::to_string(hs::content::ScanSourceIdentity(full, spec.inputs)) + "\n";
        filename = full ? "content_source_hash.txt" : "gameplay_source_hash.txt";
        logical_id = full ? "game-data/content-identity" : "game-data/gameplay-identity";
    }
    else if (mode == "finalize-simulation" || mode == "finalize-presentation")
    {
        const auto simulation = mode == "finalize-simulation";
        ap::UpstreamProduct payload_dependency;
        ap::UpstreamProduct hash_dependency;
        const auto payload_mode = simulation ? "simulation-payload" : "presentation-payload";
        const auto hash_mode = simulation ? "gameplay-identity" : "content-identity";
        const ap::ActionResultSnapshot payload_result(build_root, "game-data/" + std::string(payload_mode));
        const ap::ActionResultSnapshot hash_result(build_root, "game-data/" + std::string(hash_mode));
        const auto payload = payload_result.ReadProductBytes("game-data/" + std::string(payload_mode), payload_dependency);
        const auto hash_bytes = hash_result.ReadProductBytes("game-data/" + std::string(hash_mode), hash_dependency);
        spec.upstream = {payload_dependency, hash_dependency};
        if (simulation)
        {
            hs::SimulationRules rules;
            const auto decoded = hs::DecodeSimulationRules(Bytes(std::string_view(payload)), rules);
            Require(decoded.Succeeded(), "invalid simulation wire payload");
        }
        else
        {
            hs::PresentationCatalog catalog;
            const auto decoded = hs::DecodePresentationCatalog(Bytes(std::string_view(payload)), catalog);
            Require(decoded.Succeeded(), "invalid presentation wire payload");
        }
        bytes = BuildCooked(payload,
                            simulation ? hs::SimulationRulesSchemaHash()
                                       : hs::PresentationCatalogSchemaHash(),
                            ParseLegacyHash(hash_bytes));
        filename = simulation ? "simulation_rules.hsbin" : "presentation_catalog.hsbin";
        logical_id = simulation ? "game-data/simulation-rules" :
                                  "game-data/presentation-catalog";
    }
    else
        throw std::runtime_error("hs_game_data: unsupported action mode");

    const auto stage = ap::CreateStage(build_root / "Actions" / spec.namespace_path);
    try
    {
        ap::WriteBytes(stage / filename, Bytes(std::string_view(bytes)));
        ap::Publish(build_root, spec, stage, {ap::HashProduct(logical_id, filename, stage / filename)});
    }
    catch (...)
    {
        ap::RemoveStageAfterFailure(stage);
        throw;
    }
    ap::RemoveStage(stage);
    std::cout << spec.action_id << " published\n";
}
} // namespace

int wmain(int argc, wchar_t **argv)
{
    std::string mode;
    ap::Json action_id = nullptr;
    fs::path source_root;
    fs::path build_root;
    try
    {
        for (int i = 1; i < argc; ++i)
        {
            const std::wstring_view arg = argv[i];
            if (arg == L"--source-root" && source_root.empty() && ++i < argc)
                source_root = fs::path(argv[i]);
            else if (arg == L"--build-root" && build_root.empty() && ++i < argc)
                build_root = fs::path(argv[i]);
            else if (arg.starts_with(L"--") && mode.empty())
            {
                for (const auto character : arg.substr(2))
                {
                    Require((character >= L'a' && character <= L'z') ||
                            character == L'-', "action mode must be ASCII");
                    mode.push_back(static_cast<char>(character));
                }
            }
            else
                throw std::runtime_error("hs_game_data: invalid command line");
        }
        Require(!mode.empty() && !source_root.empty() && !build_root.empty(),
                "usage: hs_game_data --<action> --source-root <absolute> --build-root <absolute>");
        source_root = source_root.lexically_normal();
        build_root = build_root.lexically_normal();
        if (mode == "validate-only")
            ValidateOnly(source_root, build_root);
        else
        {
            if (mode == "simulation-payload" || mode == "presentation-payload" ||
                mode == "gameplay-identity" || mode == "content-identity" ||
                mode == "finalize-simulation" || mode == "finalize-presentation")
                action_id = "game-data." + mode;
            Produce(mode, source_root, build_root);
        }
        return 0;
    }
    catch (const std::exception &error)
    {
        ap::ReportFailure("hs_game_data", error.what(),
                          {{"action_id", action_id}, {"mode", mode},
                           {"source_root", ap::DiagnosticPath(source_root)},
                           {"build_root", ap::DiagnosticPath(build_root)}});
        return 1;
    }
}
