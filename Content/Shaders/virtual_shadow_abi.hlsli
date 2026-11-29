#ifndef HS_VIRTUAL_SHADOW_ABI_HLSLI
#define HS_VIRTUAL_SHADOW_ABI_HLSLI
#define HS_VSM_SPACE 21
#define HS_VSM_JOIN_INNER(a,b) a##b
#define HS_VSM_JOIN(a,b) HS_VSM_JOIN_INNER(a,b)

// Compute b0/space21 and graphics raw t0/space21 share this payload. Preserve
// the original 368-byte VSM prefix; fixed-root metadata is append-only within
// the 512-byte slot. Inverse VP is camera-relative, row-major (same as
// FrameConstants); view_origin is added after reconstruction. Absolute
// light-space XY keys never follow jitter. Fields: type, native, shader, init.
#define HS_VSM_FIELDS(X) \
 X(Matrix,inverse_view_projection,InverseViewProjection,Zero) \
 X(Float4,light_right,LightRight,Zero) \
 X(Float4,light_up,LightUp,Zero) \
 X(Float4,light_forward,LightForward,Zero) \
 X(Float4,bank,Bank,Zero) /* Width, height, columns, 132. */ \
 X(Float4,depth,Depth,Zero) /* Stable light-space minimum Z, inverse span, receiver bias, span. */ \
 X(Float4,view_origin,ViewOrigin,Zero) \
 X(Float4x3,clipmaps,Clipmaps,Zero) /* Page world side, world texel, extent, reserved. */ \
 X(Int4x3,windows,Windows,Zero) /* Absolute minimum page XY, side, table base. */ \
 X(Uint4,counts,Counts,Zero) /* Casters, receivers, virtual entries, physical pages. */ \
 X(Uint4,limits,Limits,Zero) /* First changed caster, root-covered fog frustum (UINT32_MAX if absent), active width/height. */ \
 X(Uint4,identity,Identity,Zero) /* Light stable ID lo/hi, generation, depth epoch. */ \
 X(Uint4,frame,Frame,Zero) /* Rendered frame ID lo/hi, request words, active draw-group segment count. */ \
 X(Uint4,options,Options,Zero) /* Reset cache, enabled, total fixed command capacity, filter samples. */ \
 X(Float4,baked_depth,BakedDepth,UnitW) /* Fixed archive Z min/max, enabled, actual CSM available. */ \
 X(Int4,baked_directory,BakedDirectory,Zero) /* Coarse absolute minimum XY and page dimensions. */ \
 X(Float4,root_bounds,RootBounds,Zero) /* Fixed light-space XY min/max of the flattened root. */ \
 X(Float4,root_extent,RootExtent,Zero) /* Root texel width/height, world texel, filter guard. */ \
 X(Float4,root_depth,RootDepth,Zero) /* Fixed root Z minimum, inverse span, span, reserved. */ \
 X(Uint4,root_options,RootOptions,Zero) /* Root resource present, ready, compatible, current-root counter base (zero disables). */

// Compute descriptor tables: name, slot, HLSL resource type. BakedPages and
// CommandSegments are root SRVs; ClearEntry is one root constant at b1.
#define HS_VSM_COMPUTE_SRVS(X) \
 X(ReceiverDepth,0,Texture2D<float>) \
 X(Casters,1,StructuredBuffer<Caster>) \
 X(Receivers,2,StructuredBuffer<Receiver>) \
 X(ClearPageTable,3,StructuredBuffer<PageEntry>) \
 X(CachedStaticDepth,4,Texture2D<float>)
#define HS_VSM_COMPUTE_ROOT_SRVS(X) \
 X(BakedPages,5,ByteAddressBuffer) \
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
 X(PageDrawCounts,8,RWByteAddressBuffer)
#define HS_VSM_CLEAR_CBV_REGISTER 1

// Graphics table32 suffix, t0..t6/space21. No graphics root parameter/CBV;
// virtual draw signatures set only PassValue (root6 DWORD0).
#define HS_VSM_GRAPHICS_SRVS(X) \
 X(Metadata,0,ByteAddressBuffer,HsShadowMetadata) \
 X(PageTable,1,StructuredBuffer<HsShadowPageEntry>,HsShadowPageTable) \
 X(StaticBank,2,Texture2D<float>,HsShadowStaticBank) \
 X(DynamicBank,3,Texture2D<float>,HsShadowDynamicBank) \
 X(DrawRecords,4,StructuredBuffer<HsShadowDrawRecord>,HsShadowDrawRecords) \
 X(RootStatic,5,Texture2D<float>,HsShadowRootStatic) \
 X(RootDynamic,6,Texture2D<float>,HsShadowRootDynamic)

