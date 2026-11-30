#ifndef HS_HDR_POST_ABI_HLSLI
#define HS_HDR_POST_ABI_HLSLI
#define HS_HDR_POST_SPACE 17
#define HS_HDR_POST_JOIN_INNER(a,b) a##b
#define HS_HDR_POST_JOIN(a,b) HS_HDR_POST_JOIN_INNER(a,b)

// b0: native and shader names share one field order; the last argument is an
// array extent (or empty). Matrix and camera position use the same
// camera-relative basis. Motion UV is previous unjittered UV minus current.
#define HS_HDR_POST_FIELDS(X) \
 X(Matrix,inverse_jittered_view_projection,InverseJitteredViewProjection,) \
 X(Float4,camera_relative_position,CameraRelativePosition,) \
 X(Float4,camera_forward,CameraForward,) \
 X(Float4,render_size,RenderSize,) \
 X(Float4,output_size,OutputSize,) \
 X(Float4,jitter_uv,JitterUv,) \
 X(Float4,frame_parameters,FrameParameters,) /* Actual render dt seconds, history valid, shutter ratio, grade sharpening. */ \
 X(Float4,lens,Lens,) /* Per-view target distance, focal length, f-number, sensor width; metres except f-number. */ \
 X(Float4,grade_lift,GradeLift,) \
 X(Float4,grade_contrast,GradeContrast,) \
 X(Float4,grade_gain,GradeGain,) \
 X(Float4,effect_parameters,EffectParameters,) /* Max CoC radius pixels, log shaper range, reference frame dt, shutter degrees. */ \
 X(Uint4,options,Options,) /* Motion taps, transparent guides enabled, LUT edge, DoF enabled. */ \
 X(Matrix,previous_unjittered_view_projection,PreviousUnjitteredViewProjection,) /* Absolute-world VP; sky projects directions with w=0. */

// Descriptor table entries: shader name, slot, HLSL resource type, native view format.
#define HS_HDR_POST_SRVS(X) \
 X(SourceHdr,0,Texture2D<float4>,DXGI_FORMAT_R16G16B16A16_FLOAT) \
 X(OpaqueDepth,1,Texture2D<float>,DXGI_FORMAT_R32_FLOAT) \
 X(OpaqueMotion,2,Texture2D<float2>,DXGI_FORMAT_R16G16_FLOAT) \
 X(OpaqueHistory,3,Texture2D<float2>,DXGI_FORMAT_R32G32_FLOAT) \
 X(TransparentDepth,4,Texture2D<float>,DXGI_FORMAT_R32_FLOAT) \
 X(TransparentMotion,5,Texture2D<float2>,DXGI_FORMAT_R16G16_FLOAT) \
 X(TransparentHistory,6,Texture2D<float2>,DXGI_FORMAT_R32G32_FLOAT) \
 X(TransparentClassification,7,Texture2D<float4>,DXGI_FORMAT_R16G16B16A16_FLOAT) \
 X(DisplayGuide,8,Texture2D<float4>,DXGI_FORMAT_R32G32B32A32_FLOAT) /* positive view distance, motion UV xy, confidence. */ \
 X(SignedCoC,9,Texture2D<float>,DXGI_FORMAT_R32_FLOAT) \
 X(ForegroundRadius,10,Texture2D<float>,DXGI_FORMAT_R32_FLOAT) \
 X(GradeLut,11,Texture3D<float4>,DXGI_FORMAT_R16G16B16A16_FLOAT) \
 X(OpaqueNormal,12,Texture2D<float2>,DXGI_FORMAT_R16G16_SNORM) \
 X(DisplayNormal,13,Texture2D<float2>,DXGI_FORMAT_R16G16_FLOAT) \
 X(CoCTileMax,14,Texture2D<float>,DXGI_FORMAT_R32_FLOAT) /* per 8x8 output tile: max near radius, 0 if none. */
