#include "../AssetPipeline/action.hpp"
#include "../AssetPipeline/vfx_texture_specs.hpp"
#include "../Content/vfx_cooker.hpp"
#include <hs/render_data/dds_texture.hpp>

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <ranges>
#include <set>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace
{
namespace fs = std::filesystem;
namespace ap = hs::asset_pipeline;
using Json = nlohmann::json;
constexpr const char *kActionId = "vfx.vfx-runtime";

[[noreturn]] void Fail(const std::string &message)
{
    throw std::runtime_error("hs_vfx_content: " + message);
}

void Require(bool condition, const std::string &message)
{
    if (!condition)
        Fail(message);
}

std::span<const std::byte> Bytes(std::string_view text)
{
    return std::as_bytes(std::span(text.data(), text.size()));
}

Json ReadJson(const fs::path &path)
{
    return Json::parse(ap::ReadBytes(path));
}

std::string ProductId(std::string_view filename)
{
    return "vfx/" + std::string(filename);
}

std::string TextureProductId(std::string_view filename)
{
    return "vfx/Content/Textures/VFX/" + std::string(filename);
}

void WriteProduct(std::vector<ap::Product> &products, const fs::path &stage,
                  std::string logical_id, const std::string &filename, std::span<const std::byte> bytes)
{
    std::ofstream output(stage / filename, std::ios::binary | std::ios::trunc);
    output.write(reinterpret_cast<const char *>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    output.close();
    Require(static_cast<bool>(output), "cannot write " + filename);
    products.push_back(ap::HashProduct(std::move(logical_id), filename, stage / filename));
}

void ValidateTexture(const ap::VfxTextureSpec &spec, const fs::path &path)
{
    const auto text = ap::ReadBytes(path);
    const auto dds = hs::render_data::DecodeDdsTexture(Bytes(text));
    hs::render_data::ValidateDdsTextureRole(dds, spec.volume ? hs::render_data::DdsTextureRole::VfxVolume
        : hs::render_data::DdsTextureRole::VfxTexture, spec.description);
}

bool Current(const fs::path &build_root, const ap::ActionSpec &spec,
             const std::vector<std::string> &expected)
{
    const auto result_path = build_root / "Actions" / spec.namespace_path / "result.json";
    if (!fs::exists(result_path))
        return false;
    if (!fs::exists(result_path.parent_path() / "result.d"))
        return false;
    const auto result = ReadJson(result_path);
    if (result.at("schema_version") != 1 || result.at("action_id") != spec.action_id ||
        result.at("namespace_path") != spec.namespace_path ||
        result.at("action_key") != ap::ActionKey(spec))
        return false;
    const auto set_id = result.at("product_set_id").get<std::string>();
    Require(set_id.size() == 64 && std::ranges::all_of(set_id, [](unsigned char ch) {
                return (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f');
            }), "invalid current ProductSetId");
    const auto &products = result.at("products");
    if (!products.is_array() || products.size() != expected.size())
        return false;
    std::set<std::string> found;
    for (const auto &product : products)
    {
        const auto id = product.at("logical_id").get<std::string>();
        const auto locator = product.at("locator").get<std::string>();
        const auto filename = fs::path(locator).filename().string();
        if (!found.insert(id).second ||
            locator != (fs::path("Products") / spec.namespace_path / filename).generic_string())
            return false;
        const auto path = build_root / fs::path(locator);
        if (!fs::exists(path))
            return false;
        ap::RequireRegularFile(path);
        if (fs::file_size(path) != product.at("size").get<std::uint64_t>() ||
            ap::Sha256File(path) != product.at("digest").get<std::string>())
            return false;
    }
    return found == std::set<std::string>(expected.begin(), expected.end());
}

void Produce(const fs::path &source_root, const fs::path &build_root)
{
    Require(source_root.is_absolute() && build_root.is_absolute(),
            "source and build roots must be absolute");
    ap::RequireDirectory(source_root);
    ap::MakeDirectory(build_root);
    ap::ActionSpec action;
    action.action_id = kActionId;
    action.recipe_id = "project-hs.vfx-vfx-runtime";
    action.recipe_version = 4;
    action.namespace_path = "vfx/vfx-runtime";
    const auto texture_root = source_root / "ContentSource/Textures/VFX";
    constexpr const char *source_name = "ContentSource/VFX/effects.json";
    constexpr std::string_view gradient_lut = "vfx_gradient_lut";
    const auto source_text = ap::ReadBytes(source_root / source_name);
    action.inputs.push_back({source_name, source_root / source_name, ap::Sha256Bytes(Bytes(source_text))});
    std::vector<std::string> expected{ProductId("vfx_effects.hsbin")};
    for (const auto &texture : ap::kVfxTextureSpecs)
    {
        const auto filename = std::string(texture.name) + ".dds";
        expected.push_back(TextureProductId(filename));
        if (texture.name != gradient_lut)
            action.inputs.push_back(ap::HashInput("ContentSource/Textures/VFX/" + filename, texture_root / filename));
    }
    std::ranges::sort(action.inputs, {}, &ap::Input::logical_id);
    if (Current(build_root, action, expected))
    {
        return;
    }

    const auto stage = ap::CreateStage(build_root / "Actions" / action.namespace_path);
    try
    {
        std::vector<ap::Product> products;
        const auto source = Json::parse(source_text);
        for (const auto &texture : ap::kVfxTextureSpecs)
        {
            const auto filename = std::string(texture.name) + ".dds";
            const auto staged = stage / filename;
            if (texture.name == gradient_lut)
                WriteProduct(products, stage, TextureProductId(filename), filename, hs::content::CookVfxGradientLut(source));
            else
            {
                const auto copied = ap::CopyAndHashInput("ContentSource/Textures/VFX/" + filename, texture_root / filename, staged);
                const auto original = std::ranges::find(action.inputs, copied.logical_id, &ap::Input::logical_id);
                Require(original != action.inputs.end() && copied.digest == original->digest,
                        "VFX source DDS changed during cooking");
                products.push_back({TextureProductId(filename), filename, copied.digest, fs::file_size(staged), {}});
            }
            ValidateTexture(texture, staged);
        }
        WriteProduct(products, stage, ProductId("vfx_effects.hsbin"), "vfx_effects.hsbin",
                     hs::EncodeVfxImage(hs::content::CookVfxImage(source)));
        ap::Publish(build_root, action, stage, std::move(products));
    }
    catch (...)
    {
        ap::RemoveStageAfterFailure(stage);
        throw;
    }
    ap::RemoveStage(stage);
}
}

int wmain(int argc, wchar_t **argv)
{
    fs::path source_root;
    fs::path build_root;
    try
    {
        for (int i = 1; i < argc; ++i)
        {
            const std::wstring_view argument = argv[i];
            if (argument == L"--source-root" && source_root.empty() && ++i < argc)
                source_root = fs::path(argv[i]);
            else if (argument == L"--build-root" && build_root.empty() && ++i < argc)
                build_root = fs::path(argv[i]);
            else
                Fail("usage: hs_vfx_content --source-root <absolute> --build-root <absolute>");
        }
        Require(!source_root.empty() && !build_root.empty(),
                "usage: hs_vfx_content --source-root <absolute> --build-root <absolute>");
        Produce(source_root.lexically_normal(), build_root.lexically_normal());
        return 0;
    }
    catch (const std::exception &error)
    {
        ap::ReportFailure("hs_vfx_content", error.what(),
                          {{"action_id", kActionId},
                           {"source_root", ap::DiagnosticPath(source_root)},
                           {"build_root", ap::DiagnosticPath(build_root)}});
        return 1;
    }
}
