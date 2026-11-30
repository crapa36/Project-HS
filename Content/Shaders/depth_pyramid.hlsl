cbuffer FrameConstants : register(b0)
{
    float4x4 ViewProjection;
    float4x4 PreviousViewProjection;
    float4 TemporalOptions;
    float4 CameraTime;
    float4 LightDirectionIntensity;
    float4 LightColor;
    float4 ScreenSize;
};

cbuffer PyramidConstants : register(b1)
{
    uint PyramidLevel;      // first destination level
    uint PyramidLevelCount; // levels written by this dispatch, 1..4
};

Texture2D<float> SurfaceDepth : register(t0, space6);
RWStructuredBuffer<float> CurrentHzb : register(u0);

uint LevelOffset(uint level, out uint width, out uint height)
{
    width = max((uint)ScreenSize.x, 1u);
    height = max((uint)ScreenSize.y, 1u);
    uint offset = 0;
    for (uint index = 0; index < level; ++index)
    {
        offset += width * height;
        width = max((width + 1u) / 2u, 1u);
        height = max((height + 1u) / 2u, 1u);
    }
    return offset;
}

groupshared float PyramidTile[8][8];

// Writes up to four levels per dispatch: each thread reduces one texel of the
// first level, then the group folds its 8x8 tile into 4x4, 2x2 and 1x1 in
// groupshared memory. Level sizes round up, so a parent's children always lie
// in the same group, and out-of-range threads hold their clamped neighbour's
// value. One dispatch and one UAV barrier per level drained the GPU on the
// tiny tail levels; UE's HZB builds 4 mips per dispatch for the same reason.
[numthreads(8, 8, 1)]
void DepthPyramidReduceCS(uint3 dispatch_id : SV_DispatchThreadID, uint3 group_thread : SV_GroupThreadID,
                          uint3 group_id : SV_GroupID)
{
    // Level 0 copies the depth texture, so the first dispatch also replaces
    // the separate init pass and its barrier.
    uint destination_width, destination_height, destination_offset;
    float minimum_depth = 1.0;
    if (PyramidLevel == 0u)
    {
        destination_offset = LevelOffset(0u, destination_width, destination_height);
        const uint2 texel = min(dispatch_id.xy, uint2(destination_width - 1u, destination_height - 1u));
        minimum_depth = SurfaceDepth.Load(int3(texel, 0));
    }
    else
    {
        uint source_width, source_height;
        const uint source_offset =
            LevelOffset(PyramidLevel - 1u, source_width, source_height);
        destination_width = max((source_width + 1u) / 2u, 1u);
        destination_height = max((source_height + 1u) / 2u, 1u);
        destination_offset = source_offset + source_width * source_height;

        const uint2 texel = min(dispatch_id.xy, uint2(destination_width - 1u, destination_height - 1u));
        const uint2 base = texel * 2u;
        [unroll] for (uint y = 0; y < 2; ++y)
        {
            [unroll] for (uint x = 0; x < 2; ++x)
            {
                const uint2 source = min(base + uint2(x, y),
                                         uint2(source_width - 1u, source_height - 1u));
                minimum_depth = min(minimum_depth,
                    CurrentHzb[source_offset + source.y * source_width + source.x]);
            }
        }
    }
    if (dispatch_id.x < destination_width && dispatch_id.y < destination_height)
        CurrentHzb[destination_offset + dispatch_id.y * destination_width + dispatch_id.x] = minimum_depth;

    PyramidTile[group_thread.y][group_thread.x] = minimum_depth;
    uint span = 8u;
    [loop] for (uint level = 1u; level < min(PyramidLevelCount, 4u); ++level)
    {
        GroupMemoryBarrierWithGroupSync();
        const uint child_width = destination_width, child_height = destination_height;
        destination_offset += child_width * child_height;
        destination_width = max((child_width + 1u) / 2u, 1u);
        destination_height = max((child_height + 1u) / 2u, 1u);
        span /= 2u;
        const uint2 position = group_id.xy * span + group_thread.xy;
        const bool active = group_thread.x < span && group_thread.y < span;
        float reduced = 1.0;
        if (active)
        {
            const uint2 local = group_thread.xy * 2u;
            reduced = min(min(PyramidTile[local.y][local.x], PyramidTile[local.y][local.x + 1u]),
                          min(PyramidTile[local.y + 1u][local.x], PyramidTile[local.y + 1u][local.x + 1u]));
        }
        GroupMemoryBarrierWithGroupSync();
        if (active)
        {
            PyramidTile[group_thread.y][group_thread.x] = reduced;
            if (position.x < destination_width && position.y < destination_height)
                CurrentHzb[destination_offset + position.y * destination_width + position.x] = reduced;
        }
    }
}
