#ifndef HS_LIGHTING_PROBE_ABI_HLSLI
#define HS_LIGHTING_PROBE_ABI_HLSLI
#define HS_PROBE_SPACE 15
#define HS_PROBE_SH_COEFFICIENTS 9
#define HS_PROBE_JOIN_INNER(a,b) a##b
#define HS_PROBE_JOIN(a,b) HS_PROBE_JOIN_INNER(a,b)

#define HS_PROBE_SRVS(X) \
 X(RawCube,0,TextureCube<float4>,HsProbeRawCube) \
 X(GgxCube,1,TextureCube<float4>,HsProbeGgxCube) \
 X(CosineSh,2,StructuredBuffer<float4>,HsProbeCosineSh)

#ifdef HS_PROBE_NATIVE
enum ProbeSrvSlot : UINT {
#define HS_PROBE_SLOT(name,slot,...) ProbeSrv##name = slot,
 HS_PROBE_SRVS(HS_PROBE_SLOT)
#undef HS_PROBE_SLOT
 ProbeSrvCount
};
inline constexpr UINT kProbeRegisterSpace = HS_PROBE_SPACE, kProbeShCoefficients = HS_PROBE_SH_COEFFICIENTS;
inline constexpr DXGI_FORMAT kProbeShFormat = DXGI_FORMAT_UNKNOWN;
inline constexpr UINT kProbeShStride = 16;
#else
#define HS_PROBE_SRV(name,slot,type,shader) type shader : register(t##slot, HS_PROBE_JOIN(space,HS_PROBE_SPACE));
HS_PROBE_SRVS(HS_PROBE_SRV)
#undef HS_PROBE_SRV
#endif
#endif
