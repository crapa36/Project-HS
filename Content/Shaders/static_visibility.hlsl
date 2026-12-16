#include "hzb_region.hlsli"
#include "environment_wind.hlsli"
#include "scene_hlod_sampling.hlsli"
cbuffer FrameConstants : register(b0)
{
    float4x4 ViewProjection;
    float4x4 PreviousViewProjection;
    float4 TemporalOptions;
    float4 CameraTime;
    float4 LightDirectionIntensity;
    float4 LightColor;
    float4 ScreenSize;
    float4 CameraForwardSoftness;
    float4x4 ShadowViewProjection[3];
    float4 ShadowAtlasScaleOffset[3];
    float4 ShadowAtlasTexelSize;
    uint4 MonsterAssetMeta[6];
    uint4 MonsterClipMeta[6][5];
    float4 RenderOptions;
    uint4 ParticleOptions;
    float4 GrassBenders[32];
    uint4 GrassBenderCount;
    uint4 AuthoredParticleClock;
    uint4 VfxDecalCount;
    uint4 SkinCacheOptions;
    row_major float4x4 InverseViewProjection;
    row_major float4x4 CurrentUnjitteredViewProjection;
    row_major float4x4 PreviousUnjitteredViewProjection;
    float4 SurfaceViewOrigin;
    float4 SurfaceJitterUv;
    float4 LodViewRight;
    float4 LodViewUp;
    float4 LodViewForward;
    float4 LodProjection;
    float4 LodOptions;
    uint4 LodClock;
};

cbuffer VisibilityConstants : register(b1)
{
    uint VisibleRefStride;
    float GrassDeformationRadius;
    uint VisibilityChunkGroups;
};

struct InstanceData
{
    float4 Position; // xyz: center; w: conservative world-space radius
    float4 Scale;
    uint Color;
    uint Mesh;
    float Yaw;
    float Padding;
};
#include "gpu_scene_tables.hlsli"

struct StaticDrawRef
{
    uint InstanceIndex;
    uint MeshFlags;
    float LodThreshold;
    uint InstanceGeneration;
};

#include "static_visibility_abi.hlsli"

StructuredBuffer<VisibilityRange> Ranges : register(t0, space3);
StructuredBuffer<float> PreviousHzb : register(t2, space3);
StructuredBuffer<float4> SkinBounds : register(t3, space3);
StructuredBuffer<StaticDrawRef> StaticSceneDraws : register(t29, space3);
RWStructuredBuffer<StaticDrawRef> VisibleDraws : register(u0);
RWByteAddressBuffer Draws : register(u1);
RWStructuredBuffer<StaticDrawRef> RejectedDraws : register(u2);
RWByteAddressBuffer RejectedArgs : register(u3);
RWByteAddressBuffer GeometryDrawRecords : register(u1, space3);
RWByteAddressBuffer LodStates : register(u2, space3);
RWByteAddressBuffer ChunkCounts : register(u3, space3);

void ClearEmptyGeometryArguments(VisibilityRange range, uint bucket, uint view)
{
    const uint offset = (view * range.ArgumentStride + bucket) * 24u;
    Draws.Store4(offset, uint4(0u, 0u, 0u, 0u));
    Draws.Store2(offset + 16u, uint2(0u, 0u));
    if ((range.Flags & HsVisibilityStaticSource) != 0u && view == 0u)
    {
        RejectedArgs.Store4(bucket * 24u, uint4(0u, 0u, 0u, 0u));
        RejectedArgs.Store2(bucket * 24u + 16u, uint2(0u, 0u));
    }
}

// Every bucket/view owns a 24-byte slot. Indexed commands are constant+20B;
// mesh commands are constant+12B and leave the final eight bytes unused.
void StoreGeometryArguments(VisibilityRange range, uint bucket, uint view, uint count)
{
    const uint record_id = range.DrawRecordBase + view;
    const uint record_offset = record_id * 64u;
    const uint argument_offset = (view * range.ArgumentStride + bucket) * 24u;
    const uint pass_value = (record_id << 2u) | view;
    GeometryDrawRecords.Store(record_offset + 24u, count);
    if ((range.Flags & HsVisibilityMeshEligible) != 0u)
    {
        const uint groups = range.MeshletCount * count;
        const uint x = min(groups, 65535u);
        const uint y = groups == 0u ? 1u : (groups + 65534u) / 65535u;
        Draws.Store4(argument_offset, uint4(pass_value, x, y, 1u));
        Draws.Store2(argument_offset + 16u, uint2(0u, 0u));
    }
    else
    {
        const uint first_index = GeometryDrawRecords.Load(record_offset + 4u);
        Draws.Store4(argument_offset, uint4(pass_value, range.IndexCount, count, first_index));
        Draws.Store2(argument_offset + 16u, uint2(0u, 0u));
    }
}

