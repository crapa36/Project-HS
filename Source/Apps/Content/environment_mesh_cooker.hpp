#pragma once
#include <filesystem>
#include <string>
#include <vector>
namespace hs::content
{
[[nodiscard]] std::vector<std::string> EnvironmentMeshProductNames();
void CookEnvironmentMeshes(const std::filesystem::path &source_json,
                           const std::filesystem::path &output);
}
