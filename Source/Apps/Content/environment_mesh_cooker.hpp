#pragma once
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>
namespace hs::content
{
[[nodiscard]] std::vector<std::string> EnvironmentMeshProducts(std::string_view mesh);
void CookEnvironmentMesh(const std::filesystem::path &source, std::string_view mesh,
                         const std::filesystem::path &output_directory);
}
