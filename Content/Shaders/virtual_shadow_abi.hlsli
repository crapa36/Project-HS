#ifndef HS_VIRTUAL_SHADOW_ABI_HLSLI
#define HS_VIRTUAL_SHADOW_ABI_HLSLI
#define HS_VSM_SPACE 21
#define HS_VSM_JOIN_INNER(a,b) a##b
#define HS_VSM_JOIN(a,b) HS_VSM_JOIN_INNER(a,b)

#define HS_VSM_LEVELS 6
#define HS_VSM_LEVEL_VIEWPORT 8192
#define HS_SHADOW_SLOPE_BIAS 1.5f

#define HS_VSM_PAGE_REQUESTED 1u
#define HS_VSM_PAGE_STATIC_REDRAW 2u
#define HS_VSM_PAGE_DYNAMIC_REDRAW 4u
#define HS_VSM_PAGE_OVERFLOW 8u
#define HS_VSM_PAGE_DYNAMIC_DRAWS 16u

#define HS_VSM_CASTER_PRESENT 1u
#define HS_VSM_CASTER_PREVIOUS_PRESENT 2u
#define HS_VSM_CASTER_STATIC 4u
#define HS_VSM_CASTER_WIND 8u
#define HS_VSM_CASTER_GRASS 16u
#define HS_VSM_CASTER_FINEST_LEVEL_ONLY 32u

#define HS_VSM_RESIDENT_RECONNECT 0u
#define HS_VSM_RESIDENT_ALLOCATE 1u
#define HS_VSM_CULL_COUNT 0u
#define HS_VSM_CULL_EMIT 1u

#define HS_VSM_FIELDS(X) \
 X(Matrix,inverse_view_projection,InverseViewProjection,Zero) \
 X(Float4,light_right,LightRight,Zero) \
 X(Float4,light_up,LightUp,Zero) \
 X(Float4,light_forward,LightForward,Zero) \
 X(Float4,bank,Bank,Zero) /* Width, height, columns, 132. */ \
 X(Float4,depth,Depth,Zero) /* Stable light-space minimum Z, inverse span, receiver bias, span. */ \
 X(Float4,view_origin,ViewOrigin,Zero) \
 X(Float4xL,clipmaps,Clipmaps,Zero) \
 X(Int4xL,windows,Windows,Zero) \
 X(Uint4,counts,Counts,Zero) /* Casters, receivers, virtual entries, physical pages. */ \
 X(Uint4,limits,Limits,Zero) \
 X(Uint4,identity,Identity,Zero) /* Light stable ID lo/hi, generation, depth epoch. */ \
 X(Uint4,frame,Frame,Zero) /* Rendered frame ID lo/hi, request words, active draw-group segment count. */ \
 X(Uint4,options,Options,Zero) /* Reset cache, enabled, total fixed command capacity, filter samples. */ \
 X(Float4,selection,Selection,Zero) \
 X(Float4,sway,Sway,Zero)

#define HS_VSM_COMPUTE_SRVS(X) \
 X(ReceiverDepth,0,Texture2D<float>) \
 X(Casters,1,StructuredBuffer<Caster>) \
 X(Receivers,2,StructuredBuffer<Receiver>) \
 X(ClearPageTable,3,StructuredBuffer<PageEntry>) \
 X(CachedStaticDepth,4,Texture2D<float>)
#define HS_VSM_COMPUTE_ROOT_SRVS(X) \
 X(CommandSegments,6,ByteAddressBuffer) /* Per-frame {first, capacity, index count, first index, base vertex, meshlet count, frontend, reserved}; each 32-byte segment repeats its group's immutable draw template. */
#define HS_VSM_COMPUTE_UAVS(X) \
 X(PageTable,0,RWStructuredBuffer<PageEntry>) \
 X(Residents,1,RWStructuredBuffer<ResidentPage>) \
 X(Requests,2,RWByteAddressBuffer) \
 X(DrawRecords,3,RWStructuredBuffer<DrawRecord>) \
 X(IndexedCommands,4,RWByteAddressBuffer) \
 X(MeshCommands,5,RWByteAddressBuffer) \
 X(CommandCounts,6,RWByteAddressBuffer) \
 X(ClearCommands,7,RWByteAddressBuffer) \
 X(PageDrawCounts,8,RWByteAddressBuffer) \
 X(DynamicBank,9,RWTexture2D<uint>)
