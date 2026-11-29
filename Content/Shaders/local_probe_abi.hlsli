#ifndef HS_LOCAL_PROBE_ABI_HLSLI
#define HS_LOCAL_PROBE_ABI_HLSLI
#define HS_LOCAL_PROBE_SPACE 23
#define HS_LOCAL_PROBE_JOIN_INNER(a,b) a##b
#define HS_LOCAL_PROBE_JOIN(a,b) HS_LOCAL_PROBE_JOIN_INNER(a,b)

// Consumer SRVs exported by the local-probe system and copied into the shared
// native descriptor table's space23 range (and the bake table's first slots).
// X(name,slot,shader type,shader name)
#define HS_LOCAL_PROBE_SRVS(X) \
 X(RawCube,0,TextureCubeArray<float4>,HsLocalProbeRawCube) \
 X(GgxCube,1,TextureCubeArray<float4>,HsLocalProbeGgxCube) \
 X(Data,2,StructuredBuffer<float4>,HsLocalProbeData) /* packed SH, then grid cells. */ \
 X(Distance,3,Texture2DArray<float>,HsLocalProbeDistance) \
 X(Records,4,StructuredBuffer<HsLocalProbeRecord>,HsLocalProbeRecords)

// Offline/startup bake compute root: b0 constants, SRV table, UAV table, s0
// linear-clamp static sampler. RawCube aliases the consumer slot 0 descriptor.
// X(native field,shader name); every field is a uint in one packed cbuffer.
#define HS_LOCAL_PROBE_BAKE_FIELDS(X) \
 X(edge,BakeEdge) X(mip_count,BakeMipCount) X(probe_count,BakeProbeCount) X(sample_count,BakeSampleCount) \
 X(write_mip,BakeWriteMip) X(write_edge,BakeWriteEdge) X(write_probe,BakeWriteProbe) X(reserved1,BakeReserved)
#define HS_LOCAL_PROBE_BAKE_SRVS(X) \
 X(RawCube,0,TextureCubeArray<float4>,HsLocalBakeRawCube) \
 X(RawFaces,5,Texture2DArray<float4>,HsLocalBakeRawFaces)
#define HS_LOCAL_PROBE_BAKE_UAVS(X) \
 X(Ggx,0,RWTexture2DArray<float4>,HsLocalBakeGgx) \
 X(Sh,1,RWStructuredBuffer<float4>,HsLocalBakeSh)

#ifdef HS_LOCAL_PROBE_NATIVE
enum LocalProbeSrvSlot : UINT {
#define HS_LOCAL_PROBE_SLOT(name,slot,...) LocalProbeSrv##name = slot,
 HS_LOCAL_PROBE_SRVS(HS_LOCAL_PROBE_SLOT)
#undef HS_LOCAL_PROBE_SLOT
 LocalProbeSrvCount
};
enum LocalProbeBakeSrvSlot : UINT {
#define HS_LOCAL_PROBE_SLOT(name,slot,...) LocalProbeBakeSrv##name = slot,
 HS_LOCAL_PROBE_BAKE_SRVS(HS_LOCAL_PROBE_SLOT)
#undef HS_LOCAL_PROBE_SLOT
 LocalProbeBakeSrvCount = LocalProbeBakeSrvRawFaces + 1
};
enum LocalProbeBakeUavSlot : UINT {
#define HS_LOCAL_PROBE_SLOT(name,slot,...) LocalProbeBakeUav##name = slot,
 HS_LOCAL_PROBE_BAKE_UAVS(HS_LOCAL_PROBE_SLOT)
#undef HS_LOCAL_PROBE_SLOT
 LocalProbeBakeUavCount
};
struct alignas(16) LocalProbeBakeConstants {
#define HS_LOCAL_PROBE_FIELD(native,shader) std::uint32_t native{};
 HS_LOCAL_PROBE_BAKE_FIELDS(HS_LOCAL_PROBE_FIELD)
#undef HS_LOCAL_PROBE_FIELD
};
inline constexpr UINT kLocalProbeRegisterSpace = HS_LOCAL_PROBE_SPACE;
#else
#define HS_LOCAL_PROBE_REGISTER(kind,slot) register(HS_LOCAL_PROBE_JOIN(kind,slot), HS_LOCAL_PROBE_JOIN(space,HS_LOCAL_PROBE_SPACE))
#define HS_LOCAL_PROBE_SRV(name,slot,type,shader) type shader : HS_LOCAL_PROBE_REGISTER(t,slot);
#define HS_LOCAL_PROBE_UAV(name,slot,type,shader) type shader : HS_LOCAL_PROBE_REGISTER(u,slot);
#ifdef HS_LOCAL_PROBE_BAKE
cbuffer HsLocalProbeBakeConstants : HS_LOCAL_PROBE_REGISTER(b,0)
{
#define HS_LOCAL_PROBE_FIELD(native,shader) uint shader;
 HS_LOCAL_PROBE_BAKE_FIELDS(HS_LOCAL_PROBE_FIELD)
#undef HS_LOCAL_PROBE_FIELD
};
HS_LOCAL_PROBE_BAKE_SRVS(HS_LOCAL_PROBE_SRV)
HS_LOCAL_PROBE_BAKE_UAVS(HS_LOCAL_PROBE_UAV)
SamplerState HsLocalBakeLinearClamp : HS_LOCAL_PROBE_REGISTER(s,0);
#else
struct HsLocalProbeRecord
{
    float4 position_weight;
    float4 influence_min_fade;
    float4 influence_max_bias;
    float4 projection_min_visibility_fade;
    float4 projection_max_capture_distance;
    float4 parameters; // GGX maximum mip, cube index, enabled, active probe count.
    float4 reserved0,reserved1;
};
HS_LOCAL_PROBE_SRVS(HS_LOCAL_PROBE_SRV)
#endif
#undef HS_LOCAL_PROBE_UAV
#undef HS_LOCAL_PROBE_SRV
#undef HS_LOCAL_PROBE_REGISTER
#endif
#endif
