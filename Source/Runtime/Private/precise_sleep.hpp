#pragma once

#include <Windows.h>

#include <algorithm>
#include <chrono>
#include <thread>

#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif

namespace hs::runtime_detail
{

// std::this_thread::sleep_* rounds up to the system timer period, which is
// 15.6 ms unless some process raised it: coarser than one 60 Hz step. A
// high-resolution waitable timer (Windows 10 1803+) wakes within about a
// millisecond without changing the global timer period. If it cannot be
// created, this falls back to the standard sleep.
// One instance per thread; it is not shared.
class PreciseSleeper
{
  public:
    PreciseSleeper() noexcept
        : timer_(CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                        TIMER_ALL_ACCESS))
    {
    }
    ~PreciseSleeper()
    {
        if (timer_) CloseHandle(timer_);
    }
    PreciseSleeper(const PreciseSleeper &) = delete;
    PreciseSleeper &operator=(const PreciseSleeper &) = delete;

    void SleepFor(std::chrono::nanoseconds duration)
    {
        if (duration <= std::chrono::nanoseconds::zero()) return;
        if (timer_)
        {
            LARGE_INTEGER due{};
            // Negative = relative, in 100 ns units.
            due.QuadPart = -std::max<LONGLONG>(1, duration.count() / 100);
            if (SetWaitableTimerEx(timer_, &due, 0, nullptr, nullptr, nullptr, 0) &&
                WaitForSingleObject(timer_, INFINITE) == WAIT_OBJECT_0)
                return;
        }
        std::this_thread::sleep_for(duration);
    }
    void SleepUntil(std::chrono::steady_clock::time_point deadline)
    {
        SleepFor(deadline - std::chrono::steady_clock::now());
    }

  private:
    HANDLE timer_{};
};

} // namespace hs::runtime_detail
