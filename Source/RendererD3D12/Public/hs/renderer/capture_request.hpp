#pragma once

#include <cstdint>
#include <filesystem>

namespace hs
{

enum class CaptureKind : std::uint8_t
{
    Color,
    SurfaceDiagnostics,
    GeometryDiagnostics,
    VisibilityDiagnostics,
};

struct CaptureRequest
{
    std::filesystem::path path;
    CaptureKind kind{CaptureKind::Color};
};

} // namespace hs
