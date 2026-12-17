#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "producer_inputs.hpp"
#include "../Content/environment_histogram_cooker.hpp"
#include "../Content/environment_texture_cooker.hpp"

#include <Windows.h>
#include <d3d11.h>
#include <dxgi.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstdint>
#include <functional>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace
{
namespace fs = std::filesystem;
namespace ap = hs::asset_pipeline;
using hs::environment_producer::AddInputs;
using hs::environment_producer::InputSnapshot;
using hs::environment_producer::IsCurrent;
using hs::environment_producer::Require;
constexpr std::uint32_t kHistogramRecipeVersion=3;
constexpr std::uint32_t kTextureRoleRecipeVersion=1;

struct ScopedComInitialization
{
    HRESULT result{CoInitializeEx(nullptr, COINIT_MULTITHREADED)};
    ~ScopedComInitialization()
    {
        if (SUCCEEDED(result)) CoUninitialize();
    }
};

Microsoft::WRL::ComPtr<ID3D11Device> HardwareCompressor()
{
    Microsoft::WRL::ComPtr<ID3D11Device> device;
    const D3D_FEATURE_LEVEL levels[]{D3D_FEATURE_LEVEL_11_0};
    const HRESULT result = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE,
        nullptr, 0, levels, 1, D3D11_SDK_VERSION, device.GetAddressOf(),
        nullptr, nullptr);
    if (FAILED(result))
        std::cout << "Environment BC7: D3D11 hardware unavailable (HRESULT " << result
                  << "); using CPU compressor\n";
    return device;
}

std::string EncoderIdentity(ID3D11Device *device)
{
    if (!device) return ".cpu-bc7";
    Microsoft::WRL::ComPtr<IDXGIDevice> dxgi_device;
    Microsoft::WRL::ComPtr<IDXGIAdapter> adapter;
    DXGI_ADAPTER_DESC description{};
    LARGE_INTEGER driver{};
    Require(SUCCEEDED(device->QueryInterface(IID_PPV_ARGS(&dxgi_device))) &&
            SUCCEEDED(dxgi_device->GetAdapter(&adapter)) &&
            SUCCEEDED(adapter->GetDesc(&description)) &&
            SUCCEEDED(adapter->CheckInterfaceSupport(__uuidof(IDXGIDevice), &driver)),
            "GPU compressor adapter/driver identity is unavailable");
    // The actual compression device supplies this identity; adapter enumeration
    // order and machine-specific LUIDs do not participate in content identity.
    return ".d3d11-bc7." + std::to_string(description.VendorId) + "." +
           std::to_string(description.DeviceId) + "." +
           std::to_string(description.SubSysId) + "." +
           std::to_string(description.Revision) + "." +
           std::to_string(static_cast<std::uint64_t>(driver.QuadPart));
}

// Predicts EncoderIdentity without creating a device, so an up-to-date action stays cheap.
std::string DefaultEncoderIdentity()
{
    Microsoft::WRL::ComPtr<IDXGIFactory> factory;
    Microsoft::WRL::ComPtr<IDXGIAdapter> adapter;
    DXGI_ADAPTER_DESC description{};
    LARGE_INTEGER driver{};
    if(FAILED(CreateDXGIFactory(IID_PPV_ARGS(&factory))) ||
       FAILED(factory->EnumAdapters(0,&adapter)) ||
       FAILED(adapter->GetDesc(&description)) ||
       FAILED(adapter->CheckInterfaceSupport(__uuidof(IDXGIDevice),&driver)))
        return ".cpu-bc7";
    return ".d3d11-bc7."+std::to_string(description.VendorId)+"."+
        std::to_string(description.DeviceId)+"."+std::to_string(description.SubSysId)+"."+
        std::to_string(description.Revision)+"."+
        std::to_string(static_cast<std::uint64_t>(driver.QuadPart));
}

struct TextureAction
{
    ap::ActionSpec spec;
    std::string recipe;
    bool gpu{};
    std::function<std::vector<fs::path>(const fs::path&)> inputs;
    std::function<std::vector<std::string>(const fs::path&)> names;
    std::function<void(const fs::path&, const fs::path&, ID3D11Device*)> cook;
};

TextureAction RoleAction(const std::string& group, const std::string& role)
{
    TextureAction action;
    action.spec.action_id="environment.texture."+group+"."+role;
    action.spec.recipe_version=kTextureRoleRecipeVersion;
    action.spec.namespace_path="environment/textures/"+group+"/"+role;
    action.recipe="project-hs.environment.texture-role";
    action.gpu=role=="base_color";
    action.inputs=[=](const fs::path& source) {
        return hs::content::EnvironmentTextureRoleInputs(source,group,role);
    };
    action.names=[=](const fs::path& source) {
        return std::vector{hs::content::EnvironmentTextureRoleProduct(source,group,role)};
    };
    action.cook=[=](const fs::path& source,const fs::path& stage,ID3D11Device* device) {
        hs::content::CookEnvironmentTextureRole(source,group,role,stage,device);
    };
    return action;
}