#define HS_VSM_CLEAR_CBV_REGISTER 1

#define HS_VSM_GRAPHICS_SRVS(X) \
 X(Metadata,0,ByteAddressBuffer,HsShadowMetadata) \
 X(PageTable,1,StructuredBuffer<HsShadowPageEntry>,HsShadowPageTable) \
 X(StaticBank,2,Texture2D<float>,HsShadowStaticBank) \
 X(DynamicBank,3,Texture2D<float>,HsShadowDynamicBank) \
 X(DrawRecords,4,StructuredBuffer<HsShadowDrawRecord>,HsShadowDrawRecords)

// Byte offsets of VirtualShadowConstants fields for raw ByteAddress reads of the
// metadata copy. Native static_asserts below bind every one to offsetof.
#define HS_VSM_OFFSET_LightRight 64u
#define HS_VSM_OFFSET_LightUp 80u
#define HS_VSM_OFFSET_LightForward 96u
#define HS_VSM_OFFSET_Bank 112u
#define HS_VSM_OFFSET_Depth 128u
#define HS_VSM_OFFSET_Clipmaps 160u
#define HS_VSM_OFFSET_Windows 256u
#define HS_VSM_OFFSET_Counts 352u
#define HS_VSM_OFFSET_Identity 384u
#define HS_VSM_OFFSET_Options 416u
#define HS_VSM_OFFSET_Selection 432u
#define HS_VSM_OFFSET_Sway 448u
#ifdef HS_VSM_NATIVE
#define HS_VSM_TYPE_Matrix DirectX::XMFLOAT4X4
#define HS_VSM_TYPE_Float4 DirectX::XMFLOAT4
#define HS_VSM_TYPE_Int4 DirectX::XMINT4
#define HS_VSM_TYPE_Uint4 DirectX::XMUINT4
#define HS_VSM_TYPE_Float4xL std::array<DirectX::XMFLOAT4,HS_VSM_LEVELS>
#define HS_VSM_TYPE_Int4xL std::array<DirectX::XMINT4,HS_VSM_LEVELS>
#define HS_VSM_INIT_Zero {}
struct alignas(16) VirtualShadowConstants
{
#define HS_VSM_FIELD(type,native,shader,init) HS_VSM_TYPE_##type native HS_VSM_INIT_##init;
 HS_VSM_FIELDS(HS_VSM_FIELD)
#undef HS_VSM_FIELD
};
#undef HS_VSM_INIT_Zero
enum VirtualShadowComputeSrvSlot : UINT {
#define HS_VSM_SLOT(name,slot,...) VirtualShadowComputeSrv##name = slot,
 HS_VSM_COMPUTE_SRVS(HS_VSM_SLOT)
#undef HS_VSM_SLOT
 VirtualShadowComputeSrvCount
};
enum VirtualShadowComputeRootSrvRegister : UINT {
#define HS_VSM_SLOT(name,slot,...) VirtualShadowRootSrv##name = slot,
 HS_VSM_COMPUTE_ROOT_SRVS(HS_VSM_SLOT)
#undef HS_VSM_SLOT
};
enum VirtualShadowComputeUavSlot : UINT {
#define HS_VSM_SLOT(name,slot,...) VirtualShadowComputeUav##name = slot,
 HS_VSM_COMPUTE_UAVS(HS_VSM_SLOT)
#undef HS_VSM_SLOT
 VirtualShadowComputeUavCount
};
enum VirtualShadowGraphicsSrvSlot : UINT {
#define HS_VSM_SLOT(name,slot,...) VirtualShadowGraphicsSrv##name = slot,
 HS_VSM_GRAPHICS_SRVS(HS_VSM_SLOT)
#undef HS_VSM_SLOT
 VirtualShadowGraphicsSrvCount
};
inline constexpr UINT kVirtualShadowRegisterSpace = HS_VSM_SPACE;
inline constexpr UINT kVirtualShadowClearCbvRegister = HS_VSM_CLEAR_CBV_REGISTER;
static_assert(sizeof(VirtualShadowConstants)==464);
static_assert(offsetof(VirtualShadowConstants,light_right)==HS_VSM_OFFSET_LightRight);
static_assert(offsetof(VirtualShadowConstants,light_up)==HS_VSM_OFFSET_LightUp);
static_assert(offsetof(VirtualShadowConstants,light_forward)==HS_VSM_OFFSET_LightForward);
static_assert(offsetof(VirtualShadowConstants,bank)==HS_VSM_OFFSET_Bank);
static_assert(offsetof(VirtualShadowConstants,depth)==HS_VSM_OFFSET_Depth);
static_assert(offsetof(VirtualShadowConstants,clipmaps)==HS_VSM_OFFSET_Clipmaps);
static_assert(offsetof(VirtualShadowConstants,windows)==HS_VSM_OFFSET_Windows);
static_assert(offsetof(VirtualShadowConstants,counts)==HS_VSM_OFFSET_Counts);
static_assert(offsetof(VirtualShadowConstants,identity)==HS_VSM_OFFSET_Identity);
static_assert(offsetof(VirtualShadowConstants,options)==HS_VSM_OFFSET_Options);
static_assert(offsetof(VirtualShadowConstants,selection)==HS_VSM_OFFSET_Selection);
static_assert(offsetof(VirtualShadowConstants,sway)==HS_VSM_OFFSET_Sway);
#undef HS_VSM_TYPE_Matrix
#undef HS_VSM_TYPE_Float4
#undef HS_VSM_TYPE_Int4
#undef HS_VSM_TYPE_Uint4
#undef HS_VSM_TYPE_Float4xL
#undef HS_VSM_TYPE_Int4xL
#else
uint HsVirtualShadowLevel(float center_distance, float inverse_finest_radius, out float coarser_weight)
{
    const float ring = center_distance * inverse_finest_radius;
    const uint level = uint(min(ceil(log2(max(ring, 1.0))), float(HS_VSM_LEVELS - 1)));
    coarser_weight = level + 1u < HS_VSM_LEVELS ? smoothstep(0.75, 1.0, ring * exp2(-float(level))) : 0.0;
    return level;
}
#define HS_VSM_REGISTER(kind,slot) register(HS_VSM_JOIN(kind,slot), HS_VSM_JOIN(space,HS_VSM_SPACE))
#ifdef HS_VSM_COMPUTE
#define HS_VSM_TYPE_Matrix row_major float4x4
#define HS_VSM_TYPE_Float4 float4
#define HS_VSM_TYPE_Int4 int4
#define HS_VSM_TYPE_Uint4 uint4
#define HS_VSM_TYPE_Float4xL float4
#define HS_VSM_TYPE_Int4xL int4
#define HS_VSM_EXTENT_Matrix
#define HS_VSM_EXTENT_Float4
#define HS_VSM_EXTENT_Int4
#define HS_VSM_EXTENT_Uint4
#define HS_VSM_EXTENT_Float4xL [HS_VSM_LEVELS]
#define HS_VSM_EXTENT_Int4xL [HS_VSM_LEVELS]
cbuffer VirtualShadowConstants : HS_VSM_REGISTER(b,0)
{
#define HS_VSM_FIELD(type,native,shader,init) HS_VSM_TYPE_##type shader HS_VSM_EXTENT_##type;
 HS_VSM_FIELDS(HS_VSM_FIELD)
#undef HS_VSM_FIELD
};
cbuffer ClearConstants : HS_VSM_REGISTER(b,HS_VSM_CLEAR_CBV_REGISTER) { uint ClearEntry; };
cbuffer PhaseConstants : HS_VSM_REGISTER(b,HS_VSM_CLEAR_CBV_REGISTER) { uint Phase; };
// Resource element structs are declared by the consumer before the binding macro.
#define HS_VSM_DECLARE_COMPUTE_BINDINGS \
 HS_VSM_COMPUTE_SRVS(HS_VSM_SRV) HS_VSM_COMPUTE_ROOT_SRVS(HS_VSM_SRV) HS_VSM_COMPUTE_UAVS(HS_VSM_UAV)
#define HS_VSM_SRV(name,slot,type) type name : HS_VSM_REGISTER(t,slot);
#define HS_VSM_UAV(name,slot,type) type name : HS_VSM_REGISTER(u,slot);
#else
#define HS_VSM_GRAPHICS_SRV(name,slot,type,shader) type shader : HS_VSM_REGISTER(t,slot);
#define HS_VSM_DECLARE_GRAPHICS_BINDINGS HS_VSM_GRAPHICS_SRVS(HS_VSM_GRAPHICS_SRV) \
 RWTexture2D<uint> HsShadowDynamicBankUav : HS_VSM_REGISTER(u,0);
#endif
#endif
#endif
