#pragma once

#include <Windows.h>
#include <dxgi1_4.h>

#include <chrono>

namespace hs
{
class FrameLatencyLimiter
{
  public:
    static constexpr UINT kMaximumQueuedFrames = 2;
    static constexpr std::chrono::milliseconds kMaximumWait{100};

    FrameLatencyLimiter() = default;
    ~FrameLatencyLimiter() { Reset(); }
    FrameLatencyLimiter(const FrameLatencyLimiter &) = delete;
    FrameLatencyLimiter &operator=(const FrameLatencyLimiter &) = delete;

    [[nodiscard]] HRESULT Bind(IDXGISwapChain2 &chain)
    {
        Reset();
        if (const auto hr = chain.SetMaximumFrameLatency(kMaximumQueuedFrames); FAILED(hr)) return hr;
        waitable_ = chain.GetFrameLatencyWaitableObject();
        return waitable_ ? S_OK : E_FAIL;
    }
    void Reset() noexcept
    {
        if (waitable_) CloseHandle(waitable_);
        waitable_ = nullptr;
        slot_held_ = false;
    }
    void AcquireSlot() noexcept
    {
        if (!waitable_ || slot_held_) return;
        slot_held_ = WaitForSingleObjectEx(waitable_, static_cast<DWORD>(kMaximumWait.count()), FALSE) ==
            WAIT_OBJECT_0;
    }
    void Presented() noexcept { slot_held_ = false; }

  private:
    HANDLE waitable_{};
    bool slot_held_{};
};
}
