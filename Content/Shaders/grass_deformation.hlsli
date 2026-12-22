#ifndef HS_GRASS_DEFORMATION_HLSLI
#define HS_GRASS_DEFORMATION_HLSLI

#include "contact_map.hlsli"
#include "grass_plant_abi.hlsli"

ByteAddressBuffer ContactMap : register(t31, space3);

uint HsGrassCandidateMask(float2 world, uint bender_count, float4 grid, uint4 masks[16])
{
    const uint count = min(bender_count, 32u);
    const uint all_benders = count == 32u ? 0xffffffffu : ((1u << count) - 1u);
    if (count <= 3u || grid.w < 0.5) return all_benders;
    precise float2 cell = (world - grid.xy) * grid.z;
    if (any(cell < -1e-3) || any(cell > 8.001)) return 0u;
    const uint2 index = uint2(clamp(cell, 0.0, 7.0));
    const uint flat = index.y * 8u + index.x;
    return masks[flat >> 2u][flat & 3u];
}

struct HsGrassDeformation
{
    float3 position;
    float3 dx;
    float3 dy;
    float3 dz;
};

struct HsGrassPressSample
{
    float2 lean, previous_lean, touch;
};

float2 HsBushPush(uint4 stored, int2 cell, float age_shift)
{
    const float age = max(0.0, HsContactAge(stored.w, cell, 9, ContactStep.z) - age_shift);
    return HsUnpackLean(stored.z) * (exp(-4.0 * age) * cos(9.0 * age));
}

HsGrassPressSample HsSampleGrassPress(float2 world, bool bush)
{
    HsGrassPressSample result = (HsGrassPressSample)0;
    if (ContactWindow.z == 0) return result;
    const float2 position = world / kGrassCellMetres - 0.5;
    const int2 cell = int2(floor(position));
    const int2 offset = abs(cell - ContactWindow.xy);
    const float edge = saturate((kGrassEdge / 2 - 2 - max(offset.x, offset.y)) / 20.0);
    if (edge <= 0.0) return result;
    const float2 f = position - float2(cell);
    const int2 cell_b = cell + int2(1, 0), cell_c = cell + int2(0, 1), cell_d = cell + int2(1, 1);
    const uint4 a = ContactMap.Load4(HsGrassAddress(cell)), b = ContactMap.Load4(HsGrassAddress(cell_b));
    const uint4 c = ContactMap.Load4(HsGrassAddress(cell_c)), d = ContactMap.Load4(HsGrassAddress(cell_d));
    if (all((a.xyz | b.xyz | c.xyz | d.xyz) == 0u)) return result;
    if (bush)
    {
        result.lean = edge * lerp(lerp(HsBushPush(a, cell, 0.0), HsBushPush(b, cell_b, 0.0), f.x),
                                  lerp(HsBushPush(c, cell_c, 0.0), HsBushPush(d, cell_d, 0.0), f.x), f.y);
        result.previous_lean = edge * lerp(lerp(HsBushPush(a, cell, ContactStep.w), HsBushPush(b, cell_b, ContactStep.w), f.x),
                                           lerp(HsBushPush(c, cell_c, ContactStep.w), HsBushPush(d, cell_d, ContactStep.w), f.x), f.y);
        return result;
    }
    const float2 la = HsUnpackLean(a.x), lb = HsUnpackLean(b.x), lc = HsUnpackLean(c.x), ld = HsUnpackLean(d.x);
    result.lean = edge * lerp(lerp(la, lb, f.x), lerp(lc, ld, f.x), f.y);
    result.previous_lean = edge * lerp(lerp(HsUnpackLean(a.y), HsUnpackLean(b.y), f.x),
                                       lerp(HsUnpackLean(c.y), HsUnpackLean(d.y), f.x), f.y);
    result.touch = edge * lerp(lerp(HsUnpackLean(a.z), HsUnpackLean(b.z), f.x),
                               lerp(HsUnpackLean(c.z), HsUnpackLean(d.z), f.x), f.y);
    return result;
}

float4 HsGrassPlant(uint4 stored, float2 world, float3 instance_position, float3 scale, float sine_yaw, float cosine_yaw)
{
    if (stored.x == 0u) return world.xyxy;
    const float4 local = float4(GrassPlantMetres(stored.x), GrassPlantMetres(stored.y), GrassPlantMetres(stored.z),
        GrassPlantMetres(stored.w)) * scale.xzxz;
    return instance_position.xzxz + local.xyzw * cosine_yaw + local.yxwz * float4(sine_yaw, -sine_yaw, sine_yaw, -sine_yaw);
}

float3 HsLodMorph(float3 position, uint mesh, float4 bone_weights, float threshold)
{
    const float progress = 1.0 - threshold;
    if (progress <= 0.0 || mesh != HS_MESH_GRASS || bone_weights.x + bone_weights.y <= 0.0) return position;
    return position + float3(LodMorphMetres(bone_weights.y), LodMorphMetres(bone_weights.z),
        LodMorphMetres(bone_weights.w)) * progress;
}

// Canopies are rigid, so their unused skinning weight carries the baked sky occlusion.
float HsCanopySkyOcclusion(float4 bone_weights) { return bone_weights.x; }

