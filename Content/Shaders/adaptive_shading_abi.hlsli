#ifndef HS_ADAPTIVE_SHADING_ABI_HLSLI
#define HS_ADAPTIVE_SHADING_ABI_HLSLI
#define HS_AD_SPACE 33
#define HS_AD_CBV_REGISTER 0
#define HS_AD_JOIN_INNER(a,b) a##b
#define HS_AD_JOIN(a,b) HS_AD_JOIN_INNER(a,b)

// The native and shader names share one field order.
#define HS_AD_FIELDS(X) \
 X(Uint4,extent,AdExtent) /* Active width/height, compute tile8, actual native VRS tile size. */ \
 X(Float4,depth_parameters,AdDepthParameters) /* Actual P33,P34,P43,P44, reversed hardware depth. */ \
 X(Uint4,policy,AdPolicy) /* Actual material count, raster enabled, compute enabled, force full rate. */

// Per-frame guides imported from the view. The fifth argument names the
// AdaptiveShadingInputs member; the descriptor writer, layout and graph reads
// all iterate this one list.
#define HS_AD_GUIDE_SRVS(X) \
 X(Depth,0,float,AdDepth,depth,DXGI_FORMAT_R32_FLOAT) \
 X(Normal,1,float2,AdNormal,normal,DXGI_FORMAT_R16G16_SNORM) \
 X(Base,2,float4,AdBase,base,DXGI_FORMAT_R8G8B8A8_UNORM) \
 X(Material,3,float4,AdMaterial,material,DXGI_FORMAT_R8G8B8A8_UNORM) \
 X(Metadata,4,uint,AdMetadata,metadata,DXGI_FORMAT_R32_UINT) \
 X(Motion,5,float2,AdMotion,motion,DXGI_FORMAT_R16G16_FLOAT)
// Owned per-frame storage, written once when the frame slot is prepared.
#define HS_AD_DENSITY_SRV 6
#define HS_AD_POLICY_SRV 7
#define HS_AD_UAVS(X) \
 X(DensityOutput,0,uint,AdDensityOutput) \
 X(RateOutput,1,uint,AdRateOutput)
// The material policy array follows the constants in the same upload buffer.
#define HS_AD_POLICY_OFFSET 256

#ifdef HS_AD_NATIVE
#define HS_AD_TYPE_Float4 DirectX::XMFLOAT4
#define HS_AD_TYPE_Uint4 DirectX::XMUINT4
struct alignas(16) AdaptiveShadingConstants {
#define HS_AD_FIELD(type,native,shader) HS_AD_TYPE_##type native{};
 HS_AD_FIELDS(HS_AD_FIELD)
#undef HS_AD_FIELD
};
enum AdSrvSlot : UINT {
#define HS_AD_SLOT(name,slot,...) AdSrv##name = slot,
 HS_AD_GUIDE_SRVS(HS_AD_SLOT)
#undef HS_AD_SLOT
 AdSrvGuideCount,
 AdSrvDensity = HS_AD_DENSITY_SRV,
 AdSrvPolicy = HS_AD_POLICY_SRV,
 AdSrvCount
};
enum AdUavSlot : UINT {
#define HS_AD_SLOT(name,slot,...) AdUav##name = slot,
 HS_AD_UAVS(HS_AD_SLOT)
#undef HS_AD_SLOT
 AdUavCount
};
enum AdRoot : UINT { AdRootConstants, AdRootSrvs, AdRootUavs, AdRootCount };
inline constexpr UINT kAdRegisterSpace = HS_AD_SPACE, kAdConstantsRegister = HS_AD_CBV_REGISTER;
inline constexpr UINT kAdPolicyOffset = HS_AD_POLICY_OFFSET;
static_assert(AdSrvGuideCount == AdSrvDensity && AdSrvDensity + 1 == AdSrvPolicy);
static_assert(sizeof(AdaptiveShadingConstants) == 48 && sizeof(AdaptiveShadingConstants) <= kAdPolicyOffset);
#else
#define HS_AD_TYPE_Float4 float4
#define HS_AD_TYPE_Uint4 uint4
cbuffer AdaptiveShadingConstants : register(HS_AD_JOIN(b,HS_AD_CBV_REGISTER), HS_AD_JOIN(space,HS_AD_SPACE)) {
#define HS_AD_FIELD(type,native,shader) HS_AD_TYPE_##type shader;
 HS_AD_FIELDS(HS_AD_FIELD)
#undef HS_AD_FIELD
};
#define HS_AD_SRV(name,slot,type,shader,input,format) Texture2D<type> shader : register(t##slot, HS_AD_JOIN(space,HS_AD_SPACE));
HS_AD_GUIDE_SRVS(HS_AD_SRV)
#undef HS_AD_SRV
Texture2D<uint> AdDensity : register(HS_AD_JOIN(t,HS_AD_DENSITY_SRV), HS_AD_JOIN(space,HS_AD_SPACE));
StructuredBuffer<uint2> AdMaterialPolicy : register(HS_AD_JOIN(t,HS_AD_POLICY_SRV), HS_AD_JOIN(space,HS_AD_SPACE));
#define HS_AD_UAV(name,slot,type,shader) RWTexture2D<type> shader : register(u##slot, HS_AD_JOIN(space,HS_AD_SPACE));
HS_AD_UAVS(HS_AD_UAV)
#undef HS_AD_UAV
#endif
#undef HS_AD_TYPE_Float4
#undef HS_AD_TYPE_Uint4
#endif