#define HS_VISIBILITY_MASK_WORDS 8u
groupshared uint compact_masks[4][6][HS_VISIBILITY_MASK_WORDS];

void ClearCompactSlot(uint slot, uint channel_count, uint thread_id)
{
    if (thread_id < channel_count * HS_VISIBILITY_MASK_WORDS)
        compact_masks[slot][thread_id / HS_VISIBILITY_MASK_WORDS]
            [thread_id % HS_VISIBILITY_MASK_WORDS] = 0u;
}

void AccumulateCompactMask(uint slot, uint channel, bool flag, uint thread_id)
{
    const uint4 ballot = WaveActiveBallot(flag);
    if (WaveIsFirstLane())
    {
        const uint first = thread_id - WaveGetLaneIndex();
        const uint lanes = WaveGetLaneCount();
        if (lanes < 32u)
        {
            if (ballot.x != 0u)
                InterlockedOr(compact_masks[slot][channel][first >> 5u],
                    ballot.x << (first & 31u));
        }
        else
        {
            [unroll] for (uint word = 0u; word < 4u; ++word)
                if (word * 32u < lanes && ballot[word] != 0u)
                    InterlockedOr(compact_masks[slot][channel][(first >> 5u) + word],
                        ballot[word]);
        }
    }
}

uint PrefixBitCount(uint slot, uint channel, uint thread_id)
{
    const uint own_word = thread_id >> 5u;
    uint count = countbits(compact_masks[slot][channel][own_word] &
        ((1u << (thread_id & 31u)) - 1u));
    [unroll] for (uint word = 0u; word < HS_VISIBILITY_MASK_WORDS; ++word)
        if (word < own_word) count += countbits(compact_masks[slot][channel][word]);
    return count;
}

uint TotalBitCount(uint slot, uint channel)
{
    uint count = 0u;
    [unroll] for (uint word = 0u; word < HS_VISIBILITY_MASK_WORDS; ++word)
        count += countbits(compact_masks[slot][channel][word]);
    return count;
}

struct LodPage
{
    uint PageSlot;
    uint Generation;
    uint PhysicalLod;
    float ErrorLocal;
};

LodPage LoadLodPage(VisibilityRange range, uint view)
{
    const uint offset = (range.DrawRecordBase + view) * 64u;
    LodPage page;
    page.PageSlot = GeometryDrawRecords.Load(offset);
    page.Generation = GeometryDrawRecords.Load(offset + 40u);
    page.PhysicalLod = GeometryDrawRecords.Load(offset + 44u);
    page.ErrorLocal = asfloat(GeometryDrawRecords.Load(offset + 52u));
    return page;
}

uint CanonicalLodBucket(uint bucket, LodPage pages[3])
{
    [unroll] for (uint preceding = 0; preceding < 3u; ++preceding)
        if (preceding < bucket &&
            pages[preceding].PageSlot == pages[bucket].PageSlot &&
            pages[preceding].Generation == pages[bucket].Generation)
            return preceding;
    return bucket;
}

uint FinestLodBucket(LodPage pages[3], uint canonical[3])
{
    uint finest = 0u;
    [unroll] for (uint bucket = 1; bucket < 3u; ++bucket)
        if (canonical[bucket] == bucket &&
            pages[bucket].PhysicalLod < pages[finest].PhysicalLod)
            finest = bucket;
    return finest;
}

uint SelectLodBucket(LodPage pages[3], uint canonical[3], float errors[3],
                     float tolerance, uint finest)
{
    uint selected = finest;
    [unroll] for (uint bucket = 0; bucket < 3u; ++bucket)
        if (canonical[bucket] == bucket &&
            errors[bucket] <= tolerance &&
            pages[bucket].PhysicalLod >= pages[selected].PhysicalLod)
            selected = bucket;
    return selected;
}

