#ifndef HS_VFX_MOTION_HLSLI
#define HS_VFX_MOTION_HLSLI
#include "vfx_element.hlsli"

void VfxAxisBasis(float3 axis, out float3 side, out float3 lift)
{
    side = normalize(cross(abs(axis.y) > 0.95 ? float3(1, 0, 0) : float3(0, 1, 0), axis));
    lift = cross(axis, side);
}

float VfxDragTravel(float speed, float drag, float t)
{
    return drag > 0.01 ? speed * (1.0 - exp(-drag * t)) / drag : speed * t;
}

float3 VfxTurbulence(float4 random, float t)
{
    const float3 phase = random.xyz * 40.0;
    return float3(sin(t * 7.1 + phase.x) + 0.5 * sin(t * 15.7 + phase.y),
                  0.7 * sin(t * 6.3 + phase.z) + 0.4 * sin(t * 13.1 + phase.x),
                  sin(t * 8.3 + phase.y) + 0.5 * sin(t * 17.9 + phase.z)) * smoothstep(0.0, 0.25, t);
}

// Position of one free element at its own age t. Returned for two ages to derive the streak.
float3 VfxElementPosition(VfxEmitter e, uint index, float4 random, float4 random2, float t, float life)
{
    const float3 origin = e.origin, axis = e.axis;
    const float radius = e.radius, turbulence = e.turbulence;
    float3 side, lift;
    VfxAxisBasis(axis, side, lift);
    const float azimuth = random.z * 6.2831853;
    if (e.behavior == VfxMotionBurst)
    {
        const float cone = e.motion.y * sqrt(random.y);
        const float3 direction = axis * cos(cone) + (side * cos(azimuth) + lift * sin(azimuth)) * sin(cone);
        const float travel = VfxDragTravel(e.motion.x * (0.35 + 0.65 * random2.x), e.motion.z, t);
        float3 position = origin + direction * (radius * random2.y + travel) + VfxTurbulence(random2, t) * turbulence;
        position.y -= 0.5 * e.motion.w * t * t;
        position.y = max(position.y, e.end.y + 0.03);
        return position;
    }
    if (e.behavior == VfxMotionGather)
    {
        const float phase = saturate(t / life);
        const float reach = radius * (0.55 + 0.45 * random2.x) * (1.0 - phase * phase * (1.7 - 0.7 * phase));
        const float height = (random.y * 2.0 - 1.0) * (1.0 - e.motion.y);
        const float ring = sqrt(saturate(1.0 - height * height));
        const float angle = azimuth + e.motion.x * 6.2831853 * phase * phase;
        const float3 direction = axis * height + (side * cos(angle) + lift * sin(angle)) * ring;
        return origin + direction * reach + VfxTurbulence(random2, phase) * turbulence * (1.0 - phase);
    }
    if (e.behavior == VfxMotionRise)
    {
        const float angle = azimuth + e.motion.y * t;
        const float reach = radius * sqrt(random.y) + e.motion.w * t;
        return origin + (side * cos(angle) + lift * sin(angle)) * reach +
            axis * VfxDragTravel(e.motion.x * (0.5 + 0.8 * random2.x), e.motion.z, t) + VfxTurbulence(random2, t) * turbulence;
    }
    if (e.behavior == VfxMotionFall)
    {
        const float left = (origin.y - e.end.y) * (1.0 - t / life);
        const float2 spot = float2(cos(azimuth), sin(azimuth)) * radius * sqrt(random.y);
        return float3(origin.x + spot.x - axis.x * left * 0.3, e.end.y + left, origin.z + spot.y - axis.z * left * 0.3);
    }
    if (e.behavior == VfxMotionPathScatter)
    {
        const float3 ray = e.end - origin;
        const float along = random.x * e.motion.w;
        const float3 out_direction = side * cos(azimuth) + lift * sin(azimuth);
        const float drift = VfxDragTravel(1.0, 3.5, t);
        return origin + normalize(ray + axis * 0.0001) * (along + e.motion.z * drift * random2.x) +
            out_direction * (radius * random2.y + e.motion.y * drift * (0.3 + random2.z)) +
            VfxTurbulence(random2, t) * turbulence;
    }
    const float3 forward = normalize(float3(axis.x, 0.0, axis.z) + float3(0.0, 0.0, 0.00001));
    const float turn = (random.z * 2.0 - 1.0) * e.motion.y;
    const float3 direction = float3(forward.x * cos(turn) + forward.z * sin(turn), 0.0, forward.z * cos(turn) - forward.x * sin(turn));
    float3 position = origin + direction * (radius * (0.4 + 0.6 * random.y) +
        VfxDragTravel(e.motion.x * (0.35 + 0.65 * random2.x), e.motion.z, t)) + VfxTurbulence(random2, t) * turbulence;
    position.y = origin.y + 0.1 + VfxDragTravel(e.motion.w * (0.2 + 0.8 * random2.z), 2.0, t);
    return position;
}

