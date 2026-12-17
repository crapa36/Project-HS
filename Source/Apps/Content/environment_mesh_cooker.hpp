#pragma once
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>
namespace hs::content
{
// Product file names of every LOD of one mesh, finest first.
[[nodiscard]] std::vector<std::string> EnvironmentMeshProducts(std::string_view mesh);
// Cooks every LOD of <mesh>.hsmesh into output_directory under the EnvironmentMeshProducts names.
void CookEnvironmentMesh(const std::filesystem::path &source, std::string_view mesh,
                         const std::filesystem::path &output_directory);
}
