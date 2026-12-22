#ifndef HS_SCENE_HLOD_ABI_HLSLI
#define HS_SCENE_HLOD_ABI_HLSLI
#define HS_HLOD_SPACE 25
#define HS_HLOD_CBV_REGISTER 0
#define HS_HLOD_VIEW_COUNT 4
#define HS_HLOD_JOIN_INNER(a,b) a##b
#define HS_HLOD_JOIN(a,b) HS_HLOD_JOIN_INNER(a,b)

#define HS_HLOD_FIELDS(X) \
 X(Uint4,counts,Counts,) \
 X(Uint4,limits,Limits,) \
 X(Uint4,identity,Identity,) \
 X(Uint4,options,Options,) \
 X(View,views,Views,[HS_HLOD_VIEW_COUNT])

#define HS_HLOD_SRVS(X) \
 X(Groups,0,StructuredBuffer<HlodGroup>) \
 X(Members,1,StructuredBuffer<HlodMember>) \
 X(Proxies,2,StructuredBuffer<HlodProxy>) \
 X(Bindings,3,StructuredBuffer<ProxyBinding>) \
 X(Buckets,4,StructuredBuffer<HlodBucket>) \
 X(PreviousGroups,5,StructuredBuffer<uint4>) \
 X(PreviousLeaves,6,StructuredBuffer<uint4>) \
 X(PreviousBindings,7,StructuredBuffer<ProxyBinding>) \
 X(StaticScene,8,ByteAddressBuffer) \
 X(GeometryRecords,9,ByteAddressBuffer) \
 X(ProxyRefs,10,StructuredBuffer<StaticDrawRef>)
#define HS_HLOD_UAVS(X) \
 X(GroupChoice,0,RWStructuredBuffer<uint4>) \
 X(LeafMasks,1,RWStructuredBuffer<uint4>) \
 X(ProxySelection,2,RWStructuredBuffer<uint4>) \
 X(IndexedCommands,3,RWByteAddressBuffer) \
 X(MeshCommands,4,RWByteAddressBuffer) \
 X(CommandCounts,5,RWByteAddressBuffer) \
 X(PageDemand,6,RWStructuredBuffer<uint>) \
 X(Status,7,RWByteAddressBuffer)

#define HS_HLOD_EXPORT_LEAVES_REGISTER 0
#define HS_HLOD_EXPORT_COUNT 2

#ifdef HS_HLOD_NATIVE
struct alignas(16) HlodConstants {
#define HS_HLOD_TYPE_Uint4 DirectX::XMUINT4
#define HS_HLOD_TYPE_View GpuHlodView
#define HS_HLOD_FIELD(type,native,shader,extent) HS_HLOD_TYPE_##type native extent{};
 HS_HLOD_FIELDS(HS_HLOD_FIELD)
#undef HS_HLOD_FIELD
#undef HS_HLOD_TYPE_Uint4
#undef HS_HLOD_TYPE_View
};
enum HlodSrvSlot : UINT {
#define HS_HLOD_SLOT(name,slot,...) HlodSrv##name = slot,
 HS_HLOD_SRVS(HS_HLOD_SLOT)
#undef HS_HLOD_SLOT
 HlodSrvCount
};
enum HlodUavSlot : UINT {
#define HS_HLOD_SLOT(name,slot,...) HlodUav##name = slot,
 HS_HLOD_UAVS(HS_HLOD_SLOT)
#undef HS_HLOD_SLOT
 HlodUavCount
};
inline constexpr UINT kHlodRegisterSpace = HS_HLOD_SPACE, kHlodConstantsRegister = HS_HLOD_CBV_REGISTER;
inline constexpr UINT kHlodExportDescriptorCount = HS_HLOD_EXPORT_COUNT;
static_assert(HS_HLOD_VIEW_COUNT == kHlodViewCount);
static_assert(sizeof(HlodConstants) == 640 && offsetof(HlodConstants, views) == 64);
#else
#define HS_HLOD_TYPE_Uint4 uint4
#define HS_HLOD_TYPE_View HlodView
#define HS_HLOD_DECLARE_CONSTANTS \
 cbuffer HlodConstants : register(HS_HLOD_JOIN(b,HS_HLOD_CBV_REGISTER), HS_HLOD_JOIN(space,HS_HLOD_SPACE)) { \
  HS_HLOD_FIELDS(HS_HLOD_CONSTANT_FIELD) \
 };
#define HS_HLOD_CONSTANT_FIELD(type,native,shader,extent) HS_HLOD_TYPE_##type shader extent;
#define HS_HLOD_SRV(name,slot,type) type name : register(t##slot, HS_HLOD_JOIN(space,HS_HLOD_SPACE));
#define HS_HLOD_UAV(name,slot,type) type name : register(u##slot, HS_HLOD_JOIN(space,HS_HLOD_SPACE));
#endif
#endif
