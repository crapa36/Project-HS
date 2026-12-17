#ifndef HS_RENDER_BINDING_CONTRACT_HLSLI
#define HS_RENDER_BINDING_CONTRACT_HLSLI

#define HS_GEOMETRY_MESH_ID_MASK 255u
#define HS_GEOMETRY_MATERIAL_SET_SHIFT 8u
#define HS_MATERIAL_PROGRAM_WATER 0xfffffffeu
#define HS_LIGHT_LIST_SRV_COUNT 2
#define HS_CLUSTER_TRAVERSAL_WIDTH 1280u

// Bits of FrameConstants LodClock.w.
#define HS_FRAME_GRID_FLOOR_PROBE 1u
#define HS_FRAME_GRID_AA_DISABLED 2u
#define HS_FRAME_TRANSLUCENCY_GUIDES 4u
#define HS_FRAME_VFX_REACTIVE 8u
#define HS_FRAME_VFX_DISTORTION 16u
#define HS_FRAME_WATER_BACKGROUND 32u

#include "layered_translucency_abi.hlsli"

#ifndef HS_RENDER_BINDING_NATIVE
// Producers obtain these definitions from the public RenderData catalog.
#if !defined(HS_RENDER_AUTHORED_MATERIAL_COUNT) || !defined(HS_RENDER_CHARACTER_MATERIAL_COUNT) || \
    !defined(HS_RENDER_ENVIRONMENT_GEOMETRY_COUNT) || !defined(HS_RENDER_ENVIRONMENT_GEOMETRY_LOD_COUNT) || \
    !defined(HS_RENDER_MATERIAL_TEXTURE_SLOT_COUNT) || !defined(HS_RENDER_GROUND_DETAIL_GEOMETRY_BEGIN) || \
    !defined(HS_RENDER_GROUND_DETAIL_MATERIAL_ORDINAL) || !defined(HS_RENDER_GRASS_GEOMETRY_BEGIN) || \
    !defined(HS_RENDER_GRASS_MATERIAL_ORDINAL) || !defined(HS_RENDER_GRASS_MATERIAL_COUNT) || \
    !defined(HS_RENDER_TERRAIN_MATERIAL_ORDINAL) || !defined(HS_RENDER_MEADOW_GEOMETRY_BEGIN) || \
    !defined(HS_RENDER_GEOMETRY_PAGE_CAPACITY) || !defined(HS_RENDER_GEOMETRY_BUFFERS_PER_PAGE)
#error Missing RenderData binding definitions; compile through the shared producer contract.
#endif

static const uint HsGeometryPageCapacity = HS_RENDER_GEOMETRY_PAGE_CAPACITY;
static const uint HsGeometryDescriptorCount = 1u + HS_RENDER_GEOMETRY_PAGE_CAPACITY * HS_RENDER_GEOMETRY_BUFFERS_PER_PAGE;
static const uint HsAuthoredMaterialCount = HS_RENDER_AUTHORED_MATERIAL_COUNT;
static const uint HsCharacterMaterialCount = HS_RENDER_CHARACTER_MATERIAL_COUNT;
static const uint HsCharacterVisibilityVariantBegin = 1u + HsAuthoredMaterialCount;
static const uint HsVisibilityVariantCount = HsCharacterVisibilityVariantBegin + HsCharacterMaterialCount;
static const uint HsEnvironmentGeometryLodCount = HS_RENDER_ENVIRONMENT_GEOMETRY_LOD_COUNT;
static const uint HsEnvironmentGeometryPageCount = HS_RENDER_ENVIRONMENT_GEOMETRY_COUNT * HS_RENDER_ENVIRONMENT_GEOMETRY_LOD_COUNT;

uint HsEnvironmentMaterialOrdinal(uint geometry_ordinal)
{
    return geometry_ordinal < HS_RENDER_GRASS_GEOMETRY_BEGIN ? geometry_ordinal
        : geometry_ordinal < HS_RENDER_GROUND_DETAIL_GEOMETRY_BEGIN
            ? HS_RENDER_GRASS_MATERIAL_ORDINAL + (geometry_ordinal - HS_RENDER_GRASS_GEOMETRY_BEGIN) % HS_RENDER_GRASS_MATERIAL_COUNT
        : geometry_ordinal == HS_RENDER_MEADOW_GEOMETRY_BEGIN ? HS_RENDER_TERRAIN_MATERIAL_ORDINAL
        : HS_RENDER_GROUND_DETAIL_MATERIAL_ORDINAL;
}

#endif // HS_RENDER_BINDING_NATIVE
#endif