float2 HsGrassBladeAxis(float3 local_tangent, float3 scale, float sine_yaw, float cosine_yaw)
{
    const float2 t = local_tangent.xz * scale.xz;
    return float2(t.x * cosine_yaw + t.y * sine_yaw, -t.x * sine_yaw + t.y * cosine_yaw);
}

static const float2 kWindDirection = float2(0.819, 0.573);
static const float kGustFrontRadiansPerMetre = 0.26;
static const float kGustFrontMetresPerSecond = 1.05 / kGustFrontRadiansPerMetre;
static const float2 kGustFront = kGustFrontRadiansPerMetre * kWindDirection;
static const float2 kGustCross = 0.11 * float2(0.996, 0.087);

HsGrassDeformation HsDeformGrass(float3 world, float4 plant, float local_height,
    float height_scale, float3 patch_yaw, float2 blade_axis, float time, float4 benders[32],
    uint bender_count, float4 grid, uint4 masks[16], HsGrassPressSample press, bool bush, bool evaluate_frame)
{
    HsGrassDeformation result;
    result.position = world;
    result.dx = float3(1, 0, 0);
    result.dy = float3(0, 1, 0);
    result.dz = float3(0, 0, 1);
    if (local_height <= 0.0) return result;
    const float height = saturate(local_height);
    const float blade_height = max(0.0, local_height * height_scale);
    float2 lean = bush ? press.lean : 0.0;
    const float touch = length(press.touch);
    if (!bush && touch > 0.001) lean = press.lean * (saturate(1.0 - 0.4 * (1.0 - touch) / max(height_scale, 0.05)) / touch);
    uint candidates = HsGrassCandidateMask(plant.xy, bender_count, grid, masks) & ~1u;
    while (candidates != 0u)
    {
        const uint index = firstbitlow(candidates);
        candidates &= candidates - 1u;
        const float inverse_radius = rcp(benders[index].w);
        const float2 offset = (plant.xy - benders[index].xz) * inverse_radius;
        const float distance_sq = dot(offset, offset);
        if (distance_sq >= 1.0) continue;
        const float pressure = 0.3 * saturate(2.45 * (1.0 - distance_sq));
        lean += offset * (pressure * rsqrt(max(distance_sq, 0.06)));
    }
    const float lean_length = length(lean);
    if (lean_length > 1.0) lean /= lean_length;
    const float flatness = bush ? 0.0 : dot(lean, lean);
    const float2 along = plant.xy - plant.zw;
    if (flatness > 0.0 && dot(along, along) > 1e-4)
    {
        float s, c;
        sincos(0.85 * flatness * atan2(along.x * lean.y - along.y * lean.x, dot(along, lean)), s, c);
        const float2 offset = world.xz - plant.zw;
        world.xz = plant.zw + float2(offset.x * c - offset.y * s, offset.x * s + offset.y * c);
        result.dx = float3(c, 0, s);
        result.dz = float3(-s, 0, c);
    }
    const float axis_length = dot(blade_axis, blade_axis);
    float2 across = float2(cos(patch_yaw.z), -sin(patch_yaw.z));
    if (axis_length > 1e-8) across = blade_axis * rsqrt(axis_length);
    const float front = time * (kGustFrontRadiansPerMetre * kGustFrontMetresPerSecond) - dot(world.xz, kGustFront);
    const float cross_front = time * 0.47 - dot(world.xz, kGustCross);
    const float gust = 0.5 + 0.25 * (sin(front) + sin(cross_front));
    const uint clump = asuint(patch_yaw.x * 37.0) * 747796405u ^ asuint(patch_yaw.y * 53.0) * 2891336453u;
    const float lag = (clump & 0xffffu) * (1.2 / 65535.0);
    const float facing = abs(across.x * kWindDirection.y - across.y * kWindDirection.x);
    const float catch_wind = lerp(0.75, 1.1, facing);
    const float bob = sin(time * 2.6 - dot(plant.zw, float2(1.31, 0.52)) - lag);
    const float f_phase = time * 5.3 - lag - world.x * 0.83 - world.z * 0.29;
    const float flutter = sin(f_phase) * (0.009 * height);
    const float2 wind_displacement = kWindDirection *
        (catch_wind * (0.024 + 0.072 * gust + (0.007 + 0.017 * gust) * bob) + flutter);
    const float reach = 1.3 - 0.35 * flatness;
    const float3 fall = bush ? float3(lean.x, 0.0, lean.y) * (0.8 * height)
                             : float3(lean.x * reach, -0.82 * flatness, lean.y * reach);
    const float free_wind = 1.0 - 0.9 * flatness;
    const float wind_height = height * free_wind;
    result.position = world + fall * blade_height + float3(wind_displacement.x, 0.0, wind_displacement.y) * wind_height;
    if (evaluate_frame)
    {
        const float2 d_gust = -0.25 * (cos(front) * kGustFront + cos(cross_front) * kGustCross);
        const float2 d_wind = catch_wind * (0.072 + 0.017 * bob) * d_gust - cos(f_phase) * (0.009 * height) * float2(0.83, 0.29);
        const float3 direction = float3(kWindDirection.x, 0.0, kWindDirection.y) * wind_height;
        result.dx += d_wind.x * direction;
        result.dz += d_wind.y * direction;
        result.dy += bush ? 2.0 * fall : fall;
        if (local_height < 1.0 && abs(height_scale) > 0.000001)
        {
            const float2 rise = (wind_displacement + kWindDirection * flutter) * (free_wind / height_scale);
            result.dy += float3(rise.x, 0.0, rise.y);
        }
    }
    return result;
}

