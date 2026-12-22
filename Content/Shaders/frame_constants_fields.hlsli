#ifndef HS_FRAME_CONSTANTS_FIELDS_HLSLI
#define HS_FRAME_CONSTANTS_FIELDS_HLSLI

#define HS_FRAME_CONSTANTS_VIEW \
    float4x4 ViewProjection; \
    float4x4 PreviousViewProjection; \
    float4 TemporalOptions; \
    float4 CameraTime; \
    float4 LightDirectionIntensity; \
    float4 LightColor; \
    float4 ScreenSize;

#define HS_FRAME_CONSTANTS_SCENE \
    float4 CameraForwardSoftness; \
    float4x4 ShadowViewProjection[3]; \
    float4 ShadowAtlasScaleOffset[3]; \
    float4 ShadowAtlasTexelSize; \
    uint4 MonsterAssetMeta[6]; \
    uint4 MonsterClipMeta[6][5]; \
    float4 RenderOptions; \
    uint4 ParticleOptions; \
    float4 GrassBenders[32]; \
    uint4 GrassBenderCount; \
    uint4 AuthoredParticleClock; \
    uint4 VfxDecalCount; \
    uint4 SkinCacheOptions; \
    row_major float4x4 InverseViewProjection; \
    row_major float4x4 CurrentUnjitteredViewProjection; \
    row_major float4x4 PreviousUnjitteredViewProjection; \
    float4 SurfaceViewOrigin; \
    float4 SurfaceJitterUv; \
    float4 LodViewRight; \
    float4 LodViewUp; \
    float4 LodViewForward; \
    float4 LodProjection; \
    float4 LodOptions; \
    uint4 LodClock;

#define HS_FRAME_CONSTANTS_MATERIAL \
    uint4 MaterialParameterBases[4]; \
    uint4 MaterialVaryingMasks[4]; \
    uint4 MaterialSidecarOffsets[2]; \
    uint4 MaterialSidecarInfo; \
    float4 OutputSize; \
    float4 PostOptions; \
    float4 MaterialQualityOptions; \
    float4 DisplayOptions; \
    row_major float4x4 InverseUnjitteredViewProjection; \
    float4 LightingOptions; \
    uint4 CharacterMaterialParameterBases[2]; \
    uint4 CharacterMaterialVaryingMasks[2]; \
    float4 ProbeOptions;

#endif