// One element as a quad: what its four corners share. A ribbon segment or a ground cell bends, so
// those two leave the shape to VfxPlaceEdge.
struct VfxElement
{
    bool alive;
    float3 center; // Where a free element is.
    float3 middle, along, across;
    float4 random;
    float x; // Element age in [0, 1].
};

VfxElement VfxPlaceElement(VfxEmitter e, uint index)
{
    const float3 origin = e.origin, axis = e.axis;
    const float age = e.age, lifetime = e.lifetime;
    const uint motion = e.behavior;
    const float4 random = VfxRandom4(e.seed, index);
    VfxElement element = (VfxElement)0;
    element.center = element.middle = origin;
    element.random = random;
    element.x = age / lifetime;

    if (motion == VfxMotionPathRibbon)
    {
        const float reach = length(e.end - origin);
        // The far end of a segment is its youngest.
        element.alive = reach >= 0.05 && age - reach * (index + 1.0) / e.count / e.motion.x < lifetime;
        element.random = VfxRandom4(e.seed, 0);
    }
    else if (motion == VfxMotionGround)
    {
        element.alive = element.x < 1.0;
        element.random = VfxRandom4(e.seed, 0);
    }
    else if (motion == VfxMotionBillboard || motion == VfxMotionAxisPlane)
    {
        element.alive = element.x >= 0.0 && element.x < 1.0;
        if (motion == VfxMotionBillboard && e.motion.y > 0.0)
            element.random = VfxRandom4(e.seed + (uint)(age * e.motion.y + index * 0.37) * 977u, index);
        const float half_size = lerp(e.size_start, e.size_end, 1.0 - pow(1.0 - element.x, 3.0)) *
            (e.count > 1 ? 0.55 + 0.9 * element.random.w : 1.0);
        float3 side, lift;
        if (motion == VfxMotionAxisPlane)
        {
            VfxAxisBasis(axis, side, lift);
            element.middle += axis * e.motion.x * age;
        }
        else if (e.motion.x > 0.0)
        {
            side = axis * e.motion.x;
            lift = normalize(cross(axis, CameraTime.xyz - origin));
        }
        else
        {
            const float angle = e.material == VfxMaterialGlyph ? 0.0 : element.random.x * 6.2831853 + e.motion.w * age;
            side = LodViewRight.xyz * cos(angle) + LodViewUp.xyz * sin(angle);
            lift = LodViewUp.xyz * cos(angle) - LodViewRight.xyz * sin(angle);
            const float3 scatter = normalize(element.random.xyz * 2.0 - 1.0 + 0.0001);
            element.middle += scatter * (e.radius + e.motion.z * age);
        }
        element.along = side * half_size;
        element.across = lift * half_size;
    }
    else
    {
        const float4 random2 = VfxRandom4(e.seed ^ 0x5bd1e995u, index);
        float life = lifetime * (0.45 + 0.55 * random2.w);
        float t = age;
        bool born = true;
        if (motion == VfxMotionFall)
        {
            life = lifetime;
            const float since = age - random2.z * e.motion.y;
            t = e.motion.x > 0.0 && since > 0.0 ? fmod(since, e.motion.x) : since;
        }
        else if (motion == VfxMotionGather || motion == VfxMotionRise)
        {
            t = frac(age / life + random2.z) * life;
            born = age >= t;
        }
        else if (motion == VfxMotionPathScatter)
        {
            const float along = random.x * e.motion.w;
            born = along <= length(e.end - origin);
            t = age - along / e.motion.x;
        }
        element.alive = born && t >= 0.0 && t < life;
        if (!element.alive) return element;
        const float x = t / life;
        const float half_size = lerp(e.size_start, e.size_end, 1.0 - (1.0 - x) * (1.0 - x)) * (0.55 + 0.9 * random.w);
        const float3 head = element.center = VfxElementPosition(e, index, random, random2, t, life);
        if (e.stretch_seconds > 0.0)
        {
            const float3 tail = VfxElementPosition(e, index, random, random2, max(t - e.stretch_seconds, 0.0), life);
            const float3 streak = head - tail;
            const float extent = length(streak);
            const float3 along = extent > 0.0001 ? streak / extent : axis;
            element.middle = (head + tail) * 0.5;
            element.along = along * (extent * 0.5 + half_size);
            element.across = normalize(cross(along, CameraTime.xyz - head) + LodViewRight.xyz * 0.00001) * half_size;
        }
        else
        {
            const float angle = e.material == VfxMaterialGlyph ? 0.0 : random.x * 6.2831853 + (random2.x - 0.5) * 2.4 * t;
            element.middle = head;
            element.along = (LodViewRight.xyz * cos(angle) + LodViewUp.xyz * sin(angle)) * half_size;
            element.across = (LodViewUp.xyz * cos(angle) - LodViewRight.xyz * sin(angle)) * half_size;
        }
        // What falls is as bright on the ground as it was in the air.
        element.x = motion == VfxMotionFall ? min(x, 0.2) : x;
    }
    return element;
}

