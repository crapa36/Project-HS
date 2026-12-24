#ifndef HS_PROJECT_SLIME_HLSLI
#define HS_PROJECT_SLIME_HLSLI

struct OitOutput
{
    float4 Accumulation : SV_Target0;
    float4 Revealage : SV_Target1;
};

float HsOitWeight(float alpha, float z)
{
    const float coverage = min(1.0, alpha * 10.0) + 0.01;
    const float depth = 1.0 - z * 0.9;
    return clamp(coverage * coverage * coverage * 1e8 * (depth * depth * depth), 1e-2, 3e3);
}

OitOutput SlimePS(SceneOutput input)
{
    const HsSceneGradients gradients = RasterSceneGradients(input);
    float4 base = float4(0.08, 0.68, 0.12, 0.72);
    float3 normal = normalize(input.WorldNormal);
    float roughness = 0.25;
    if (input.Mesh != HS_MESH_ENEMY_PROJECTILE)
    {
        const float3 uv = float3(input.Uv, input.Mesh - HS_MESH_MONSTER_MELEE);
        base = SampleFamilyColor(input, gradients);
        if (base.a >= 0.98) discard;
        const float4 normal_map = FamilyNormal.SampleGrad(MaterialSampler, uv, gradients.uvDx, gradients.uvDy);
        roughness = normal_map.a;
        float3 tn = normal_map.xyz * 2.0 - 1.0;
        tn.y = -tn.y;
        const float3 tangent = normalize(input.WorldTangent.xyz - normal * dot(normal, input.WorldTangent.xyz));
        const float3 bitangent = normalize(cross(normal, tangent)) * input.WorldTangent.w;
        normal = normalize(tangent * tn.x + bitangent * tn.y + normal * tn.z);
        if (input.Mesh == HS_MESH_MONSTER_SUICIDE)
        {
            const float3 charge_color = input.Charge < 0.5
                ? lerp(float3(1.0, 0.26, 0.025), float3(1.0, 0.065, 0.012), input.Charge * 2.0)
                : lerp(float3(1.0, 0.065, 0.012), float3(0.95, 0.008, 0.018), input.Charge * 2.0 - 1.0);
            base.rgb *= charge_color / float3(1.0, 0.26, 0.025);
        }
    }
    clip(base.a - 0.001);
    const float3 color = HsFogSurface(
        JellyLighting(base.rgb, normal, input.WorldPosition, roughness, input.Charge, gradients.worldDx, gradients.worldDy),
        input.WorldPosition, input.Position.xy);
    const float alpha = base.a * 0.52;
    const float z = saturate(length(input.WorldPosition - CameraTime.xyz) / 180.0);
    const float weight = HsOitWeight(alpha, z);
    OitOutput output;
    output.Accumulation = float4(color * alpha * weight, alpha * weight);
    output.Revealage = alpha.xxxx;
    return output;
}

#endif
