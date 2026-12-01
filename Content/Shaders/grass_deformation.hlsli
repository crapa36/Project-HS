#ifndef HS_GRASS_DEFORMATION_HLSLI
#define HS_GRASS_DEFORMATION_HLSLI

uint HsGrassCandidateMask(float2 world, uint bender_count, float4 grid, uint4 masks[16])
{
    const uint count = min(bender_count, 32u);
    const uint all_benders = count == 32u ? 0xffffffffu : ((1u << count) - 1u);
    if (count <= 3u || grid.w < 0.5) return all_benders;
    // Match the CPU's subtract-then-scale coordinates even far from the origin.
    precise float2 cell = (world - grid.xy) * grid.z;
    // The producer clamps each padded influence range to the same edge cells.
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

HsGrassDeformation HsDeformGrass(float3 world, float local_height,
    float height_scale, float3 root_yaw, float time, float4 benders[32], uint bender_count,
    float4 grid, uint4 masks[16], bool evaluate_frame)
{
    HsGrassDeformation result;
    result.position = world;
    result.dx = float3(1, 0, 0);
    result.dy = float3(0, 1, 0);
    result.dz = float3(0, 0, 1);
    if (local_height <= 0.0) return result;
    const float height = saturate(local_height);
    const float blade_height = local_height * height_scale;
    float4 contact = 0.0, contact_dx = 0.0, contact_dz = 0.0;
    uint candidates = HsGrassCandidateMask(world.xz, bender_count, grid, masks);
    while (candidates != 0u)
    {
        const uint index = firstbitlow(candidates);
        candidates &= candidates - 1u;
        const float inverse_radius = rcp(benders[index].w);
        const float2 offset = (world.xz - benders[index].xz) * inverse_radius;
        const float pressure = 1.0 - dot(offset, offset);
        if (pressure <= 0.0) continue;
        const float weight = pressure * pressure;
        const float4 direction = float4(offset.x, -0.9 * pressure, offset.y, 1.0);
        contact += weight * direction;
        if (evaluate_frame)
        {
            float4 pressure_gradient = 2.0 * pressure * direction;
            pressure_gradient.y -= 0.9 * weight;
            contact_dx += inverse_radius * (float4(weight, 0, 0, 0) - 2.0 * offset.x * pressure_gradient);
            contact_dz += inverse_radius * (float4(0, 0, weight, 0) - 2.0 * offset.y * pressure_gradient);
        }
    }
    // Overlapping feet share one bend. Displacement scales with the blade's
    // height in metres and stays inside the renderer's half-metre envelope.
    const float inverse_weight = rcp(0.25 + contact.w);
    const float3 bend = contact.xyz * inverse_weight;
    const float height_factor = rcp(1.0 + 2.0 * max(0.0, blade_height));
    const float reach = max(0.0, blade_height) * height_factor;
    // Two crossing gust fronts give each patch its own strength and timing.
    const float g_phase = time * 0.55 + world.x * 0.035 + world.z * 0.025;
    const float g2_phase = time * 0.31 - world.x * 0.021 + world.z * 0.047;
    const float gust = 0.5 + 0.25 * (sin(g_phase) + sin(g2_phase));
    // Per clump: its own phase, a period set by blade height and location, and a response
    // to how squarely the wind (along 1,0.7) meets the clump's facing.
    const uint clump = asuint(root_yaw.x * 37.0) * 747796405u ^ asuint(root_yaw.y * 53.0) * 2891336453u;
    const float clump_phase = (clump & 0xffffu) * (6.2831853 / 65535.0);
    const float clump_rate = lerp(0.8, 1.2, (clump >> 16u) * (1.0 / 65535.0)) *
        rsqrt(max(abs(height_scale), 0.25)) * (1.0 + 0.15 * sin(root_yaw.x * 0.05 + root_yaw.y * 0.07));
    const float facing = abs(sin(root_yaw.z) * 0.819 + cos(root_yaw.z) * 0.573);
    const float catch_wind = lerp(0.55, 1.15, facing);
    const float p_phase = time * 1.85 * clump_rate + clump_phase + world.x * 0.14 + world.z * 0.09;
    const float amp = (0.032 + 0.046 * gust) * catch_wind;
    const float sway = sin(p_phase) * amp;
    const float f_phase = time * 4.2 * clump_rate + clump_phase * 1.7 + world.x * 0.43 - world.z * 0.37;
    const float flutter = sin(f_phase) * (0.011 * height);
    const float3 wind_displacement = float3(sway + flutter, 0.0, sway * 0.7 - flutter * 0.5);
    // The weight left over after contact is the fraction still free to sway.
    const float free_weight = 0.25 * inverse_weight;
    const float wind_height = height * free_weight;
    result.position = world + bend * reach + wind_displacement * wind_height;
    if (evaluate_frame)
    {
        const float d_gust_dx = 0.25 * (cos(g_phase) * 0.035 - cos(g2_phase) * 0.021);
        const float d_gust_dz = 0.25 * (cos(g_phase) * 0.025 + cos(g2_phase) * 0.047);
        const float d_sway_dx = cos(p_phase) * 0.14 * amp + sin(p_phase) * 0.046 * catch_wind * d_gust_dx;
        const float d_sway_dz = cos(p_phase) * 0.09 * amp + sin(p_phase) * 0.046 * catch_wind * d_gust_dz;
        const float d_flut_dx = cos(f_phase) * (0.011 * height * 0.43);
        const float d_flut_dz = cos(f_phase) * (0.011 * height * -0.37);
        const float3 d_wind_dx = float3(d_sway_dx + d_flut_dx, 0.0, d_sway_dx * 0.7 - d_flut_dx * 0.5);
        const float3 d_wind_dz = float3(d_sway_dz + d_flut_dz, 0.0, d_sway_dz * 0.7 - d_flut_dz * 0.5);
        result.dx += d_wind_dx * wind_height - wind_displacement * (wind_height * inverse_weight * contact_dx.w);
        result.dz += d_wind_dz * wind_height - wind_displacement * (wind_height * inverse_weight * contact_dz.w);
        result.dx += (contact_dx.xyz - bend * contact_dx.w) * (inverse_weight * reach);
        result.dz += (contact_dz.xyz - bend * contact_dz.w) * (inverse_weight * reach);
        if (blade_height > 0.0) result.dy += bend * (height_factor * height_factor);
        if (local_height < 1.0 && abs(height_scale) > 0.000001)
            result.dy += (wind_displacement + float3(flutter, 0.0, -flutter * 0.5)) * (free_weight / height_scale);
    }
    return result;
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
    // A locally collapsed/fold boundary has no well-defined inverse frame.
    if (!isfinite(determinant) || abs(determinant) < 0.000001) return;
    float3 bent_normal = normal.x * cofactor_x + normal.y * cross(deformation.dz, deformation.dx) +
        normal.z * cross(deformation.dx, deformation.dy);
    bent_normal *= determinant < 0.0 ? -1.0 : 1.0;
    const float normal_length = dot(bent_normal, bent_normal);
    if (!all(isfinite(bent_normal)) || !isfinite(normal_length) || normal_length < 0.000000000001) return;
    bent_normal *= rsqrt(normal_length);
    float3 bent_tangent = deformation.dx * tangent.x + deformation.dy * tangent.y + deformation.dz * tangent.z;
    bent_tangent -= bent_normal * dot(bent_normal, bent_tangent);
    const float tangent_length = dot(bent_tangent, bent_tangent);
    if (!all(isfinite(bent_tangent)) || !isfinite(tangent_length) || tangent_length < 0.000000000001) return;
    normal = bent_normal;
    tangent = bent_tangent * rsqrt(tangent_length);
    handedness *= determinant < 0.0 ? -1.0 : 1.0;
}

// HsGrassDeformFrame for an unnormalized frame (any positive scale). The bent
// normal is linear in the normal and the bent tangent is linear in the tangent
// once the unit bent normal is fixed, and both are renormalized, so a scale
// cancels. Only a rejected (degenerate) frame needs the plain normalized input.
void HsGrassDeformFrameUnnormalized(HsGrassDeformation deformation, inout float3 normal,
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
