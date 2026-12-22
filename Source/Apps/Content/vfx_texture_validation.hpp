#pragma once
#include <nlohmann/json.hpp>
#include <filesystem>

namespace hs::content
{
void ValidateVfxTexture(const nlohmann::json &entry, const std::filesystem::path &path);
}
