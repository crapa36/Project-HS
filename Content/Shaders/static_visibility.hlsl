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

// One group walks a bucket in input order, so larger groups shorten the
// serial chunk chain of dense grass/foliage buckets fourfold versus 64 lanes.
#define HS_VISIBILITY_GROUP_SIZE 256u
#define HS_VISIBILITY_MASK_WORDS 8u
// Four ring slots x six channels x eight 32-bit words let each chunk run with one sync.
groupshared uint compact_masks[4][6][HS_VISIBILITY_MASK_WORDS];

void ClearCompactSlot(uint slot, uint channel_count, uint thread_id)
{
    if (thread_id < channel_count * HS_VISIBILITY_MASK_WORDS)
        compact_masks[slot][thread_id / HS_VISIBILITY_MASK_WORDS]
            [thread_id % HS_VISIBILITY_MASK_WORDS] = 0u;
}

// Waves cover contiguous SV_GroupIndex ranges; the first lane ORs its ballot
// into the words it covers (any wave size from 4 to 128 lanes).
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

// Each persistent scene slot owns one state per view. Only the first bucket in
// its family evaluates the unique input span and writes these states.
uint ResolveFamilyLod(VisibilityRange range, uint view, LodPage pages[3],
                      uint canonical[3], uint finest, uint epoch,
                      InstanceData instance, float3 center, float radius,
                      StaticDrawRef source, out StaticDrawRef selected[3])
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
        float world_error = pages[bucket].ErrorLocal * world_scale;
        // Coarse grass does not preserve every deformed fine vertex. The
        // deformation amplitude is already in world units.
        if (HsEnvironmentWind(instance.Mesh) && pages[bucket].PhysicalLod != 0u)
            world_error += 2.0 * abs(GrassDeformationRadius);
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

    // Shadow-view error is distance independent (texel scale x world error), so
    // the cut only moves when residency does: select it directly, without the
    // per-view state read/write and crossfade the camera needs.
    if (view != 0u)
    {
        const uint direct = SelectLodBucket(pages, canonical, errors, LodOptions.x, finest);
        [unroll] for (uint bucket = 0; bucket < 3u; ++bucket)
        {
            selected[bucket] = source;
            selected[bucket].MeshFlags &= ~0x120000u;
            selected[bucket].LodThreshold = 1.0;
        }
        return 1u << direct;
    }

    const uint address = (source.InstanceIndex * 4u + view) * 32u;
    const uint4 identity = LodStates.Load4(address);
    const uint4 temporal = LodStates.Load4(address + 16u);
    // Culled instances skip this state machine, so a state older than the
    // previous frame is stale: re-entering instances snap to the desired cut.
    bool known = LodClock.z != 0u && identity.x == source.InstanceGeneration &&
        identity.y == epoch && identity.z < 3u && identity.w < 3u;
    if (known)
        known = canonical[identity.z] == identity.z &&
            canonical[identity.w] == identity.w;
    const bool valid = known && LodClock.x - temporal.y <= 1u;

    uint desired = near_bound ? finest :
        SelectLodBucket(pages, canonical, errors, LodOptions.x, finest);
    uint current = valid ? identity.z : desired;
    uint target = valid ? identity.w : desired;
    float progress = valid ? saturate(asfloat(temporal.x)) : 1.0;
    // A stale state that settled on the cut it now re-enters with keeps the
    // instance's history; any other snap starts without it.
    bool invalidate_history = !valid &&
        !(known && identity.z == identity.w && identity.z == desired);
    if (valid)
    {
        // The target is the cut toward which an active transition is moving.
        // Compare physical LODs because resident fallback may alias requests.
        if (!near_bound)
        {
            if (pages[desired].PhysicalLod > pages[target].PhysicalLod)
            {
                const uint coarse = SelectLodBucket(pages, canonical, errors,
                    LodOptions.x * (1.0 - LodOptions.y), finest);
                desired = pages[coarse].PhysicalLod > pages[target].PhysicalLod
                    ? coarse : target;
            }
            else if (pages[desired].PhysicalLod < pages[target].PhysicalLod &&
                     errors[target] <= LodOptions.x * (1.0 + LodOptions.y))
                desired = target;
        }

        invalidate_history = current != target;
        if (current != target && desired == current)
        {
            // Swapping endpoints and complementing the threshold preserves
            // both pages' coverage when the desired cut reverses direction.
            const uint previous_current = current;
            current = target;
            target = previous_current;
            progress = 1.0 - progress;
        }
        else if (desired != target)
        {
            // A third page cannot join the pair. Finish at its nearer endpoint
            // before starting a new two-page transition.
            if (current != target)
                current = progress < 0.5 ? current : target;
            target = desired;
            progress = 0.0;
        }
        if (current != target)
        {
            invalidate_history = true;
            if (temporal.y != LodClock.x)
                progress = saturate(progress + LodOptions.w);
            if (progress >= 1.0)
            {
                current = target;
                progress = 1.0;
            }
        }
    }

    LodStates.Store4(address,
        uint4(source.InstanceGeneration, epoch, current, target));
    LodStates.Store4(address + 16u,
        uint4(asuint(progress), LodClock.x, 0u, 0u));
    [unroll] for (uint bucket = 0; bucket < 3u; ++bucket)
    {
        selected[bucket] = source;
        selected[bucket].MeshFlags &= ~0x120000u;
        selected[bucket].LodThreshold = 1.0;
        if (invalidate_history)
            selected[bucket].MeshFlags |= 0x100000u;
    }
    if (current == target)
        return 1u << current;

    // The incoming page keeps samples below progress and the outgoing page
    // keeps its exact complement, so their union always covers one full cut.
    selected[current].MeshFlags |= 0x20000u;
    selected[current].LodThreshold = progress;
    selected[target].LodThreshold = progress;
    return (1u << current) | (1u << target);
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
    // Test only the on-screen part of edge-crossing bounds (as Unity's
    // occlusion culler does). Against the current HZB that is exact; against
    // the previous HZB a newly revealed part may be missed, and the current
    // depth retest of every rejected candidate restores it.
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