// Byte offsets of VirtualShadowConstants fields for raw ByteAddress reads of the
// metadata copy. Native static_asserts below bind every one to offsetof.
#define HS_VSM_OFFSET_LightRight 64u
#define HS_VSM_OFFSET_LightUp 80u
#define HS_VSM_OFFSET_LightForward 96u
#define HS_VSM_OFFSET_Bank 112u
#define HS_VSM_OFFSET_Depth 128u
#define HS_VSM_OFFSET_Clipmaps 160u
#define HS_VSM_OFFSET_Windows 208u
#define HS_VSM_OFFSET_Counts 256u
#define HS_VSM_OFFSET_Identity 288u
#define HS_VSM_OFFSET_Options 320u
#define HS_VSM_OFFSET_BakedDepth 336u
#define HS_VSM_OFFSET_BakedDirectory 352u
#define HS_VSM_OFFSET_RootBounds 368u
#define HS_VSM_OFFSET_RootExtent 384u
#define HS_VSM_OFFSET_RootDepth 400u
#define HS_VSM_OFFSET_RootOptions 416u
#ifdef HS_VSM_NATIVE
#define HS_VSM_TYPE_Matrix DirectX::XMFLOAT4X4
#define HS_VSM_TYPE_Float4 DirectX::XMFLOAT4
#define HS_VSM_TYPE_Int4 DirectX::XMINT4
#define HS_VSM_TYPE_Uint4 DirectX::XMUINT4
#define HS_VSM_TYPE_Float4x3 std::array<DirectX::XMFLOAT4,3>
#define HS_VSM_TYPE_Int4x3 std::array<DirectX::XMINT4,3>
#define HS_VSM_INIT_Zero {}
#define HS_VSM_INIT_UnitW {0,0,0,1}
struct alignas(16) VirtualShadowConstants
{
#define HS_VSM_FIELD(type,native,shader,init) HS_VSM_TYPE_##type native HS_VSM_INIT_##init;
 HS_VSM_FIELDS(HS_VSM_FIELD)
#undef HS_VSM_FIELD
};
#undef HS_VSM_INIT_Zero
#undef HS_VSM_INIT_UnitW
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
static_assert(sizeof(VirtualShadowConstants)==432);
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
static_assert(offsetof(VirtualShadowConstants,baked_depth)==HS_VSM_OFFSET_BakedDepth);
static_assert(offsetof(VirtualShadowConstants,baked_directory)==HS_VSM_OFFSET_BakedDirectory);
static_assert(offsetof(VirtualShadowConstants,root_bounds)==HS_VSM_OFFSET_RootBounds);
static_assert(offsetof(VirtualShadowConstants,root_extent)==HS_VSM_OFFSET_RootExtent);
static_assert(offsetof(VirtualShadowConstants,root_depth)==HS_VSM_OFFSET_RootDepth);
static_assert(offsetof(VirtualShadowConstants,root_options)==HS_VSM_OFFSET_RootOptions);
#undef HS_VSM_TYPE_Matrix
#undef HS_VSM_TYPE_Float4
#undef HS_VSM_TYPE_Int4
#undef HS_VSM_TYPE_Uint4
#undef HS_VSM_TYPE_Float4x3
#undef HS_VSM_TYPE_Int4x3
#else
#define HS_VSM_REGISTER(kind,slot) register(HS_VSM_JOIN(kind,slot), HS_VSM_JOIN(space,HS_VSM_SPACE))
#ifdef HS_VSM_COMPUTE
#define HS_VSM_TYPE_Matrix row_major float4x4
#define HS_VSM_TYPE_Float4 float4
#define HS_VSM_TYPE_Int4 int4
#define HS_VSM_TYPE_Uint4 uint4
#define HS_VSM_TYPE_Float4x3 float4
#define HS_VSM_TYPE_Int4x3 int4
#define HS_VSM_EXTENT_Matrix
#define HS_VSM_EXTENT_Float4
#define HS_VSM_EXTENT_Int4
#define HS_VSM_EXTENT_Uint4
#define HS_VSM_EXTENT_Float4x3 [3]
#define HS_VSM_EXTENT_Int4x3 [3]
cbuffer VirtualShadowConstants : HS_VSM_REGISTER(b,0)
{
#define HS_VSM_FIELD(type,native,shader,init) HS_VSM_TYPE_##type shader HS_VSM_EXTENT_##type;
 HS_VSM_FIELDS(HS_VSM_FIELD)
#undef HS_VSM_FIELD
};
cbuffer ClearConstants : HS_VSM_REGISTER(b,HS_VSM_CLEAR_CBV_REGISTER) { uint ClearEntry; };
// Resource element structs are declared by the consumer before the binding macro.
#define HS_VSM_DECLARE_COMPUTE_BINDINGS \
 HS_VSM_COMPUTE_SRVS(HS_VSM_SRV) HS_VSM_COMPUTE_ROOT_SRVS(HS_VSM_SRV) HS_VSM_COMPUTE_UAVS(HS_VSM_UAV)
#define HS_VSM_SRV(name,slot,type) type name : HS_VSM_REGISTER(t,slot);
#define HS_VSM_UAV(name,slot,type) type name : HS_VSM_REGISTER(u,slot);
#else
#define HS_VSM_GRAPHICS_SRV(name,slot,type,shader) type shader : HS_VSM_REGISTER(t,slot);
#define HS_VSM_DECLARE_GRAPHICS_BINDINGS HS_VSM_GRAPHICS_SRVS(HS_VSM_GRAPHICS_SRV)
#endif
#endif
#endif
