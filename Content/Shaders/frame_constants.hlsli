#include "frame_constants_fields.hlsli"

cbuffer FrameConstants : register(b0)
{
    HS_FRAME_CONSTANTS_VIEW
    HS_FRAME_CONSTANTS_SCENE
    HS_FRAME_CONSTANTS_MATERIAL
    float4 PreviousGrassBenders[32];
    float4 PreviousGrassState; // time, bender count, valid, reserved.
    uint4 SceneTableBounds; // Serialized dynamic scene byte length in x; reserved yzw.
    float4 GrassBenderGrid;
    uint4 GrassBenderMasks[16];
    float4 PreviousGrassBenderGrid;
    uint4 PreviousGrassBenderMasks[16];
    float4 ParticleTerrain; // Upper floor, reserved yz, bit-cast section count.
    row_major float4x4 PreviousInstanceUnjitteredViewProjection;
    float4 RippleGrid;
    uint4 RippleMasks[16];
    float4 Ripples[32]; // xz, age in seconds, strength.
    float4 ContactBody; // Player position, yaw.
    float4 ContactScale; // Player scale, height of the model origin above the feet.
    float4 ContactStep; // Travel direction scaled by speed, contact clock in seconds, time step.
    int4 ContactWindow; // Player grass cell xz, map enabled, ripple count.
};

cbuffer PassConstants : register(b1)
{
    uint PassValue;
    // bit 0: static scene; bits 1-31: reflected material parameter slot base.
    uint SceneDrawMaterial;
};
