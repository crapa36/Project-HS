#ifndef HS_FRAME_CONSTANTS_FIELDS_HLSLI
#define HS_FRAME_CONSTANTS_FIELDS_HLSLI

// Leading FrameConstants groups in declaration order. A pass that reads only a
// prefix declares cbuffer FrameConstants with the leading groups it needs;
// frame_constants.hlsli declares the full buffer from the same groups.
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
    uint4 SkinCacheOptions; /* w: static instance generation for probe capture. */ \
    row_major float4x4 InverseViewProjection; \
    row_major float4x4 CurrentUnjitteredViewProjection; \
    row_major float4x4 PreviousUnjitteredViewProjection; \
    float4 SurfaceViewOrigin; \
    float4 SurfaceJitterUv; /* xy: current jitter UV; zw: previous jitter UV. */ \
    float4 LodViewRight; \
    float4 LodViewUp; \
    float4 LodViewForward; \
    float4 LodProjection; /* x: perspective pixel scale; yzw: cascade pixels/world unit. */ \
    float4 LodOptions; \
    uint4 LodClock; /* frame, session epoch, valid view history, HS_FRAME_* flags. */

#define HS_FRAME_CONSTANTS_MATERIAL \
    uint4 MaterialParameterBases[4]; /* Same selected table used by raster and deferred. */ \
    uint4 MaterialVaryingMasks[4]; \
    uint4 MaterialSidecarOffsets[2]; \
    uint4 MaterialSidecarInfo; /* union mask, packed word count, plane count, reserved. */ \
    float4 OutputSize; /* Output extent in xy, reciprocal extent in zw. */ \
    float4 PostOptions; /* Bloom strength, reserved, grading, sharpening. */ \
    float4 MaterialQualityOptions; /* POM march/refinement, packed binary16 terrain fade range, screen refraction quality. */ \
    float4 DisplayOptions; /* Native HDR enabled, paper white nits, peak nits, encoded DevTools in PostA. */ \
    row_major float4x4 InverseUnjitteredViewProjection; \
    float4 LightingOptions; \
    uint4 CharacterMaterialParameterBases[2]; \
    uint4 CharacterMaterialVaryingMasks[2]; \
    float4 ProbeOptions; /* cosine/sine yaw, maximum prefiltered LOD, enabled. */

#endif