// Grass LOD k vertices carry their LOD k+1 shape (environment_mesh_cooker).
// Progress reaches 1 before the coarser LOD is chosen, through the hysteresis
// band, so the swap shows the same surface. LodThreshold stores 1 - progress.
static const float kLodMorphStart = 2.0;

float LodMorphThreshold(InstanceData instance, LodPage pages[3], uint canonical[3],
                        float errors[3], uint current, float tolerance)
{
    if ((instance.Mesh & 0xffu) != 19u) return 1.0;
    [unroll] for (uint bucket = 0; bucket < 3u; ++bucket)
        if (canonical[bucket] == bucket &&
            pages[bucket].PhysicalLod == pages[current].PhysicalLod + 1u)
            return saturate((errors[bucket] - tolerance * (1.0 + LodOptions.y)) /
                (tolerance * (kLodMorphStart - 1.0 - LodOptions.y)));
    return 1.0;
}

// Each persistent scene slot owns one state per view. Only the first bucket in
// its family evaluates the unique input span and writes these states.
uint ResolveFamilyLod(VisibilityRange range, uint view, LodPage pages[3],
                      uint canonical[3], uint finest, uint epoch,
                      InstanceData instance, float3 center, float radius,
                      StaticDrawRef source, bool commit, out StaticDrawRef selected[3])
{
    const float world_scale = max(abs(instance.Scale.x),
        max(abs(instance.Scale.y), abs(instance.Scale.z)));
    const float3 camera_relative = center - CameraTime.xyz;
    const float3 view_center = float3(
        dot(camera_relative, LodViewRight.xyz),
        dot(camera_relative, LodViewUp.xyz),
        dot(camera_relative, LodViewForward.xyz));
    float errors[3];
    bool near_bound = false;
    [unroll] for (uint bucket = 0; bucket < 3u; ++bucket)
    {
        const float world_error = pages[bucket].ErrorLocal * world_scale;
        if (view == 0u)
        {
            const float distance = view_center.z - radius - world_error;
            near_bound = near_bound || distance <= LodOptions.z;
            const float rho = length(abs(view_center.xy) + radius + world_error) /
                max(distance, LodOptions.z);
            errors[bucket] = world_error * LodProjection.x *
                sqrt(1.0 + rho * rho) / max(distance, LodOptions.z);
        }
        else
        {
            errors[bucket] = world_error * LodProjection[view];
        }
    }

    if (view != 0u)
    {
        const uint direct = SelectLodBucket(pages, canonical, errors, LodOptions.x, finest);
        const float morph = LodMorphThreshold(instance, pages, canonical, errors, direct, LodOptions.x);
        [unroll] for (uint bucket = 0; bucket < 3u; ++bucket)
        {
            selected[bucket] = source;
            selected[bucket].MeshFlags &= ~0x120000u;
            selected[bucket].LodThreshold = morph;
        }
        return 1u << direct;
    }

    const uint address = (source.InstanceIndex * 4u + view) * 32u;
    const uint4 identity = LodStates.Load4(address);
    const uint4 temporal = LodStates.Load4(address + 16u);
    if (!commit)
    {
        [unroll] for (uint bucket = 0; bucket < 3u; ++bucket)
        {
            selected[bucket] = source;
            selected[bucket].MeshFlags &= ~0x120000u;
            selected[bucket].LodThreshold = asfloat(temporal.x);
            if (temporal.z != 0u)
                selected[bucket].MeshFlags |= 0x100000u;
        }
        return 1u << identity.z;
    }
    bool known = LodClock.z != 0u && identity.x == source.InstanceGeneration &&
        identity.y == epoch && identity.z < 3u && identity.w < 3u;
    if (known)
        known = canonical[identity.z] == identity.z &&
            canonical[identity.w] == identity.w;
    const bool valid = known && LodClock.x - temporal.y <= 1u;

    uint desired = near_bound ? finest :
        SelectLodBucket(pages, canonical, errors, LodOptions.x, finest);
    if (valid && !near_bound)
    {
        const uint current = identity.z;
        if (pages[desired].PhysicalLod > pages[current].PhysicalLod)
        {
            const uint coarse = SelectLodBucket(pages, canonical, errors,
                LodOptions.x * (1.0 - LodOptions.y), finest);
            desired = pages[coarse].PhysicalLod > pages[current].PhysicalLod
                ? coarse : current;
        }
        else if (pages[desired].PhysicalLod < pages[current].PhysicalLod &&
                 errors[current] <= LodOptions.x * (1.0 + LodOptions.y))
            desired = current;
    }
    const bool invalidate_history = !known ||
        (identity.z != desired && (source.MeshFlags & 0x40000u) != 0u);

    LodStates.Store4(address,
        uint4(source.InstanceGeneration, epoch, desired, desired));
    const float morph = LodMorphThreshold(instance, pages, canonical, errors, desired, LodOptions.x);
    LodStates.Store4(address + 16u, uint4(asuint(morph), LodClock.x, invalidate_history ? 1u : 0u, 0u));
    [unroll] for (uint bucket = 0; bucket < 3u; ++bucket)
    {
        selected[bucket] = source;
        selected[bucket].MeshFlags &= ~0x120000u;
        selected[bucket].LodThreshold = morph;
        if (invalidate_history)
            selected[bucket].MeshFlags |= 0x100000u;
    }
    return 1u << desired;
}

