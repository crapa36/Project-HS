#ifndef HS_VISIBILITY_CLASSIFICATION_HLSLI
#define HS_VISIBILITY_CLASSIFICATION_HLSLI

bool HsClassifiedVariant(uint2 visibility, HsRasterRecord record,
                         GeometryDrawRecord geometry, out uint variant)
{
    variant = HsRasterVariant(record);
    if (geometry.PageSlot >= HsGeometryPageCapacity || geometry.IndexCount == 0u ||
        record.pageGeneration != geometry.GeometryGeneration)
        return false;
    const uint primitive = HsCanonicalPrimitive(geometry, visibility.y);
    if (primitive < geometry.FirstIndex / 3u ||
        primitive - geometry.FirstIndex / 3u >= geometry.IndexCount / 3u)
        return false;
    const uint descriptors = 1u + geometry.PageSlot * 4u;
    const uint vertex = GeometryBuffers[NonUniformResourceIndex(descriptors + 1u)].Load(primitive * 12u);
    const uint slot = LoadGeometryVertex(descriptors, vertex).Material;
    const uint ordinal = HsMeshMaterialOrdinals(geometry.MaterialBindingSet, slot).x;
    if (!HsCharacterOpaqueOrdinalValid(ordinal)) return false;
    variant = HsCharacterVisibilityVariantBegin + ordinal;
    return true;
}

#endif