void StaticLodFamilyVisibility(uint owner_bucket, uint view, uint thread_id)
{
    VisibilityRange family_ranges[3];
    LodPage pages[3];
    uint output_begin[3];
    uint running_visible[3] = {0u, 0u, 0u};
    uint running_rejected[3] = {0u, 0u, 0u};
    [unroll] for (uint bucket = 0; bucket < 3u; ++bucket)
    {
        family_ranges[bucket] = Ranges[owner_bucket + bucket];
        pages[bucket] = LoadLodPage(family_ranges[bucket], view);
        output_begin[bucket] = GeometryDrawRecords.Load(
            (family_ranges[bucket].DrawRecordBase + view) * 64u + 20u);
    }
    uint canonical[3];
    [unroll] for (uint bucket = 0u; bucket < 3u; ++bucket)
        canonical[bucket] = CanonicalLodBucket(bucket, pages);
    const uint finest = FinestLodBucket(pages, canonical);

    const VisibilityRange input_range = family_ranges[0];
    const uint epoch = input_range.Reserved ^ LodClock.y;
    const bool check_hlod_leaf =
        (GeometryDrawRecords.Load(input_range.DrawRecordBase * 64u + 28u) & 4u) != 0u;
    const float4x4 view_projection = view == 0u ? ViewProjection : ShadowViewProjection[view - 1u];
    const PreparedFrustum frustum = PrepareFrustum(view_projection, view);
    const PreparedHzb hzb = PrepareHzb(PreviousViewProjection, view == 0u);

    ClearCompactSlot(0u, 6u, thread_id);
    GroupMemoryBarrierWithGroupSync();

    for (uint chunk = 0u, iter = 0u; chunk < input_range.Count;
         chunk += HS_VISIBILITY_GROUP_SIZE, ++iter)
    {
        const uint local = chunk + thread_id;
        bool visible = false;
        bool rejected = false;
        uint selected_mask = 0u;
        StaticDrawRef selected[3];
        [unroll] for (uint bucket = 0; bucket < 3u; ++bucket)
            selected[bucket] = (StaticDrawRef)0;
        if (local < input_range.Count)
        {
            const StaticDrawRef draw = StaticSceneDraws[input_range.Begin + local];
            const InstanceData instance = HsLoadGpuSceneInstance(draw.InstanceIndex);
            float3 center;
            float radius;
            ResolveVisibilitySphere(instance, draw, center, radius);
            // Frustum/HLOD-culled instances produce no command in any bucket,
            // so they skip LOD evaluation and its 64-byte state traffic.
            visible = SphereInPreparedFrustum(center, radius, frustum) &&
                (!check_hlod_leaf ||
                (HsHlodLeafViewMask(draw.InstanceIndex, draw.InstanceGeneration) & (1u << view)) != 0u);
            if (visible)
                selected_mask = ResolveFamilyLod(input_range, view, pages, canonical, finest, epoch,
                    instance, center, radius, draw, selected);
            if (visible && hzb.enabled)
            {
                rejected = SphereOccludedByPreparedHzb(
                    center, radius, PreviousViewProjection, hzb);
                visible = !rejected;
            }
        }
        const uint cur = iter & 3u;
        const uint nxt = (iter + 1u) & 3u;
        ClearCompactSlot(nxt, 6u, thread_id);
        [unroll] for (uint bucket = 0u; bucket < 3u; ++bucket)
        {
            const bool selected_bucket = (selected_mask & (1u << bucket)) != 0u;
            AccumulateCompactMask(cur, bucket, visible && selected_bucket, thread_id);
            if (hzb.enabled)
                AccumulateCompactMask(cur, 3u + bucket, rejected && selected_bucket, thread_id);
        }
        GroupMemoryBarrierWithGroupSync();
        [unroll] for (uint bucket = 0u; bucket < 3u; ++bucket)
        {
            const bool selected_bucket = (selected_mask & (1u << bucket)) != 0u;
            if (visible && selected_bucket)
                VisibleDraws[output_begin[bucket] + running_visible[bucket] +
                    PrefixBitCount(cur, bucket, thread_id)] = selected[bucket];
            running_visible[bucket] += TotalBitCount(cur, bucket);
            if (hzb.enabled)
            {
                if (rejected && selected_bucket)
                    RejectedDraws[output_begin[bucket] + running_rejected[bucket] +
                        PrefixBitCount(cur, 3u + bucket, thread_id)] = selected[bucket];
                running_rejected[bucket] += TotalBitCount(cur, 3u + bucket);
            }
        }
    }
    if (thread_id == 0u)
    {
        // The owner writes all three commands, including unused aliases and
        // empty families. No stale command can survive a changed resident cut.
        [unroll] for (uint bucket = 0; bucket < 3u; ++bucket)
        {
            StoreGeometryArguments(family_ranges[bucket], owner_bucket + bucket,
                view, running_visible[bucket]);
            if (view == 0u &&
                (GeometryDrawRecords.Load(family_ranges[bucket].DrawRecordBase * 64u + 28u) & 4u) != 0u)
            {
                RejectedArgs.Store4((owner_bucket + bucket) * 24u,
                    uint4(0u, family_ranges[bucket].IndexCount,
                        running_rejected[bucket], 0u));
                RejectedArgs.Store2((owner_bucket + bucket) * 24u + 16u,
                    uint2(0u, 0u));
            }
        }
    }
}

