#ifndef HS_SHADOW_FILTER_HLSLI
#define HS_SHADOW_FILTER_HLSLI
SamplerState LinearClamp : register(s0);
static const int2 HsShadowFilterOffsets[16] = {
    int2(-1,-1), int2(1,1), int2(-1,1), int2(1,-1),
    int2(0,-1), int2(0,1), int2(-1,0), int2(1,0),
    int2(-2,-1), int2(2,1), int2(-1,2), int2(1,-2),
    int2(-2,1), int2(2,-1), int2(1,2), int2(-1,-2)};
struct HsShadowGather
{
    int2 upper_left;
    uint lanes;
    uint lanes_for_12;
};
static const uint HsShadowGatherCount8Or12 = 4u;
static const uint HsShadowGatherCount16 = 6u;
static const HsShadowGather HsShadowGathers[HsShadowGatherCount8Or12 + HsShadowGatherCount16] = {
    {int2(-2,-1),6u,14u}, {int2(1,0),9u,11u}, {int2(-1,1),12u,13u}, {int2(0,-2),3u,7u},
    {int2(-2,-2),7u,0u}, {int2(0,0),7u,0u}, {int2(-2,1),14u,0u},
    {int2(1,-2),11u,0u}, {int2(-1,-1),5u,0u}, {int2(1,1),5u,0u}};
#endif
