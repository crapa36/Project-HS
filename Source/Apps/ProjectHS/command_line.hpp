#pragma once

#include <hs/runtime/application.hpp>

#include <span>
#include <string_view>

namespace hs
{

[[nodiscard]] ApplicationConfig ParseProjectHsArguments(
    std::span<const std::string_view> args);

}