struct PreparedFrustum
{
    float4 planes[6];
    float lengths[6];
};

PreparedFrustum PrepareFrustum(float4x4 view_projection, uint view)
{
    // Row-vector clip coordinates: planes are c3 +/- c0, c3 +/- c1, c2, c3 - c2.
    const float4 c0 = float4(view_projection._11, view_projection._21,
                             view_projection._31, view_projection._41);
    const float4 c1 = float4(view_projection._12, view_projection._22,
                             view_projection._32, view_projection._42);
    const float4 c2 = float4(view_projection._13, view_projection._23,
                             view_projection._33, view_projection._43);
    const float4 c3 = float4(view_projection._14, view_projection._24,
                             view_projection._34, view_projection._44);
    PreparedFrustum frustum;
    frustum.planes[0] = c3 + c0;
    frustum.planes[1] = c3 - c0;
    frustum.planes[2] = c3 + c1;
    frustum.planes[3] = c3 - c1;
    frustum.planes[4] = c2;
    frustum.planes[5] = view == 0u ? c3 - c2 : float4(0, 0, 0, 1);
    [unroll] for (uint index = 0; index < 6; ++index)
        frustum.lengths[index] = length(frustum.planes[index].xyz);
    return frustum;
}

bool SphereInPreparedFrustum(float3 center, float radius, PreparedFrustum frustum)
{
    [unroll]
    for (uint index = 0; index < 6; ++index)
        if (dot(float4(center, 1.0), frustum.planes[index]) <
            -radius * frustum.lengths[index])
            return false;
    return true;
}

void ResolveVisibilitySphere(InstanceData instance, StaticDrawRef draw,
                             out float3 center, out float radius)
{
    center = instance.Position.xyz;
    radius = instance.Position.w;
    // Qualified cooked bounds already enclose every interpolated skin position.
    if ((draw.MeshFlags & 0x40000u) != 0u && (draw.MeshFlags & 0x400000u) == 0u)
    {
        const uint skin_slot = HsLoadGpuSceneSkin(draw.InstanceIndex).x;
        const float4 local_bound = SkinBounds[skin_slot];
        const float3 scaled = local_bound.xyz * instance.Scale.xyz;
        float sine_yaw, cosine_yaw;
        sincos(instance.Yaw, sine_yaw, cosine_yaw);
        center += float3(
            scaled.x * cosine_yaw + scaled.z * sine_yaw,
            scaled.y,
            -scaled.x * sine_yaw + scaled.z * cosine_yaw);
        radius = local_bound.w *
            max(abs(instance.Scale.x),
                max(abs(instance.Scale.y), abs(instance.Scale.z)));
    }
    if (HsEnvironmentWind(instance.Mesh))
        radius += abs(GrassDeformationRadius);
}

