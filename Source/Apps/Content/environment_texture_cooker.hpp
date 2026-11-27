#pragma once
#include <filesystem>
#include <string>
#include <vector>
struct ID3D11Device;
namespace hs::content
{
struct EnvironmentTextureRoleRequest
{
    std::string group;
    std::string role;
    std::filesystem::path output;
};

std::vector<std::filesystem::path> EnvironmentTextureRoleInputs(
    const std::filesystem::path& source, const std::string& group, const std::string& role);
std::string EnvironmentTextureRoleProduct(
    const std::filesystem::path& source, const std::string& group, const std::string& role);
void CookEnvironmentTextureRoles(const std::filesystem::path& source,
                                const std::vector<EnvironmentTextureRoleRequest>& requests,
                                ID3D11Device* device);
}
