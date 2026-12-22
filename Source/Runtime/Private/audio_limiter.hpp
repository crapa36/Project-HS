#pragma once
#include <Windows.h>
#include <wrl/implements.h>
#include <xapo.h>
#include <xaudio2.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <vector>

namespace hs::audio_detail
{
// IXAPO is implemented directly because xapobase.lib does not link with the static CRT.
class __declspec(uuid("5b0c7c0e-6f0a-4b52-9d0b-3a1f7e2c9d41")) MasterLimiter final
    : public Microsoft::WRL::RuntimeClass<Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::ClassicCom>, IXAPO>
{
  public:
    // XAudio2 effect chains run on 32-bit float, so only the matching format is accepted.
    STDMETHOD(GetRegistrationProperties)(XAPO_REGISTRATION_PROPERTIES **properties) override
    {
        *properties = static_cast<XAPO_REGISTRATION_PROPERTIES *>(XAPOAlloc(sizeof(kProperties)));
        if (!*properties) return E_OUTOFMEMORY;
        **properties = kProperties;
        return S_OK;
    }
    STDMETHOD(IsInputFormatSupported)(const WAVEFORMATEX *output, const WAVEFORMATEX *input,
                                      WAVEFORMATEX **nearest) override
    {
        if (nearest) *nearest = nullptr;
        return Matches(*input, *output) ? S_OK : XAPO_E_FORMAT_UNSUPPORTED;
    }
    STDMETHOD(IsOutputFormatSupported)(const WAVEFORMATEX *input, const WAVEFORMATEX *output,
                                       WAVEFORMATEX **nearest) override
    {
        return IsInputFormatSupported(output, input, nearest);
    }
    STDMETHOD(Initialize)(const void *, UINT32) override { return S_OK; }

    STDMETHOD(LockForProcess)(UINT32, const XAPO_LOCKFORPROCESS_PARAMETERS *input,
                              UINT32, const XAPO_LOCKFORPROCESS_PARAMETERS *output) override
    {
        if (!Matches(*input[0].pFormat, *output[0].pFormat)) return XAPO_E_FORMAT_UNSUPPORTED;
        channels_ = input[0].pFormat->nChannels;
        const float rate = static_cast<float>(input[0].pFormat->nSamplesPerSec);
        window_ = std::clamp(static_cast<std::uint32_t>(rate * kLookAheadSeconds), 1u, kMaximumWindow);
        release_ = 1.0f - std::exp(-1.0f / (rate * kReleaseSeconds));
        try { delay_.assign(std::size_t{window_} * channels_, 0.0f); }
        catch (...) { return E_OUTOFMEMORY; }
        Clear();
        return S_OK;
    }
    STDMETHOD_(void, UnlockForProcess)() override {}
    STDMETHOD_(void, Reset)() override { Clear(); }
    STDMETHOD_(UINT32, CalcInputFrames)(UINT32 frames) override { return frames; }
    STDMETHOD_(UINT32, CalcOutputFrames)(UINT32 frames) override { return frames; }

    STDMETHOD_(void, Process)(UINT32, const XAPO_PROCESS_BUFFER_PARAMETERS *input,
                              UINT32, XAPO_PROCESS_BUFFER_PARAMETERS *output, BOOL enabled) override
    {
        const auto frames = input[0].ValidFrameCount;
        const bool silent = input[0].BufferFlags == XAPO_BUFFER_SILENT;
        const auto *source = static_cast<const float *>(input[0].pBuffer);
        auto *target = static_cast<float *>(output[0].pBuffer);
        output[0].ValidFrameCount = frames;
        output[0].BufferFlags = XAPO_BUFFER_VALID;
        for (UINT32 frame = 0; frame < frames; ++frame, source += channels_, target += channels_)
        {
            float peak = 0.0f;
            if (!silent)
                for (std::uint32_t c = 0; c < channels_; ++c) peak = std::max(peak, std::abs(source[c]));
            const float gain = enabled ? NextGain(peak > kCeiling ? kCeiling / peak : 1.0f) : 1.0f;
            auto *delayed = delay_.data() + std::size_t{cursor_} * channels_;
            for (std::uint32_t c = 0; c < channels_; ++c)
            {
                const float incoming = silent ? 0.0f : source[c];
                target[c] = delayed[c] * gain;
                delayed[c] = incoming;
            }
            cursor_ = cursor_ + 1 == window_ ? 0 : cursor_ + 1;
        }
    }

  private:
    static constexpr float kCeiling = 0.97f, kLookAheadSeconds = 0.002f, kReleaseSeconds = 0.12f;
    static constexpr std::uint32_t kMaximumWindow =
        static_cast<std::uint32_t>(XAUDIO2_MAX_SAMPLE_RATE * kLookAheadSeconds + 0.5f);
    static constexpr std::uint32_t kMaximumHold = kMaximumWindow + 1;
    static inline const XAPO_REGISTRATION_PROPERTIES kProperties{
        __uuidof(MasterLimiter), L"HS master limiter", L"", 1, 0,
        XAPO_FLAG_CHANNELS_MUST_MATCH | XAPO_FLAG_FRAMERATE_MUST_MATCH | XAPO_FLAG_BITSPERSAMPLE_MUST_MATCH |
            XAPO_FLAG_BUFFERCOUNT_MUST_MATCH | XAPO_FLAG_INPLACE_SUPPORTED, 1, 1, 1, 1};

    static bool Matches(const WAVEFORMATEX &a, const WAVEFORMATEX &b) noexcept
    {
        return a.wBitsPerSample == 32 && b.wBitsPerSample == 32 && a.nChannels == b.nChannels &&
            a.nSamplesPerSec == b.nSamplesPerSec;
    }
    void Clear() noexcept
    {
        std::ranges::fill(delay_, 0.0f);
        smooth_.fill(1.0f);
        sum_ = Hold();
        envelope_ = 1.0f;
        cursor_ = head_ = count_ = smooth_cursor_ = 0;
        frame_ = 0;
    }
    std::uint32_t Hold() const noexcept { return window_ + 1; }
    float NextGain(float wanted) noexcept
    {
        const float lowest = SlidingMinimum(wanted);
        envelope_ = lowest < envelope_ ? lowest : envelope_ + (lowest - envelope_) * release_;
        return BoxAverage(envelope_);
    }
    float SlidingMinimum(float wanted) noexcept
    {
        while (count_ && queue_[(head_ + count_ - 1) % kMaximumHold].gain >= wanted) --count_;
        queue_[(head_ + count_++) % kMaximumHold] = {frame_, wanted};
        if (frame_ - queue_[head_].frame >= Hold()) { head_ = (head_ + 1) % kMaximumHold; --count_; }
        ++frame_;
        return queue_[head_].gain;
    }
    float BoxAverage(float gain) noexcept
    {
        sum_ += double(gain) - smooth_[smooth_cursor_];
        smooth_[smooth_cursor_] = gain;
        smooth_cursor_ = smooth_cursor_ + 1 == Hold() ? 0 : smooth_cursor_ + 1;
        return static_cast<float>(sum_ / Hold());
    }

    struct Needed { std::uint64_t frame; float gain; };
    std::vector<float> delay_;
    std::array<Needed, kMaximumHold> queue_{};
    std::array<float, kMaximumHold> smooth_{};
    double sum_{};
    std::uint64_t frame_{};
    float envelope_{1.0f}, release_{};
    std::uint32_t channels_{}, window_{}, cursor_{}, head_{}, count_{}, smooth_cursor_{};
};
}
