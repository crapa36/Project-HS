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
    float height_scale, float time, float4 benders[32], uint bender_count,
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
    const float phase = time * 1.7 + world.x * 0.11 + world.z * 0.07;
    const float wind = sin(phase) * 0.035;
    const float3 wind_displacement = float3(wind, 0.0, wind * 0.7);
    // The weight left over after contact is the fraction still free to sway.
    const float free_weight = 0.25 * inverse_weight;
    const float wind_height = height * free_weight;
    result.position = world + bend * reach + wind_displacement * wind_height;
    if (evaluate_frame)
    {
        const float wind_gradient = cos(phase) * 0.035;
        result.dx += float3(1, 0, 0.7) * (wind_height * (wind_gradient * 0.11 - wind * inverse_weight * contact_dx.w));
        result.dz += float3(1, 0, 0.7) * (wind_height * (wind_gradient * 0.07 - wind * inverse_weight * contact_dz.w));
        result.dx += (contact_dx.xyz - bend * contact_dx.w) * (inverse_weight * reach);
        result.dz += (contact_dz.xyz - bend * contact_dz.w) * (inverse_weight * reach);
        if (blade_height > 0.0) result.dy += bend * (height_factor * height_factor);
        if (local_height < 1.0 && abs(height_scale) > 0.000001)
            result.dy += wind_displacement * (free_weight / height_scale);
    }
    return result;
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

#endif