struct PreparedHzb
{
    bool enabled;
    float2 len_xy;
    float len_w;
    float min_w_limit;
    uint2 extent;
    uint level_count;
    uint element_count;
    float projection_a;
    float projection_b;
    float far_z;
};

PreparedHzb PrepareHzb(float4x4 view_projection, bool active)
{
    PreparedHzb hzb = (PreparedHzb)0;
    // A negative deformation radius is the explicit conservative-disable mode
    // used when previous HZB history is invalid or for paths that do not yet
    // participate in occlusion history.
    hzb.enabled = active && isfinite(GrassDeformationRadius) &&
        GrassDeformationRadius >= 0.0 && all(isfinite(TemporalOptions.zw));
    if (!hzb.enabled) return hzb;

    const float3 clip_x_axis = float3(view_projection._11,
        view_projection._21, view_projection._31);
    const float3 clip_y_axis = float3(view_projection._12,
        view_projection._22, view_projection._32);
    const float3 clip_w_axis = float3(view_projection._14,
        view_projection._24, view_projection._34);
    hzb.len_xy = float2(length(clip_x_axis), length(clip_y_axis));
    hzb.len_w = length(clip_w_axis);
    hzb.min_w_limit = max(TemporalOptions.w, 0.0001);

    // The trailing range-sized record carries producer layout metadata without
    // increasing the already-full 64-DWORD root signature or changing record stride.
    const VisibilityRange layout = Ranges[Ranges[0].ArgumentStride];
    hzb.extent = uint2(layout.Begin, layout.Count);
    hzb.level_count = layout.IndexCount;
    hzb.element_count = layout.ArgumentStride;

    const float near_z = max(TemporalOptions.z, TemporalOptions.w + 0.0001);
    hzb.far_z = max(TemporalOptions.w, 0.0001);
    hzb.projection_a = hzb.far_z / (hzb.far_z - near_z);
    hzb.projection_b = -near_z * hzb.far_z / (hzb.far_z - near_z);
    return hzb;
}

bool SphereOccludedByPreparedHzb(float3 center, float radius, float4x4 view_projection, PreparedHzb hzb)
{
    if (!hzb.enabled || !all(isfinite(center)) || !isfinite(radius) || radius < 0.0) return false;
    const float4 clip = mul(float4(center, 1.0), view_projection);
    const float w_radius = radius * hzb.len_w;
    const float minimum_w = clip.w - w_radius;
    if (!all(isfinite(clip)) || !isfinite(minimum_w) ||
        minimum_w <= hzb.min_w_limit) return false;
    const float2 uv = float2(clip.x / clip.w * 0.5 + 0.5,
                             0.5 - clip.y / clip.w * 0.5);
    // Bound (X+dX)/(W+dW)-X/W over the entire world-space sphere.
    // Projection diagonals alone omit camera rotation and the denominator's
    // variation, underestimating the HZB rectangle near/off the view axis.
    const float2 uv_radius = 0.5 * radius *
        (hzb.len_xy + abs(clip.xy / clip.w) * hzb.len_w) / minimum_w;
    float2 uv_min = uv - uv_radius;
    float2 uv_max = uv + uv_radius;
    if (!all(isfinite(uv_min)) || !all(isfinite(uv_max)) ||
        any(uv_min >= 1.0) || any(uv_max <= 0.0)) return false;
    uv_min = max(uv_min, 0.0);
    uv_max = min(uv_max, 1.0 - 1.0 / float2(hzb.extent));

    const uint2 base_min = (uint2)floor(uv_min * float2(hzb.extent));
    const uint2 base_max = (uint2)floor(uv_max * float2(hzb.extent));
    HsHzbRegion region;
    if (!HsFindHzbRegion(hzb.extent.x, hzb.extent.y, hzb.level_count, hzb.element_count,
        base_min.x, base_min.y, base_max.x, base_max.y, region)) return false;
    const uint width = region.width, offset = region.offset;
    const uint2 minimum_coordinate = uint2(region.min_x, region.min_y);
    const uint2 maximum_coordinate = uint2(region.max_x, region.max_y);
    float region_farthest = 1.0;
    const uint2 coordinates[4] = {
        minimum_coordinate,
        uint2(maximum_coordinate.x, minimum_coordinate.y),
        uint2(minimum_coordinate.x, maximum_coordinate.y),
        maximum_coordinate};
    [unroll] for (uint sample_index = 0; sample_index < 4; ++sample_index)
    {
        const uint2 coordinate = coordinates[sample_index];
        const float depth = PreviousHzb[offset + coordinate.y * width + coordinate.x];
        if (!isfinite(depth) || depth <= 0.0 || depth > 1.0) return false;
        region_farthest = min(region_farthest, depth);
    }
    // Reversed-Z clear is zero. A region touching background cannot be a
    // conservative full occluder.
    if (region_farthest <= 0.0) return false;

    // The renderer currently stores the reverse perspective near/far pair in
    // TemporalOptions.zw. For a perspective projection clip.w is view Z, so the
    // sphere's nearest possible point is viewZ-radius. Projecting that value
    // gives a conservative maximum reversed-Z depth for the entire sphere.
    const float nearest_view_z = max(minimum_w, hzb.far_z);
    const float conservative_nearest =
        saturate(hzb.projection_a + hzb.projection_b / nearest_view_z);
    return isfinite(conservative_nearest) && conservative_nearest + 0.0005 < region_farthest;
}

