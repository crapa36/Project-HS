#ifndef HS_STREAMING_PRIORITY_HLSLI
#define HS_STREAMING_PRIORITY_HLSLI

// Geometry page demand is a priority ratio (projected error / allowed error)
// stored as its float bits. Non-negative floats keep their order as uint, so
// InterlockedMax and the CPU stream queues compare the bits directly.
// HLOD priorities stay in (0, 1] and refinement priorities start at 1, so the
// pool evicts an HLOD page before any page a refinement cut still demands.
#define HS_STREAMING_PRIORITY_HLOD 0u
#define HS_STREAMING_PRIORITY_REFINEMENT 1u
#define HS_STREAMING_PRIORITY_HLOD_FLOOR float(1.0e-6)
#define HS_STREAMING_PRIORITY_REFINEMENT_FLOOR float(1.0)

#ifdef HS_STREAMING_PRIORITY_NATIVE
#include <algorithm>
#include <bit>
#include <cstdint>
#define HS_STREAMING_FUNCTION inline constexpr std::uint32_t
#define HS_STREAMING_UINT std::uint32_t
#define HS_STREAMING_ASUINT std::bit_cast<std::uint32_t>
#define HS_STREAMING_MAX std::max
#define HS_STREAMING_SATURATE(value) std::clamp(value, 0.0f, 1.0f)
#else
#define HS_STREAMING_FUNCTION uint
#define HS_STREAMING_UINT uint
#define HS_STREAMING_ASUINT asuint
#define HS_STREAMING_MAX max
#define HS_STREAMING_SATURATE saturate
#endif

HS_STREAMING_FUNCTION HsEncodeStreamingPriority(HS_STREAMING_UINT kind, float ratio)
{
    return HS_STREAMING_ASUINT(kind == HS_STREAMING_PRIORITY_HLOD
        ? HS_STREAMING_MAX(HS_STREAMING_SATURATE(ratio), HS_STREAMING_PRIORITY_HLOD_FLOOR)
        : HS_STREAMING_MAX(ratio, HS_STREAMING_PRIORITY_REFINEMENT_FLOOR));
}

#undef HS_STREAMING_FUNCTION
#undef HS_STREAMING_UINT
#undef HS_STREAMING_ASUINT
#undef HS_STREAMING_MAX
#undef HS_STREAMING_SATURATE

#ifdef HS_STREAMING_PRIORITY_NATIVE
static_assert(HsEncodeStreamingPriority(HS_STREAMING_PRIORITY_HLOD, 2.0f) <=
              HsEncodeStreamingPriority(HS_STREAMING_PRIORITY_REFINEMENT, 0.0f));
#endif

#endif