// The two corners at one end of an element, along = -1 or 1: middle -+ across, and local -+ local_across in y.
struct VfxEdge
{
    float3 middle, across;
    float4 local;
    float local_across;
};

VfxEdge VfxPlaceEdge(VfxEmitter e, uint index, VfxElement element, float end)
{
    VfxEdge edge;
    if (e.behavior == VfxMotionPathRibbon)
    {
        const float3 ray = e.end - e.origin;
        const float reach = length(ray);
        const float3 direction = ray / reach;
        const float along = reach * (index + end * 0.5 + 0.5) / e.count;
        const float passed = max(e.age - along / e.motion.x, 0.0);
        const float x = passed / e.lifetime;
        const float spread = 1.0 - pow(1.0 - saturate(x), 3.0);
        float3 side, lift;
        VfxAxisBasis(direction, side, lift);
        const float angle = along * e.motion.y + e.motion.z + passed * 3.0;
        const float helix = e.turbulence * (0.25 + 0.75 * spread);
        edge.middle = e.origin + direction * along + (side * cos(angle) + lift * sin(angle)) * helix;
        const float3 tangent = normalize(direction + (lift * cos(angle) - side * sin(angle)) * helix * e.motion.y);
        const float caps = smoothstep(0.0, max(e.motion.w, 0.01), along) *
            smoothstep(0.0, max(e.motion.w * 0.5, 0.01), reach - along + (e.age - reach / e.motion.x) * e.motion.x);
        edge.across = normalize(cross(tangent, CameraTime.xyz - edge.middle)) *
            (lerp(e.size_start, e.size_end, spread) * lerp(0.15, 1.0, caps));
        edge.local = float4(caps, 0.0, along, x);
        edge.local_across = 1.0;
    }
    else if (e.behavior == VfxMotionGround)
    {
        const uint cells = max((uint)round(sqrt((float)e.count)), 1u);
        const float2 p = (float2(index % cells, index / cells) + float2(end * 0.5 + 0.5, 0.5)) / cells * 2.0 - 1.0;
        const float half_length = lerp(e.size_start, e.size_end, 1.0 - pow(1.0 - element.x, 3.0));
        const float2 forward = normalize(e.axis.xz + float2(0, 0.00001));
        const float2 right = float2(forward.y, -forward.x) * (half_length * e.motion.x);
        const float2 middle = forward * (p.x * half_length) + right * p.y;
        edge.middle = e.origin + float3(middle.x, 0.0, middle.y);
        edge.across = float3(right.x, 0.0, right.y) / cells;
        edge.local = float4(p, half_length, element.x);
        edge.local_across = 1.0 / cells;
    }
    else
    {
        edge.middle = element.middle + element.along * end;
        edge.across = element.across;
        edge.local = float4(end, 0.0, 0.0, element.x);
        edge.local_across = 1.0;
    }
    return edge;
}