[numthreads(HS_VISIBILITY_GROUP_SIZE, 1, 1)]
void StaticVisibilityCS(uint3 group_id : SV_GroupID, uint thread_id : SV_GroupIndex)
{
    const VisibilityRange range = Ranges[group_id.x];
    if ((range.Flags & HsVisibilityEmptySource) != 0u)
    {
        if ((range.Flags & HsVisibilityLodFamily) != 0u)
        {
            if (group_id.x % 3u == 0u && thread_id == 0u)
            {
                [unroll] for (uint bucket = 0; bucket < 3u; ++bucket)
                    ClearEmptyGeometryArguments(Ranges[group_id.x + bucket], group_id.x + bucket, group_id.y);
            }
        }
        else if (thread_id == 0u)
            ClearEmptyGeometryArguments(range, group_id.x, group_id.y);
        return;
    }
    if ((range.Flags & HsVisibilityLodFamily) != 0u)
    {
        // Family input spans are shared; only the first bucket may consume
        // them. This branch and return are uniform across the entire group.
        if (group_id.x % 3u != 0u) return;
        StaticLodFamilyVisibility(group_id.x, group_id.y, thread_id);
        return;
    }
    // Every light cascade owns its own compaction output. Camera visibility
    // cannot reject off-camera geometry that can cast into a light's view.
    const float4x4 view_projection = group_id.y == 0u ? ViewProjection : ShadowViewProjection[group_id.y - 1u];
    const PreparedFrustum frustum = PrepareFrustum(view_projection, group_id.y);
    const PreparedHzb hzb = PrepareHzb(PreviousViewProjection, group_id.y == 0u);
    const bool check_hlod_leaf =
        (GeometryDrawRecords.Load(range.DrawRecordBase * 64u + 28u) & 4u) != 0u;
    const uint output_begin = GeometryDrawRecords.Load(
        (range.DrawRecordBase + group_id.y) * 64u + 20u);
    uint running_visible = 0u;
    uint running_rejected = 0u;

    ClearCompactSlot(0u, 2u, thread_id);
    GroupMemoryBarrierWithGroupSync();

    // One group owns one bucket. Sequential chunks keep the input order stable.
    for (uint chunk = 0u, iter = 0u; chunk < range.Count;
         chunk += HS_VISIBILITY_GROUP_SIZE, ++iter)
    {
        const uint local = chunk + thread_id;
        bool visible = false;
        bool rejected = false;
        StaticDrawRef draw = (StaticDrawRef)0;
        if (local < range.Count)
        {
            draw = StaticSceneDraws[range.Begin + local];
            // Qualified bounds without allocated skin have no package consumer.
            if ((draw.MeshFlags & 0x440000u) != 0x400000u)
            {
                const InstanceData instance = HsLoadGpuSceneInstance(draw.InstanceIndex);
                float3 center;
                float radius;
                ResolveVisibilitySphere(instance, draw, center, radius);
                visible = SphereInPreparedFrustum(center, radius, frustum) &&
                    (!check_hlod_leaf ||
                    (HsHlodLeafViewMask(draw.InstanceIndex, draw.InstanceGeneration) & (1u << group_id.y)) != 0u);
                if (visible && hzb.enabled)
                {
                    rejected = SphereOccludedByPreparedHzb(
                        center, radius, PreviousViewProjection, hzb);
                    visible = !rejected;
                }
            }
        }
        const uint cur = iter & 3u;
        const uint nxt = (iter + 1u) & 3u;
        ClearCompactSlot(nxt, 2u, thread_id);
        AccumulateCompactMask(cur, 0u, visible, thread_id);
        if (hzb.enabled)
            AccumulateCompactMask(cur, 1u, rejected, thread_id);
        GroupMemoryBarrierWithGroupSync();
        if (visible)
            VisibleDraws[output_begin + running_visible +
                PrefixBitCount(cur, 0u, thread_id)] = draw;
        running_visible += TotalBitCount(cur, 0u);
        if (hzb.enabled)
        {
            if (rejected)
                RejectedDraws[output_begin + running_rejected +
                    PrefixBitCount(cur, 1u, thread_id)] = draw;
            running_rejected += TotalBitCount(cur, 1u);
        }
    }
    if (thread_id == 0)
    {
        StoreGeometryArguments(range, group_id.x, group_id.y, running_visible);
        if (group_id.y == 0)
        {
            if (check_hlod_leaf)
            {
                // Retest candidates keep their count at byte 8, independent
                // of the native command type chosen for the raster output.
                RejectedArgs.Store4(group_id.x * 24u,
                    uint4(0u, range.IndexCount, running_rejected, 0u));
                RejectedArgs.Store2(group_id.x * 24u + 16u, uint2(0u, 0u));
            }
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
            // Phase 1 rejected only candidates that already passed this
            // frame's camera frustum and HLOD leaf mask; only depth is new.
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