struct VisibilityGroup
{
    VisibilityRange input;
    bool family;
    LodPage pages[3];
    uint canonical[3];
    uint finest;
    uint epoch;
    uint output_begin[3];
    bool check_hlod_leaf;
    PreparedFrustum frustum;
    PreparedHzb hzb;
};

VisibilityGroup PrepareVisibilityGroup(uint bucket, uint view)
{
    VisibilityGroup group = (VisibilityGroup)0;
    group.input = Ranges[bucket];
    group.family = (group.input.Flags & HsVisibilityLodFamily) != 0u;
    [unroll] for (uint member = 0; member < 3u; ++member)
    {
        const VisibilityRange range = Ranges[bucket + (group.family ? member : 0u)];
        group.pages[member] = LoadLodPage(range, view);
        group.output_begin[member] = GeometryDrawRecords.Load((range.DrawRecordBase + view) * 64u + 20u);
    }
    [unroll] for (uint canonical = 0u; canonical < 3u; ++canonical)
        group.canonical[canonical] = CanonicalLodBucket(canonical, group.pages);
    group.finest = FinestLodBucket(group.pages, group.canonical);
    group.epoch = group.input.Reserved ^ LodClock.y;
    group.check_hlod_leaf = (GeometryDrawRecords.Load(group.input.DrawRecordBase * 64u + 28u) & 4u) != 0u;
    const float4x4 view_projection = view == 0u ? ViewProjection : ShadowViewProjection[view - 1u];
    group.frustum = PrepareFrustum(view_projection, view);
    group.hzb = PrepareHzb(PreviousViewProjection, view == 0u);
    return group;
}

void EvaluateStaticDraw(VisibilityGroup group, uint view, uint local, bool commit,
    out uint visible_mask, out uint rejected_mask, out StaticDrawRef output)
{
    visible_mask = 0u;
    rejected_mask = 0u;
    output = (StaticDrawRef)0;
    if (local >= group.input.Count) return;
    const StaticDrawRef draw = StaticSceneDraws[group.input.Begin + local];
    output = draw;
    if (!group.family && (draw.MeshFlags & 0x440000u) == 0x400000u) return;
    const InstanceData instance = HsLoadGpuSceneInstance(draw.InstanceIndex);
    float3 center;
    float radius;
    ResolveVisibilitySphere(instance, draw, center, radius);
    if (!SphereInPreparedFrustum(center, radius, group.frustum) ||
        (group.check_hlod_leaf &&
        (HsHlodLeafViewMask(draw.InstanceIndex, draw.InstanceGeneration) & (1u << view)) == 0u))
        return;
    uint selected = 1u;
    if (group.family)
    {
        StaticDrawRef refs[3];
        selected = ResolveFamilyLod(group.input, view, group.pages, group.canonical, group.finest,
            group.epoch, instance, center, radius, draw, commit, refs);
        output = refs[0];
    }
    if (group.hzb.enabled && SphereOccludedByPreparedHzb(center, radius, PreviousViewProjection, group.hzb))
        rejected_mask = selected;
    else
        visible_mask = selected;
}

