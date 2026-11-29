#ifndef HS_RECONSTRUCTION_GUIDES_ABI_HLSLI
#define HS_RECONSTRUCTION_GUIDES_ABI_HLSLI
#define HS_GUIDE_SPACE 13
#define HS_GUIDE_JOIN_INNER(a,b) a##b
#define HS_GUIDE_JOIN(a,b) HS_GUIDE_JOIN_INNER(a,b)

// b0: native and shader names share one field order; the last argument is the
// native initializer. Matrices use the
// row-vector HLSL convention; the previous matrix projects absolute-world rays.
#define HS_GUIDE_FIELDS(X) \
 X(Matrix,inverse_unjittered_view_projection,GuideInverseUnjitteredViewProjection,{}) \
 X(Matrix,previous_unjittered_view_projection,GuidePreviousUnjitteredViewProjection,{}) \
 X(Float4,camera_origin,GuideCameraOrigin,{}) \
 X(Float4,render_size,GuideRenderSize,{}) \
 X(Float4,output_size,GuideOutputSize,{}) \
 X(Float4,jitter_uv,GuideJitterUv,{}) \
 X(Float4,reactive_parameters,GuideReactiveParameters,{1.0f, 1.0f, 0.0f, 0.0f}) /* Coverage and color-change gain, overlay alpha present. */ \
 X(Uint4,frame_info,GuideFrameInfo,{}) /* Previous view valid, transparent guides, composition output, unjittered RPM. */

// Per-frame-slot descriptor table entries: name, slot, HLSL resource type,
// native view format (Exposure is a two-element structured buffer).
#define HS_GUIDE_SRVS(X) \
 X(Depth,0,Texture2D<float>,DXGI_FORMAT_R32_FLOAT) \
 X(NativeMotion,1,Texture2D<float2>,DXGI_FORMAT_R16G16_FLOAT) \
 X(Metadata,2,Texture2D<uint>,DXGI_FORMAT_R32_UINT) \
 X(SurfaceHistory,3,Texture2D<float2>,DXGI_FORMAT_R32G32_FLOAT) \
 X(Composite,4,Texture2D<float4>,DXGI_FORMAT_R16G16B16A16_FLOAT) \
 X(Opaque,5,Texture2D<float4>,DXGI_FORMAT_R16G16B16A16_FLOAT) \
 X(CurrentExposure,6,StructuredBuffer<float>,DXGI_FORMAT_UNKNOWN) \
 X(Revealage,7,Texture2D<float2>,DXGI_FORMAT_R16G16_FLOAT) \
 X(ScreenOverlayAlpha,8,Texture2D<float>,DXGI_FORMAT_R8_UNORM) \
 X(TransparentDepth,9,Texture2D<float>,DXGI_FORMAT_R32_FLOAT) \
 X(TransparentMotion,10,Texture2D<float2>,DXGI_FORMAT_R16G16_FLOAT) \
 X(TransparentHistory,11,Texture2D<float2>,DXGI_FORMAT_R32G32_FLOAT) \
 X(TransparentClassification,12,Texture2D<float4>,DXGI_FORMAT_R16G16B16A16_FLOAT) \
 X(TransparentMetadata,13,Texture2D<uint2>,DXGI_FORMAT_R32G32_UINT) \
 X(TransparentTransport,14,Texture2D<float2>,DXGI_FORMAT_R16G16_FLOAT)
// Shared UAV entries, written once per target generation.
#define HS_GUIDE_UAVS(X) \
 X(MotionOutput,0,RWTexture2D<float2>,DXGI_FORMAT_R16G16_FLOAT) \
 X(ResponsiveOutput,1,RWTexture2D<unorm float>,DXGI_FORMAT_R8_UNORM) \
 X(ExposureOutput,2,RWTexture2D<float>,DXGI_FORMAT_R32_FLOAT) \
 X(CompositionOutput,3,RWTexture2D<unorm float>,DXGI_FORMAT_R8_UNORM) \
 X(DepthOutput,4,RWTexture2D<float>,DXGI_FORMAT_R32_FLOAT)

#ifdef HS_GUIDE_NATIVE
#define HS_GUIDE_TYPE_Matrix DirectX::XMFLOAT4X4
#define HS_GUIDE_TYPE_Float4 DirectX::XMFLOAT4
#define HS_GUIDE_TYPE_Uint4 DirectX::XMUINT4
struct alignas(16) ReconstructionGuidesConstants {
#define HS_GUIDE_FIELD(type,native,shader,...) HS_GUIDE_TYPE_##type native __VA_ARGS__;
 HS_GUIDE_FIELDS(HS_GUIDE_FIELD)
#undef HS_GUIDE_FIELD
};
enum GuideSrvSlot : UINT {
#define HS_GUIDE_SLOT(name,slot,...) GuideSrv##name = slot,
 HS_GUIDE_SRVS(HS_GUIDE_SLOT)
#undef HS_GUIDE_SLOT
 GuideSrvCount
};
enum GuideUavSlot : UINT {
#define HS_GUIDE_SLOT(name,slot,...) GuideUav##name = slot,
 HS_GUIDE_UAVS(HS_GUIDE_SLOT)
#undef HS_GUIDE_SLOT
 GuideUavCount
};
#define HS_GUIDE_FORMAT(name,slot,type,format) inline constexpr DXGI_FORMAT kGuideFormat##name = format;
HS_GUIDE_SRVS(HS_GUIDE_FORMAT)
#undef HS_GUIDE_FORMAT
#define HS_GUIDE_FORMAT(name,slot,type,format) inline constexpr DXGI_FORMAT kGuideFormat##name = format;
HS_GUIDE_UAVS(HS_GUIDE_FORMAT)
#undef HS_GUIDE_FORMAT
inline constexpr UINT kGuideRegisterSpace = HS_GUIDE_SPACE;
static_assert(sizeof(ReconstructionGuidesConstants) == 224);
static_assert(offsetof(ReconstructionGuidesConstants, camera_origin) == 128);
#else
#define HS_GUIDE_TYPE_Matrix row_major float4x4
#define HS_GUIDE_TYPE_Float4 float4
#define HS_GUIDE_TYPE_Uint4 uint4
cbuffer ReconstructionGuidesConstants : register(b0, HS_GUIDE_JOIN(space,HS_GUIDE_SPACE)) {
#define HS_GUIDE_FIELD(type,native,shader,...) HS_GUIDE_TYPE_##type shader;
 HS_GUIDE_FIELDS(HS_GUIDE_FIELD)
#undef HS_GUIDE_FIELD
};
#define HS_GUIDE_SRV(name,slot,type,format) type Guide##name : register(t##slot, HS_GUIDE_JOIN(space,HS_GUIDE_SPACE));
HS_GUIDE_SRVS(HS_GUIDE_SRV)
#undef HS_GUIDE_SRV
#define HS_GUIDE_UAV(name,slot,type,format) type Guide##name : register(u##slot, HS_GUIDE_JOIN(space,HS_GUIDE_SPACE));
HS_GUIDE_UAVS(HS_GUIDE_UAV)
#undef HS_GUIDE_UAV
#endif
#undef HS_GUIDE_TYPE_Matrix
#undef HS_GUIDE_TYPE_Float4
#undef HS_GUIDE_TYPE_Uint4
#endif
