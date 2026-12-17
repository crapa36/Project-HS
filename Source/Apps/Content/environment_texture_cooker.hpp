#pragma once
#include <filesystem>
#include <string>
#include <vector>
struct ID3D11Device;
namespace hs::content
{
std::vector<std::filesystem::path> EnvironmentTextureRoleInputs(
    const std::filesystem::path& source, const std::string& group, const std::string& role);
std::string EnvironmentTextureRoleProduct(
    const std::filesystem::path& source, const std::string& group, const std::string& role);
void CookEnvironmentTextureRole(const std::filesystem::path& source, const std::string& group,
                                const std::string& role, const std::filesystem::path& output,
                                ID3D11Device* device);
}