VfxEmitterOutput VfxPlaceCorner(VfxEmitter e, uint emitter, float4 random, VfxEdge edge, float side)
{
    VfxEmitterOutput output;
    float3 world = edge.middle + edge.across * side;
    if (e.behavior == VfxMotionGround)
    {
        float terrain;
        if (HsTrySampleMeadowGroundHeight(world.xz, terrain)) world.y = terrain;
        world.y += 0.05;
    }
    output.Local = edge.local;
    output.Local.y += edge.local_across * side;
    output.Random = random;
    output.Emitter = emitter;
    output.World = world;
    output.Position = mul(float4(world, 1.0), ViewProjection);
    if (VfxLiesOnGround(e.material))
    {
        const float4 lifted = mul(float4(world - CameraForwardSoftness.xyz * (kVfxGrassCover + 0.3), 1.0), ViewProjection);
        if (lifted.w > 0.1) output.Position.z = min(lifted.z / lifted.w, 1.0) * output.Position.w;
    }
    output.Transmittance = HsFogPrefix(world, (output.Position.xy / output.Position.w * float2(0.5, -0.5) + 0.5) * ScreenSize.xy).transmittance;
    return output;
}

VfxEmitterOutput VfxPlain(VfxEmitterOutput corner, float3 center) { return corner; }

// Smoke is lit at its vertices, halfway out, where most of its density lies.
VfxSmokeOutput VfxLitSmoke(VfxEmitterOutput corner, float3 center)
{
    VfxSmokeOutput output;
    output.element = corner;
    output.light = HsLightListSixWay(lerp(center, corner.World, 0.5), LodViewRight.xyz, LodViewUp.xyz,
        LodViewForward.xyz, HsLightAllMask, false);
    return output;
}

// Four-vertex strips, one emitter per draw, for devices without mesh shaders.
VfxEmitterOutput VfxStripCorner(uint vertex_id, uint index, out VfxElement element)
{
    const VfxEmitter e = VfxEmitters[PassValue];
    element = VfxPlaceElement(e, index);
    if (!element.alive)
    {
        VfxEmitterOutput hidden = (VfxEmitterOutput)0;
        hidden.Position = float4(2, 2, 2, 1);
        return hidden;
    }
    const VfxEdge edge = VfxPlaceEdge(e, index, element, vertex_id < 2u ? -1.0 : 1.0);
    return VfxPlaceCorner(e, PassValue, element.random, edge, (vertex_id & 1u) != 0u ? -1.0 : 1.0);
}

VfxEmitterOutput VfxEmitterVS(uint vertex_id : SV_VertexID, uint index : SV_InstanceID)
{
    VfxElement element;
    return VfxStripCorner(vertex_id, index, element);
}

VfxSmokeOutput VfxSmokeVS(uint vertex_id : SV_VertexID, uint index : SV_InstanceID)
{
    VfxElement element;
    const VfxEmitterOutput corner = VfxStripCorner(vertex_id, index, element);
    if (element.alive) return VfxLitSmoke(corner, element.center);
    VfxSmokeOutput hidden = (VfxSmokeOutput)0;
    hidden.element = corner;
    return hidden;
}

// Mesh shaders place an element once for its four corners and drop the ones that draw nothing.
struct VfxElementBatch { uint emitter, first_element, count; };
StructuredBuffer<VfxElementBatch> VfxElementBatches : register(t29, space3);

struct VfxQuadCull { bool hidden : SV_CullPrimitive; };

