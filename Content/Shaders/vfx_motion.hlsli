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

VfxEmitterOutput VfxHiddenElement()
{
    VfxEmitterOutput output = (VfxEmitterOutput)0;
    output.Position = float4(2, 2, 2, 1);
    return output;
}

VfxEmitterOutput VfxEmitterVS(uint vertex_id : SV_VertexID, uint index : SV_InstanceID)
{
    static const float2 corners[6] = {float2(-1, -1), float2(-1, 1), float2(1, 1), float2(-1, -1), float2(1, 1), float2(1, -1)};
    const VfxEmitter e = VfxEmitters[PassValue];
    const float2 corner = corners[vertex_id];
    const float3 origin = e.origin, axis = e.axis;
    const float age = e.age, lifetime = e.lifetime;
    const uint motion = e.behavior;
    float4 random = VfxRandom4(e.seed, index);
    VfxEmitterOutput output = (VfxEmitterOutput)0;
    output.Local.xy = corner;
    output.Random = random;
    float3 world;

    if (motion == VfxMotionPathRibbon)
    {
        const float3 ray = e.end - origin;
        const float reach = length(ray);
        if (reach < 0.05) return VfxHiddenElement();
        const float3 direction = ray / reach;
        const float along = reach * (index + corner.x * 0.5 + 0.5) / e.count;
        const float passed = max(age - along / e.motion.x, 0.0);
        const float x = passed / lifetime;
        const float spread = 1.0 - pow(1.0 - saturate(x), 3.0);
        float3 side, lift;
        VfxAxisBasis(direction, side, lift);
        const float angle = along * e.motion.y + e.motion.z + passed * 3.0;
        const float helix = e.turbulence * (0.25 + 0.75 * spread);
        world = origin + direction * along + (side * cos(angle) + lift * sin(angle)) * helix;
        const float3 tangent = normalize(direction + (lift * cos(angle) - side * sin(angle)) * helix * e.motion.y);
        const float3 across = normalize(cross(tangent, CameraTime.xyz - world));
        const float caps = smoothstep(0.0, max(e.motion.w, 0.01), along) *
            smoothstep(0.0, max(e.motion.w * 0.5, 0.01), reach - along + (age - reach / e.motion.x) * e.motion.x);
        world += across * corner.y * lerp(e.size_start, e.size_end, spread) * lerp(0.15, 1.0, caps);
        output.Local = float4(caps, corner.y, along, x);
        output.Random = VfxRandom4(e.seed, 0);
    }
    else if (motion == VfxMotionGround)
    {
        const float x = age / lifetime;
        if (x >= 1.0) return VfxHiddenElement();
        const uint cells = max((uint)round(sqrt((float)e.count)), 1u);
        const float2 cell = float2(index % cells, index / cells);
        const float2 p = (cell + corner * 0.5 + 0.5) / cells * 2.0 - 1.0;
        const float half_length = lerp(e.size_start, e.size_end, 1.0 - pow(1.0 - x, 3.0));
        const float2 forward = normalize(axis.xz + float2(0, 0.00001));
        const float2 right = float2(forward.y, -forward.x);
        world = origin;
        world.xz += forward * p.x * half_length + right * p.y * half_length * e.motion.x;
        float terrain;
        if (HsTrySampleMeadowGroundHeight(world.xz, terrain)) world.y = terrain;
        world.y += 0.05;
        output.Local = float4(p, half_length, x);
        output.Random = VfxRandom4(e.seed, 0);
    }
    else if (motion == VfxMotionBillboard || motion == VfxMotionAxisPlane)
    {
        const float x = age / lifetime;
        if (x < 0.0 || x >= 1.0) return VfxHiddenElement();
        if (motion == VfxMotionBillboard && e.motion.y > 0.0)
            output.Random = random = VfxRandom4(e.seed + (uint)(age * e.motion.y + index * 0.37) * 977u, index);
        const float half_size = lerp(e.size_start, e.size_end, 1.0 - pow(1.0 - x, 3.0)) * (e.count > 1 ? 0.55 + 0.9 * random.w : 1.0);
        float3 side, lift;
        world = origin;
        if (motion == VfxMotionAxisPlane)
        {
            VfxAxisBasis(axis, side, lift);
            world += axis * e.motion.x * age;
        }
        else if (e.motion.x > 0.0)
        {
            side = axis * e.motion.x;
            lift = normalize(cross(axis, CameraTime.xyz - origin));
        }
        else
        {
            const float angle = e.material == VfxMaterialGlyph ? 0.0 : random.x * 6.2831853 + e.motion.w * age;
            side = LodViewRight.xyz * cos(angle) + LodViewUp.xyz * sin(angle);
            lift = LodViewUp.xyz * cos(angle) - LodViewRight.xyz * sin(angle);
            const float3 scatter = normalize(random.xyz * 2.0 - 1.0 + 0.0001);
            world += scatter * (e.radius + e.motion.z * age);
        }
        world += (side * corner.x + lift * corner.y) * half_size;
        output.Local.w = x;
    }
    else
    {
        const float4 random2 = VfxRandom4(e.seed ^ 0x5bd1e995u, index);
        float life = lifetime * (0.45 + 0.55 * random2.w);
        float t = age;
        if (motion == VfxMotionFall)
        {
            life = lifetime;
            const float since = age - random2.z * e.motion.y;
            t = e.motion.x > 0.0 && since > 0.0 ? fmod(since, e.motion.x) : since;
        }
        else if (motion == VfxMotionGather || motion == VfxMotionRise)
        {
            const float cycle = age / life + random2.z;
            t = frac(cycle) * life;
            if (age < t) return VfxHiddenElement();
        }
        else if (motion == VfxMotionPathScatter)
        {
            const float along = random.x * e.motion.w;
            if (along > length(e.end - origin)) return VfxHiddenElement();
            t = age - along / e.motion.x;
        }
        if (t < 0.0 || t >= life) return VfxHiddenElement();
        const float x = t / life;
        const float half_size = lerp(e.size_start, e.size_end, 1.0 - (1.0 - x) * (1.0 - x)) * (0.55 + 0.9 * random.w);
        const float3 head = VfxElementPosition(e, index, random, random2, t, life);
        if (e.stretch_seconds > 0.0)
        {
            const float3 tail = VfxElementPosition(e, index, random, random2, max(t - e.stretch_seconds, 0.0), life);
            const float3 streak = head - tail;
            const float extent = length(streak);
            const float3 along = extent > 0.0001 ? streak / extent : axis;
            const float3 across = normalize(cross(along, CameraTime.xyz - head) + LodViewRight.xyz * 0.00001);
            world = (head + tail) * 0.5 + along * corner.x * (extent * 0.5 + half_size) + across * corner.y * half_size;
        }
        else
        {
            const float angle = e.material == VfxMaterialGlyph ? 0.0 : random.x * 6.2831853 + (random2.x - 0.5) * 2.4 * t;
            world = head + (LodViewRight.xyz * (corner.x * cos(angle) - corner.y * sin(angle)) +
                LodViewUp.xyz * (corner.x * sin(angle) + corner.y * cos(angle))) * half_size;
        }
        // What falls is as bright on the ground as it was in the air.
        output.Local.w = motion == VfxMotionFall ? min(x, 0.2) : x;
    }
    output.World = world;
    output.Position = mul(float4(world, 1.0), ViewProjection);
    return output;
}
#endif
