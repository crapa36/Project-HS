#ifndef HS_SUBSURFACE_ABI_HLSLI
#define HS_SUBSURFACE_ABI_HLSLI
#define HS_SSS_SPACE 13
#define HS_SSS_CBV_REGISTER 0
#define HS_SSS_JOIN_INNER(a,b) a##b
#define HS_SSS_JOIN(a,b) HS_SSS_JOIN_INNER(a,b)

// The native and shader names share one field order. The last argument is an
// array extent (or empty). Camera-relative reconstruction uses the row-vector
// HLSL convention; bases select the surface producer's immutable material table.
#define HS_SSS_FIELDS(X) \
 X(Matrix,inverse_view_projection,SssInverseViewProjection,) \
 X(Float4,render_size,SssRenderSize,) \
 X(Uint4,material_parameter_bases,SssMaterialParameterBases,[4]) \
 X(Uint4,character_material_parameter_bases,SssCharacterMaterialParameterBases,[2]) \
 X(Uint4,quality_options,SssQualityOptions,) /* x: maximum half-kernel samples. */

// Binding entries also specify the native resource and view format. These
// expressions are used only by the native descriptor writer.
#define HS_SSS_SRVS(X) \
 X(Depth,0,float,SssDepth,inputs.depth.resource,DXGI_FORMAT_R32_FLOAT) \
 X(Normal,1,float2,SssNormal,inputs.normal.resource,DXGI_FORMAT_R16G16_SNORM) \
 X(Metadata,2,uint,SssMetadata,inputs.metadata.resource,DXGI_FORMAT_R32_UINT) \
 X(OriginalDiffuse,3,float4,SssOriginalDiffuse,inputs.diffuse.resource,DXGI_FORMAT_R16G16B16A16_FLOAT) \
 X(Hdr,4,float4,SssHdr,inputs.hdr.resource,DXGI_FORMAT_R16G16B16A16_FLOAT) \
 X(Horizontal,5,float4,SssHorizontal,storage->horizontal.resource.Get(),DXGI_FORMAT_R16G16B16A16_FLOAT)
#define HS_SSS_UAVS(X) \
 X(HorizontalOutput,0,float4,SssHorizontalOutput,storage->horizontal.resource.Get(),DXGI_FORMAT_R16G16B16A16_FLOAT) \
 X(CorrectedOutput,1,float4,SssCorrectedOutput,storage->corrected.resource.Get(),DXGI_FORMAT_R16G16B16A16_FLOAT)

// Graph versions correspond to the resource selected by each binding role.
// MaterialParameters is the root SRV declared by material_parameters.hlsli.
#define HS_SSS_GRAPH_Depth inputs.depth.version
#define HS_SSS_GRAPH_Normal inputs.normal.version
#define HS_SSS_GRAPH_Metadata inputs.metadata.version
#define HS_SSS_GRAPH_MaterialParameters inputs.material_parameters.version
#define HS_SSS_GRAPH_OriginalDiffuse inputs.diffuse.version
#define HS_SSS_GRAPH_Hdr inputs.hdr.version
#define HS_SSS_GRAPH_Horizontal horizontal
#define HS_SSS_GRAPH_HorizontalOutput horizontal
#define HS_SSS_GRAPH_CorrectedOutput corrected
// Imported guide versions retained by the layout, in layout order.
#define HS_SSS_LAYOUT_GUIDES(R) R(Depth) R(Normal) R(Metadata) R(MaterialParameters) R(OriginalDiffuse) R(Hdr)
#define HS_SSS_GUIDES(R) R(Depth) R(Normal) R(Metadata) R(MaterialParameters) R(OriginalDiffuse)
#define HS_SSS_HORIZONTAL_WRITES(W) W(HorizontalOutput)
#define HS_SSS_VERTICAL_READS(R) R(Horizontal) R(Hdr)
#define HS_SSS_VERTICAL_WRITES(W) W(CorrectedOutput)

#ifdef HS_SSS_NATIVE
#define HS_SSS_TYPE_Matrix DirectX::XMFLOAT4X4
#define HS_SSS_TYPE_Float4 DirectX::XMFLOAT4
#define HS_SSS_TYPE_Uint4 DirectX::XMUINT4
struct alignas(16) SubsurfaceConstants {
#define HS_SSS_FIELD(type,native,shader,extent) HS_SSS_TYPE_##type native extent{};
 HS_SSS_FIELDS(HS_SSS_FIELD)
#undef HS_SSS_FIELD
};
enum SssSrvSlot : UINT {
#define HS_SSS_SLOT(name,slot,...) SssSrv##name = slot,
 HS_SSS_SRVS(HS_SSS_SLOT)
#undef HS_SSS_SLOT
 SssSrvCount
};
enum SssUavSlot : UINT {
#define HS_SSS_SLOT(name,slot,...) SssUav##name = slot,
 HS_SSS_UAVS(HS_SSS_SLOT)
#undef HS_SSS_SLOT
 SssUavCount
};
enum SssRoot : UINT { SssRootConstants, SssRootSrvs, SssRootUavs, SssRootMaterialParameters, SssRootCount };
inline constexpr UINT kSssRegisterSpace = HS_SSS_SPACE, kSssConstantsRegister = HS_SSS_CBV_REGISTER;
static_assert(sizeof(SubsurfaceConstants) == 192);
static_assert(offsetof(SubsurfaceConstants, material_parameter_bases) == 80);
static_assert(offsetof(SubsurfaceConstants, character_material_parameter_bases) == 144);
static_assert(offsetof(SubsurfaceConstants, quality_options) == 176);
#else
#define HS_SSS_TYPE_Matrix row_major float4x4
#define HS_SSS_TYPE_Float4 float4
#define HS_SSS_TYPE_Uint4 uint4
cbuffer SubsurfaceConstants : register(HS_SSS_JOIN(b,HS_SSS_CBV_REGISTER), HS_SSS_JOIN(space,HS_SSS_SPACE)) {
#define HS_SSS_FIELD(type,native,shader,extent) HS_SSS_TYPE_##type shader extent;
 HS_SSS_FIELDS(HS_SSS_FIELD)
#undef HS_SSS_FIELD
};
#define HS_SSS_SRV(name,slot,type,shader,resource,format) Texture2D<type> shader : register(t##slot, HS_SSS_JOIN(space,HS_SSS_SPACE));
HS_SSS_SRVS(HS_SSS_SRV)
#undef HS_SSS_SRV
#define HS_SSS_UAV(name,slot,type,shader,resource,format) RWTexture2D<type> shader : register(u##slot, HS_SSS_JOIN(space,HS_SSS_SPACE));
HS_SSS_UAVS(HS_SSS_UAV)
#undef HS_SSS_UAV
#endif
#undef HS_SSS_TYPE_Matrix
#undef HS_SSS_TYPE_Float4
#undef HS_SSS_TYPE_Uint4
#endif