// Whether the box around a quad misses the view or falls between pixel centres.
bool VfxCoversNoPixel(float4 a, float4 b, float4 c, float4 d)
{
    if (min(min(a.w, b.w), min(c.w, d.w)) <= 0.0) return max(max(a.w, b.w), max(c.w, d.w)) <= 0.0;
    const float2 pa = a.xy / a.w, pb = b.xy / b.w, pc = c.xy / c.w, pd = d.xy / d.w;
    const float2 low = min(min(pa, pb), min(pc, pd)), high = max(max(pa, pb), max(pc, pd));
    if (any(high < -1.0) || any(low > 1.0)) return true;
    return any(round(low * 0.5 * ScreenSize.xy - 0.01) == round(high * 0.5 * ScreenSize.xy + 0.01));
}

groupshared uint VfxAliveLanes;

#define HS_VFX_ELEMENT_MESH(NAME, OUTPUT, FINISH, POSITION) \
[outputtopology("triangle")] \
[numthreads(HS_VFX_BATCH_ELEMENTS, 1, 1)] \
void NAME(uint3 group : SV_GroupID, uint lane : SV_GroupIndex, \
    out vertices OUTPUT vertices[HS_VFX_BATCH_ELEMENTS * 4], \
    out indices uint3 triangles[HS_VFX_BATCH_ELEMENTS * 2], \
    out primitives VfxQuadCull quads[HS_VFX_BATCH_ELEMENTS * 2]) \
{ \
    const VfxElementBatch batch = VfxElementBatches[PassValue + group.x + group.y * HS_VFX_DISPATCH_WIDTH]; \
    if (lane == 0u) VfxAliveLanes = 0u; \
    GroupMemoryBarrierWithGroupSync(); \
    uint emitter = batch.emitter, index = batch.first_element + lane; \
    VfxEmitter e = (VfxEmitter)0; \
    VfxElement element = (VfxElement)0; \
    if (lane < batch.count) \
    { \
        for (uint count = VfxEmitters[emitter].count; index >= count; count = VfxEmitters[emitter].count) \
        { \
            index -= count; \
            ++emitter; \
        } \
        e = VfxEmitters[emitter]; \
        element = VfxPlaceElement(e, index); \
        if (element.alive) InterlockedOr(VfxAliveLanes, 1u << lane); \
    } \
    GroupMemoryBarrierWithGroupSync(); \
    const uint alive = countbits(VfxAliveLanes); \
    SetMeshOutputCounts(alive * 4u, alive * 2u); \
    if (!element.alive) return; \
    const uint slot = countbits(VfxAliveLanes & ((1u << lane) - 1u)); \
    const VfxEdge first = VfxPlaceEdge(e, index, element, -1.0), last = VfxPlaceEdge(e, index, element, 1.0); \
    const OUTPUT v0 = FINISH(VfxPlaceCorner(e, emitter, element.random, first, 1.0), element.center); \
    const OUTPUT v1 = FINISH(VfxPlaceCorner(e, emitter, element.random, first, -1.0), element.center); \
    const OUTPUT v2 = FINISH(VfxPlaceCorner(e, emitter, element.random, last, 1.0), element.center); \
    const OUTPUT v3 = FINISH(VfxPlaceCorner(e, emitter, element.random, last, -1.0), element.center); \
    vertices[slot * 4u] = v0; \
    vertices[slot * 4u + 1u] = v1; \
    vertices[slot * 4u + 2u] = v2; \
    vertices[slot * 4u + 3u] = v3; \
    triangles[slot * 2u] = slot * 4u + uint3(0, 1, 2); \
    triangles[slot * 2u + 1u] = slot * 4u + uint3(2, 1, 3); \
    const bool hidden = VfxCoversNoPixel(v0.POSITION, v1.POSITION, v2.POSITION, v3.POSITION); \
    quads[slot * 2u].hidden = hidden; \
    quads[slot * 2u + 1u].hidden = hidden; \
}
#if __SHADER_STAGE_MESH
HS_VFX_ELEMENT_MESH(VfxEmitterMS, VfxEmitterOutput, VfxPlain, Position)
HS_VFX_ELEMENT_MESH(VfxSmokeMS, VfxSmokeOutput, VfxLitSmoke, element.Position)
#endif
#endif
