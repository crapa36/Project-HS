#ifndef HS_CONTACT_MAP_HLSLI
#define HS_CONTACT_MAP_HLSLI

// Ground marks of the player's body. Cells are fixed in the world and wrap around the buffer.
// Regions in words: soil, grass, then this frame's body seen from below at both cell sizes.
static const int kSoilEdge = 2048, kGrassEdge = 512, kFineEdge = 256, kCoarseEdge = 32;
static const float kSoilCellMetres = 0.0125, kGrassCellMetres = 0.1;
static const uint kGrassBase = kSoilEdge * kSoilEdge;
static const uint kFineBase = kGrassBase + 4 * kGrassEdge * kGrassEdge;
static const uint kCoarseBase = kFineBase + kFineEdge * kFineEdge;

static const float kContactStampRate = 15.0;
static const float kContactUntouched = 1e6;

uint HsSoilAddress(int2 cell)
{
    const uint2 wrapped = uint2(cell & (kSoilEdge - 1));
    return 4u * (wrapped.y * kSoilEdge + wrapped.x);
}

// Four words: lean now, lean last frame, lean when last touched, stamp.
uint HsGrassAddress(int2 cell)
{
    const uint2 wrapped = uint2(cell & (kGrassEdge - 1));
    return 4u * kGrassBase + 16u * (wrapped.y * kGrassEdge + wrapped.x);
}

// A stamp holds the time of the touch and which repeat of the buffer the cell belongs to.
uint HsContactTile(int2 cell, int edge_log2)
{
    const uint2 tile = uint2((cell >> edge_log2) & 7);
    return (tile.x | tile.y << 3u) << 18u;
}

uint HsContactStamp(int2 cell, int edge_log2, float now)
{
    return HsContactTile(cell, edge_log2) | (uint(now * kContactStampRate) + 1u);
}

float HsContactAge(uint stamp, int2 cell, int edge_log2, float now)
{
    if ((stamp & 0x3ffffu) == 0u || (stamp & 0xfc0000u) != HsContactTile(cell, edge_log2)) return kContactUntouched;
    return max(0.0, now - float((stamp & 0x3ffffu) - 1u) / kContactStampRate);
}

// Dents are positive, the soil pushed up around them negative.
float HsUnpackDent(uint value)
{
    return float(int(value) >> 24) * (1.0 / 127.0);
}

float2 HsUnpackLean(uint value)
{
    return float2(int2(value << 16u, value) >> 16) * (1.0 / 32767.0);
}

uint HsPackLean(float2 lean)
{
    const int2 value = int2(round(clamp(lean, -1.0, 1.0) * 32767.0));
    return (uint(value.x) & 0xffffu) | uint(value.y) << 16u;
}

#endif
