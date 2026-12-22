#ifndef HS_CHARACTER_MATERIAL_HLSLI
#define HS_CHARACTER_MATERIAL_HLSLI

#include "material_surface.hlsli"
#include "render_binding_contract.hlsli"

static const uint HsCharacterMaterialIdBase = HS_CHARACTER_MATERIAL_ID_BASE;
static const uint HsCharacterInvalidOrdinal = 0xffffffffu;

StructuredBuffer<uint2> MeshMaterialBindings : register(t1, space8);

uint2 HsMeshMaterialOrdinals(uint binding_set, uint slot)
{
    if (binding_set == 0u) return HsCharacterInvalidOrdinal.xx;
    const uint2 range = MeshMaterialBindings[binding_set];
    if (slot >= range.y) return HsCharacterInvalidOrdinal.xx;
    return MeshMaterialBindings[range.x + slot];
}

bool HsCharacterOpaqueOrdinalValid(uint ordinal)
{
    return ordinal < HsCharacterMaterialCount;
}

bool HsCharacterTranslucentOrdinalValid(uint ordinal)
{
    return ordinal < HsCharacterMaterialCount;
}

uint HsCharacterOrdinal(uint material_id)
{
    return material_id - HsCharacterMaterialIdBase;
}

#ifdef HS_GENERATED_CHARACTER_MATERIAL
#include "character_materials.generated.hlsli"
#endif

#endif