TextureAction HistogramAction()
{
    TextureAction action;
    action.spec.action_id="environment.histogram";
    action.spec.recipe_version=kHistogramRecipeVersion;
    action.spec.namespace_path="environment/histogram";
    action.recipe="project-hs.environment.histogram";
    action.gpu=true;
    action.inputs=hs::content::EnvironmentHistogramInputs;
    action.names=[](const fs::path&) {
        return std::vector<std::string>{"environment_terrain_gaussian.dds","environment_terrain_histogram.dds"};
    };
    action.cook=hs::content::CookEnvironmentHistogram;
    return action;
}

void Produce(const fs::path& source_root,const fs::path& build_root,TextureAction action)
{
    const fs::path texture_directory="ContentSource/Textures/Environment";
    auto& spec=action.spec;
    spec.recipe_id=action.recipe+(action.gpu?DefaultEncoderIdentity():".cpu-bc7");
    AddInputs(spec,source_root,action.inputs(source_root/texture_directory));
    std::ranges::sort(spec.inputs,{},&ap::Input::logical_id);
    auto names=action.names(source_root/texture_directory);
    if(IsCurrent(build_root,spec,names)) return;
    const auto input_stage=ap::CreateStage(build_root/"Actions"/spec.namespace_path);
    try {
        InputSnapshot snapshot{source_root,input_stage,{}};
        const auto frozen=input_stage/texture_directory;
        snapshot.Capture(frozen/"project_hs_environment_materials_v9_LEAN.json");
        snapshot.Capture(frozen/"baked_materials.json");
        snapshot.SetInputs(spec,action.inputs(frozen));
        names=action.names(frozen);
        Microsoft::WRL::ComPtr<ID3D11Device> device;
        if(action.gpu) {
            device=HardwareCompressor();
            spec.recipe_id=action.recipe+EncoderIdentity(device.Get());
        }
        if(IsCurrent(build_root,spec,names)) {
            ap::RemoveStage(input_stage);
            return;
        }
        const auto stage=ap::CreateStage(build_root/"Actions"/spec.namespace_path);
        try {
            action.cook(frozen,stage,device.Get());
            Require(std::distance(fs::directory_iterator(stage),fs::directory_iterator{})==
                    static_cast<std::ptrdiff_t>(names.size()),"unexpected environment texture stage files");
            std::vector<ap::Product> products;
            for(const auto& name:names)
                products.push_back(ap::HashProduct("environment/"+name,name,stage/name));
            ap::Publish(build_root,spec,stage,std::move(products));
        } catch(...) {
            ap::RemoveStageAfterFailure(stage);
            throw;
        }
        ap::RemoveStage(stage);
        ap::RemoveStage(input_stage);
        std::cout<<spec.action_id<<" published\n";
    } catch(...) {
        ap::RemoveStageAfterFailure(input_stage);
        throw;
    }
}

} // namespace

int wmain(int argc, wchar_t** argv)
{
    std::string texture;
    bool histogram = false;
    fs::path source_root;
    fs::path build_root;
    try {
        const ScopedComInitialization com;
        Require(SUCCEEDED(com.result) || com.result == RPC_E_CHANGED_MODE,
                "COM initialization failed");
        for (int i = 1; i < argc; ++i) {
            const std::wstring_view arg = argv[i];
            if (arg == L"--source-root" && source_root.empty() && ++i < argc)
                source_root = fs::path(argv[i]);
            else if (arg == L"--build-root" && build_root.empty() && ++i < argc)
                build_root = fs::path(argv[i]);
            else if (arg == L"--texture" && texture.empty() && ++i < argc)
                texture = fs::path(argv[i]).string();
            else if (arg == L"--histogram" && !histogram)
                histogram = true;
            else
                throw std::runtime_error("hs_environment: invalid command line");
        }
        const auto separator = texture.find('/');
        Require(histogram != !texture.empty() && (histogram || separator != std::string::npos) &&
                !source_root.empty() && !build_root.empty(),
                "usage: hs_environment (--texture <group>/<role> | --histogram) "
                "--source-root <absolute> --build-root <absolute>");
        const auto normalized_source_root = source_root.lexically_normal();
        const auto normalized_build_root = build_root.lexically_normal();
        Require(normalized_source_root.is_absolute() && normalized_build_root.is_absolute(),
                "source and build roots must be absolute");
        ap::RequireDirectory(normalized_source_root);
        ap::MakeDirectory(normalized_build_root);
        Produce(normalized_source_root, normalized_build_root,
                histogram ? HistogramAction()
                          : RoleAction(texture.substr(0, separator), texture.substr(separator + 1)));
        return 0;
    } catch (const std::exception& error) {
        ap::ReportFailure("hs_environment", error.what(),
                          {{"texture", histogram ? "histogram" : texture},
                           {"source_root", ap::DiagnosticPath(source_root)},
                           {"build_root", ap::DiagnosticPath(build_root)}});
        return 1;
    }
}
