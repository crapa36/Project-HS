#ifndef HS_LOCAL_PROBE_DRAW_HLSLI
#define HS_LOCAL_PROBE_DRAW_HLSLI

#define HS_LOCAL_PROBE_MATERIAL_BITS 4u
#define HS_LOCAL_PROBE_MATERIAL_CAPACITY (1u << HS_LOCAL_PROBE_MATERIAL_BITS)

#ifndef __cplusplus
uint HsLocalProbeSourceSlot(uint pass_value, uint instance_id)
{ return (pass_value >> HS_LOCAL_PROBE_MATERIAL_BITS) + instance_id; }
uint HsLocalProbeMaterialOrdinal(uint pass_value)
{ return pass_value & (HS_LOCAL_PROBE_MATERIAL_CAPACITY - 1u); }
#endif

#endif