float HsSoilDent(int2 cell)
{
    const uint stored = ContactMap.Load(HsSoilAddress(cell));
    return HsUnpackDent(stored) * (1.0 - smoothstep(25.0, 30.0, HsContactAge(stored, cell, 11, ContactStep.z)));
}

float3 HsFootprints(float2 world)
{
    if (ContactWindow.z == 0) return 0.0;
    const int2 grass_cell = int2(floor(world / kGrassCellMetres));
    if (HsContactAge(ContactMap.Load(HsGrassAddress(grass_cell) + 12u), grass_cell, 9, ContactStep.z) > 60.0) return 0.0;
    const float2 position = world / kSoilCellMetres;
    const int2 cell = int2(floor(position));
    const float2 f = position - float2(cell);
    const float2 weight[3] = {0.5 * (1.0 - f) * (1.0 - f), 0.5 + f * (1.0 - f), 0.5 * f * f};
    const float2 slope[3] = {f - 1.0, 1.0 - 2.0 * f, f};
    float3 result = 0.0;
    for (int y = 0; y < 3; ++y)
        for (int x = 0; x < 3; ++x)
            result += HsSoilDent(cell + int2(x, y) - 1) * float3(weight[x].x * weight[y].y,
                slope[x].x * weight[y].y / kSoilCellMetres, weight[x].x * slope[y].y / kSoilCellMetres);
    return 0.026 * result;
}

float2 HsRippleTilt(float2 world)
{
    float2 tilt = 0.0;
    uint candidates = HsGrassCandidateMask(world, uint(ContactWindow.w), RippleGrid, RippleMasks);
    while (candidates != 0u)
    {
        const float4 ripple = Ripples[firstbitlow(candidates)];
        candidates &= candidates - 1u;
        const float2 offset = world - ripple.xy;
        const float distance = length(offset);
        const float behind = 0.08 + 0.85 * ripple.z - distance;
        const float packet = (behind - 0.10) / 0.14;
        if (distance < 1e-4 || abs(packet) > 2.5) continue;
        const float fade = saturate(1.0 - ripple.z / 1.5);
        tilt += offset * (ripple.w * fade * exp(-packet * packet) * cos(behind * 57.0) / distance);
    }
    return tilt;
}

float3 HsDeformTreeCanopy(float3 world, float flex, float time)
{
    if (flex <= 0.0) return world;
    const float g = 0.5 + 0.5 * sin(time * 0.55 + world.x * 0.035 + world.z * 0.025);
    const float amp = (0.016 + 0.020 * g) * saturate(flex);
    const float s0 = sin(time * 1.45 + world.x * 0.31 + world.z * 0.23);
    const float s1 = sin(time * 3.10 + world.z * 0.67 - world.x * 0.41 + world.y * 0.53);
    return world + float3(s0 * amp + s1 * (0.35 * amp), s1 * (0.20 * amp), s0 * (0.72 * amp));
}

void HsGrassDeformFrame(HsGrassDeformation deformation, inout float3 normal,
    inout float3 tangent, inout float handedness)
{
    const float3 cofactor_x = cross(deformation.dy, deformation.dz);
    const float determinant = dot(deformation.dx, cofactor_x);
    bool accepted = isfinite(determinant) && abs(determinant) >= 0.000001;
    float3 bent_normal = 0.0, bent_tangent = 0.0;
    if (accepted)
    {
        bent_normal = normal.x * cofactor_x + normal.y * cross(deformation.dz, deformation.dx) +
            normal.z * cross(deformation.dx, deformation.dy);
        bent_normal *= determinant < 0.0 ? -1.0 : 1.0;
        const float normal_length = dot(bent_normal, bent_normal);
        accepted = all(isfinite(bent_normal)) && isfinite(normal_length) && normal_length >= 0.000000000001;
        if (accepted)
        {
            bent_normal *= rsqrt(normal_length);
            bent_tangent = deformation.dx * tangent.x + deformation.dy * tangent.y + deformation.dz * tangent.z;
            bent_tangent -= bent_normal * dot(bent_normal, bent_tangent);
            const float tangent_length = dot(bent_tangent, bent_tangent);
            accepted = all(isfinite(bent_tangent)) && isfinite(tangent_length) && tangent_length >= 0.000000000001;
            bent_tangent *= rsqrt(tangent_length);
        }
    }
    if (!accepted)
    {
        normal = normalize(normal);
        tangent = normalize(tangent);
        return;
    }
    normal = bent_normal;
    tangent = bent_tangent;
    handedness *= determinant < 0.0 ? -1.0 : 1.0;
}

#endif
