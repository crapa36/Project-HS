#include "frame_constants_fields.hlsli"

cbuffer FrameConstants : register(b0)
{
    HS_FRAME_CONSTANTS_VIEW
    HS_FRAME_CONSTANTS_SCENE
    HS_FRAME_CONSTANTS_MATERIAL
    float4 PreviousGrassBenders[32];
    float4 PreviousGrassState;
    uint4 SceneTableBounds;
    float4 GrassBenderGrid;
    uint4 GrassBenderMasks[16];
    float4 PreviousGrassBenderGrid;
    uint4 PreviousGrassBenderMasks[16];
    float4 ParticleTerrain;
    row_major float4x4 PreviousInstanceUnjitteredViewProjection;
    float4 RippleGrid;
    uint4 RippleMasks[16];
    float4 Ripples[32];
    float4 ContactBody;
    float4 ContactScale;
    float4 ContactStep;
    int4 ContactWindow;
};

cbuffer PassConstants : register(b1)
{
    uint PassValue;
    uint SceneDrawMaterial;
};