void AccumulateVerdict(VisibilityGroup group, uint visible_mask, uint rejected_mask, uint thread_id)
{
    [unroll] for (uint bucket = 0u; bucket < 3u; ++bucket)
    {
        AccumulateCompactMask(0u, bucket, (visible_mask & (1u << bucket)) != 0u, thread_id);
        if (group.hzb.enabled)
            AccumulateCompactMask(0u, 3u + bucket, (rejected_mask & (1u << bucket)) != 0u, thread_id);
    }
}

uint ChunkCountOffset(VisibilityRange range, uint bucket, uint chunk, uint view)
{
    return ((view * range.ArgumentStride + bucket) * VisibilityChunkGroups + chunk) * 32u;
}

[numthreads(HS_VISIBILITY_GROUP_SIZE, 1, 1)]
void StaticVisibilityCountCS(uint3 group_id : SV_GroupID, uint thread_id : SV_GroupIndex)
{
    const uint bucket = group_id.x;
    const uint chunk = group_id.y;
    const uint view = group_id.z;
    const VisibilityRange range = Ranges[bucket];
    if ((range.Flags & HsVisibilityEmptySource) != 0u ||
        ((range.Flags & HsVisibilityLodFamily) != 0u && bucket % 3u != 0u) ||
        chunk * HS_VISIBILITY_GROUP_SIZE >= range.Count)
        return;
    const VisibilityGroup group = PrepareVisibilityGroup(bucket, view);
    uint visible_mask;
    uint rejected_mask;
    StaticDrawRef draw;
    EvaluateStaticDraw(group, view, chunk * HS_VISIBILITY_GROUP_SIZE + thread_id, true,
        visible_mask, rejected_mask, draw);
    ClearCompactSlot(0u, 6u, thread_id);
    GroupMemoryBarrierWithGroupSync();
    AccumulateVerdict(group, visible_mask, rejected_mask, thread_id);
    GroupMemoryBarrierWithGroupSync();
    if (thread_id < 6u)
        ChunkCounts.Store(ChunkCountOffset(range, bucket, chunk, view) + thread_id * 4u,
            TotalBitCount(0u, thread_id));
}

groupshared uint chunk_prefix[6];
groupshared uint chunk_total[6];

[numthreads(HS_VISIBILITY_GROUP_SIZE, 1, 1)]
void StaticVisibilityWriteCS(uint3 group_id : SV_GroupID, uint thread_id : SV_GroupIndex)
{
    const uint bucket = group_id.x;
    const uint chunk = group_id.y;
    const uint view = group_id.z;
    const VisibilityRange range = Ranges[bucket];
    const bool family = (range.Flags & HsVisibilityLodFamily) != 0u;
    if ((range.Flags & HsVisibilityEmptySource) != 0u)
    {
        if (chunk == 0u && thread_id == 0u)
        {
            if (!family)
                ClearEmptyGeometryArguments(range, bucket, view);
            else if (bucket % 3u == 0u)
            {
                [unroll] for (uint member = 0; member < 3u; ++member)
                    ClearEmptyGeometryArguments(Ranges[bucket + member], bucket + member, view);
            }
        }
        return;
    }
    const uint chunks = (range.Count + HS_VISIBILITY_GROUP_SIZE - 1u) / HS_VISIBILITY_GROUP_SIZE;
    if ((family && bucket % 3u != 0u) || chunk >= max(chunks, 1u)) return;
    const VisibilityGroup group = PrepareVisibilityGroup(bucket, view);
    if (thread_id < 6u)
    {
        chunk_prefix[thread_id] = 0u;
        chunk_total[thread_id] = 0u;
    }
    ClearCompactSlot(0u, 6u, thread_id);
    GroupMemoryBarrierWithGroupSync();
    const uint summed = chunk == 0u ? chunks : chunk;
    for (uint preceding = thread_id; preceding < summed; preceding += HS_VISIBILITY_GROUP_SIZE)
    {
        const uint offset = ChunkCountOffset(range, bucket, preceding, view);
        const uint4 low = ChunkCounts.Load4(offset);
        const uint2 high = ChunkCounts.Load2(offset + 16u);
        const uint counts[6] = {low.x, low.y, low.z, low.w, high.x, high.y};
        [unroll] for (uint channel = 0u; channel < 6u; ++channel)
        {
            if (chunk == 0u) InterlockedAdd(chunk_total[channel], counts[channel]);
            else InterlockedAdd(chunk_prefix[channel], counts[channel]);
        }
    }
    uint visible_mask;
    uint rejected_mask;
    StaticDrawRef draw;
    EvaluateStaticDraw(group, view, chunk * HS_VISIBILITY_GROUP_SIZE + thread_id, false,
        visible_mask, rejected_mask, draw);
    AccumulateVerdict(group, visible_mask, rejected_mask, thread_id);
    GroupMemoryBarrierWithGroupSync();
    [unroll] for (uint member = 0u; member < 3u; ++member)
    {
        if ((visible_mask & (1u << member)) != 0u)
            VisibleDraws[group.output_begin[member] + chunk_prefix[member] +
                PrefixBitCount(0u, member, thread_id)] = draw;
        if ((rejected_mask & (1u << member)) != 0u)
            RejectedDraws[group.output_begin[member] + chunk_prefix[3u + member] +
                PrefixBitCount(0u, 3u + member, thread_id)] = draw;
    }
    if (chunk != 0u || thread_id != 0u) return;
    [unroll] for (uint member = 0u; member < 3u; ++member)
    {
        if (!family && member != 0u) break;
        const VisibilityRange member_range = Ranges[bucket + member];
        StoreGeometryArguments(member_range, bucket + member, view, chunk_total[member]);
        if (view == 0u &&
            (GeometryDrawRecords.Load(member_range.DrawRecordBase * 64u + 28u) & 4u) != 0u)
        {
            RejectedArgs.Store4((bucket + member) * 24u,
                uint4(0u, member_range.IndexCount, chunk_total[3u + member], 0u));
            RejectedArgs.Store2((bucket + member) * 24u + 16u, uint2(0u, 0u));
        }
    }
}

