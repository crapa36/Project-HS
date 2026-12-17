#ifndef HS_GPU_SCENE_ABI_HLSLI
#define HS_GPU_SCENE_ABI_HLSLI

#define HS_GPU_SCENE_MAGIC 0x37475348u /* "HSG7" */
// Version 3 stores current/previous deformation strides in the second skin word.
#define HS_GPU_SCENE_VERSION 3u

// Instance mesh word: bits 0-7 RenderMesh, 8-15 GroundDetail variant or
// character clip, then HS_ENVIRONMENT_MESH_FLAG. Scene shaders OR the
// StaticDrawRef MeshFlags (HS_DRAW_*) into the same word.
#define HS_INSTANCE_MESH_MASK 255u
#define HS_INSTANCE_MESH_VARIANT_SHIFT 8u
#define HS_INSTANCE_MESH_ID(word) ((word) & HS_INSTANCE_MESH_MASK)
#define HS_INSTANCE_MESH_VARIANT(word) (((word) >> HS_INSTANCE_MESH_VARIANT_SHIFT) & HS_INSTANCE_MESH_MASK)

#define HS_GPU_INSTANCE_FIELDS(X) \
    X(Float4,position,Position,Zero) /* xyz: center; w: conservative world-space radius. */ \
    X(Float4,scale,Scale,Zero) \
    X(Uint,color,Color,Zero) \
    X(Uint,mesh,Mesh,Zero) \
    X(Float,yaw,Yaw,Zero) \
    X(Float,padding,Padding,Zero)

// Shared draw reference for immutable static instances and persistent dynamic
// slots. InstanceGeneration travels with the slot so visibility history can
// reject a reused slot instead of confusing it with the old object.
#define HS_STATIC_DRAW_REF_FIELDS(X) \
    X(Uint,instance_index,InstanceIndex,Zero) \
    X(Uint,mesh_flags,MeshFlags,Zero) \
    X(Float,lod_threshold,LodThreshold,One) \
    X(Uint,instance_generation,InstanceGeneration,Zero)

#ifdef HS_GPU_SCENE_NATIVE
#define HS_GPU_SCENE_TYPE_Float4 DirectX::XMFLOAT4
#define HS_GPU_SCENE_TYPE_Uint std::uint32_t
#define HS_GPU_SCENE_TYPE_Float float
#define HS_GPU_SCENE_INIT_Zero {}
#define HS_GPU_SCENE_INIT_One {1.0f}
#define HS_GPU_SCENE_FIELD(type,native,shader,init) HS_GPU_SCENE_TYPE_##type native HS_GPU_SCENE_INIT_##init;
struct GpuInstance
{
    HS_GPU_INSTANCE_FIELDS(HS_GPU_SCENE_FIELD)
};
struct GpuStaticDrawRef
{
    HS_STATIC_DRAW_REF_FIELDS(HS_GPU_SCENE_FIELD)
};
#undef HS_GPU_SCENE_FIELD
#undef HS_GPU_SCENE_INIT_Zero
#undef HS_GPU_SCENE_INIT_One
#undef HS_GPU_SCENE_TYPE_Float4
#undef HS_GPU_SCENE_TYPE_Uint
#undef HS_GPU_SCENE_TYPE_Float
static_assert(sizeof(GpuInstance) == 48);
static_assert(sizeof(GpuStaticDrawRef) == 16);
inline constexpr std::uint32_t kGpuSceneTableMagic = HS_GPU_SCENE_MAGIC;
inline constexpr std::uint32_t kGpuSceneTableVersion = HS_GPU_SCENE_VERSION;
inline constexpr std::uint32_t kInstanceMeshVariantShift = HS_INSTANCE_MESH_VARIANT_SHIFT;
#else
#define HS_GPU_SCENE_FIELD(type,native,shader,init) HS_GPU_SCENE_TYPE_##type shader;
#define HS_GPU_SCENE_TYPE_Float4 float4
#define HS_GPU_SCENE_TYPE_Uint uint
#define HS_GPU_SCENE_TYPE_Float float
struct InstanceData
{
    HS_GPU_INSTANCE_FIELDS(HS_GPU_SCENE_FIELD)
};
struct StaticDrawRef
{
    HS_STATIC_DRAW_REF_FIELDS(HS_GPU_SCENE_FIELD)
};
#undef HS_GPU_SCENE_FIELD
#undef HS_GPU_SCENE_TYPE_Float4
#undef HS_GPU_SCENE_TYPE_Uint
#undef HS_GPU_SCENE_TYPE_Float
static const uint HsGpuSceneMagic = HS_GPU_SCENE_MAGIC;
static const uint HsGpuSceneVersion = HS_GPU_SCENE_VERSION;
#endif
#undef HS_GPU_INSTANCE_FIELDS
#undef HS_STATIC_DRAW_REF_FIELDS
#endif