#define HS_HDR_POST_UAVS(X) \
 X(ColorOutput,0,RWTexture2D<float4>,DXGI_FORMAT_R16G16B16A16_FLOAT) \
 X(GuideOutput,1,RWTexture2D<float4>,DXGI_FORMAT_R32G32B32A32_FLOAT) \
 X(CoCOutput,2,RWTexture2D<float>,DXGI_FORMAT_R32_FLOAT) \
 X(ForegroundOutput,3,RWTexture2D<float>,DXGI_FORMAT_R32_FLOAT) \
 X(LutOutput,4,RWTexture3D<float4>,DXGI_FORMAT_R16G16B16A16_FLOAT) \
 X(NormalOutput,5,RWTexture2D<float2>,DXGI_FORMAT_R16G16_FLOAT) \
 X(CoCTileOutput,6,RWTexture2D<float>,DXGI_FORMAT_R32_FLOAT)

#ifdef HS_HDR_POST_NATIVE
#define HS_HDR_POST_TYPE_Matrix DirectX::XMFLOAT4X4
#define HS_HDR_POST_TYPE_Float4 DirectX::XMFLOAT4
#define HS_HDR_POST_TYPE_Uint4 DirectX::XMUINT4
struct alignas(16) HdrPostConstants {
#define HS_HDR_POST_FIELD(type,native,shader,extent) HS_HDR_POST_TYPE_##type native extent{};
 HS_HDR_POST_FIELDS(HS_HDR_POST_FIELD)
#undef HS_HDR_POST_FIELD
};
enum HdrPostSrvSlot : UINT {
#define HS_HDR_POST_SLOT(name,slot,...) HdrPostSrv##name = slot,
 HS_HDR_POST_SRVS(HS_HDR_POST_SLOT)
#undef HS_HDR_POST_SLOT
 HdrPostSrvCount
};
enum HdrPostUavSlot : UINT {
#define HS_HDR_POST_SLOT(name,slot,...) HdrPostUav##name = slot,
 HS_HDR_POST_UAVS(HS_HDR_POST_SLOT)
#undef HS_HDR_POST_SLOT
 HdrPostUavCount
};
inline constexpr UINT kHdrPostRegisterSpace = HS_HDR_POST_SPACE;
static_assert(sizeof(HdrPostConstants) == 320);
static_assert(offsetof(HdrPostConstants, render_size) == 96);
static_assert(offsetof(HdrPostConstants, previous_unjittered_view_projection) == 256);
#else
#define HS_HDR_POST_TYPE_Matrix row_major float4x4
#define HS_HDR_POST_TYPE_Float4 float4
#define HS_HDR_POST_TYPE_Uint4 uint4
cbuffer HdrPostCB : register(b0, HS_HDR_POST_JOIN(space,HS_HDR_POST_SPACE)) {
#define HS_HDR_POST_FIELD(type,native,shader,extent) HS_HDR_POST_TYPE_##type shader extent;
 HS_HDR_POST_FIELDS(HS_HDR_POST_FIELD)
#undef HS_HDR_POST_FIELD
};
#define HS_HDR_POST_SRV(name,slot,type,format) type name : register(t##slot, HS_HDR_POST_JOIN(space,HS_HDR_POST_SPACE));
HS_HDR_POST_SRVS(HS_HDR_POST_SRV)
#undef HS_HDR_POST_SRV
#define HS_HDR_POST_UAV(name,slot,type,format) type name : register(u##slot, HS_HDR_POST_JOIN(space,HS_HDR_POST_SPACE));
HS_HDR_POST_UAVS(HS_HDR_POST_UAV)
#undef HS_HDR_POST_UAV
SamplerState LinearClamp : register(s0, HS_HDR_POST_JOIN(space,HS_HDR_POST_SPACE));
#endif
#undef HS_HDR_POST_TYPE_Matrix
#undef HS_HDR_POST_TYPE_Float4
#undef HS_HDR_POST_TYPE_Uint4
#endif
