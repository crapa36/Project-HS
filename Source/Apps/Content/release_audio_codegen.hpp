#pragma once
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>

namespace hs::audio_content
{
struct ReleaseAudio
{
    std::string pcm;
    std::string identity;
    std::uint64_t preload_bytes{}, transition_bytes{};
    std::uint32_t preload_samples{}, transition_samples{};
};
[[nodiscard]] ReleaseAudio BuildReleaseAudio(std::string_view catalog,
    const std::function<std::string(std::string_view)> &read_wave, std::uint64_t pcm_offset);
}