[numthreads(HS_VISIBILITY_GROUP_SIZE, 1, 1)]
void VisibilityRetestCS(uint3 group_id : SV_GroupID, uint thread_id : SV_GroupIndex)
{
    const VisibilityRange range = Ranges[group_id.x];
    if ((range.Flags & HsVisibilityEmptySource) != 0u)
    {
        if (thread_id == 0u)
        {
            const uint offset = group_id.x * 24u;
            Draws.Store4(offset, uint4(0u, 0u, 0u, 0u));
            Draws.Store2(offset + 16u, uint2(0u, 0u));
        }
        return;
    }
    const uint candidate_count = RejectedArgs.Load(group_id.x * 24u + 8u);
    const uint output_begin = GeometryDrawRecords.Load(range.DrawRecordBase * 64u + 20u);
    const PreparedHzb hzb = PrepareHzb(ViewProjection, true);
    uint running_visible = 0u;

    ClearCompactSlot(0u, 1u, thread_id);
    GroupMemoryBarrierWithGroupSync();

    for (uint chunk = 0u, iter = 0u; chunk < candidate_count;
         chunk += HS_VISIBILITY_GROUP_SIZE, ++iter)
    {
        const uint local = chunk + thread_id;
        bool visible = false;
        StaticDrawRef draw = (StaticDrawRef)0;
        if (local < candidate_count)
        {
            draw = StaticSceneDraws[range.Begin + local];
            const InstanceData instance = HsLoadGpuSceneInstance(draw.InstanceIndex);
            float3 center;
            float radius;
            ResolveVisibilitySphere(instance, draw, center, radius);
            visible = !SphereOccludedByPreparedHzb(center, radius, ViewProjection, hzb);
        }
        const uint cur = iter & 3u;
        const uint nxt = (iter + 1u) & 3u;
        ClearCompactSlot(nxt, 1u, thread_id);
        AccumulateCompactMask(cur, 0u, visible, thread_id);
        GroupMemoryBarrierWithGroupSync();
        if (visible)
            VisibleDraws[output_begin + running_visible +
                PrefixBitCount(cur, 0u, thread_id)] = draw;
        running_visible += TotalBitCount(cur, 0u);
    }
    if (thread_id == 0)
    {
        StoreGeometryArguments(range, group_id.x, 0u, running_visible);
    }
}
