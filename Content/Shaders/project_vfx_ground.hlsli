#ifndef HS_PROJECT_VFX_GROUND_HLSLI
#define HS_PROJECT_VFX_GROUND_HLSLI

struct ParticleOutput
{
    float4 Position : SV_Position;
    float2 Uv : TEXCOORD0;
    float2 LocalUv : TEXCOORD1;
    float4 Color : COLOR0;
    float3 WorldPosition : TEXCOORD2;
    nointerpolation uint Facing : TEXCOORD3;
    nointerpolation uint Sprite : TEXCOORD4;
    float Progress : TEXCOORD5;
    nointerpolation uint2 FrameGrid : TEXCOORD6;
    float3 Normal : TEXCOORD7;
    nointerpolation uint Renderer : TEXCOORD8;
    nointerpolation uint Primitive : TEXCOORD9;
    nointerpolation float2 SegmentMetadata : TEXCOORD10;
    nointerpolation float3 GroundMotion : TEXCOORD11;
    nointerpolation float2 GroundGradient : TEXCOORD12;
    nointerpolation float4 RingGeometry : TEXCOORD13;
    nointerpolation uint2 GapRange : TEXCOORD14;
    nointerpolation float3 PreviewTiming : TEXCOORD15;
    nointerpolation uint AuthoredBallistic : TEXCOORD16;
};

static const float3 OctahedronVertices[6] = {
    float3(0, 1, 0), float3(0, -1, 0), float3(-1, 0, 0),
    float3(1, 0, 0), float3(0, 0, -1), float3(0, 0, 1)
};

static const uint3 OctahedronFaces[8] = {
    uint3(0, 5, 3), uint3(0, 3, 4), uint3(0, 4, 2), uint3(0, 2, 5),
    uint3(1, 3, 5), uint3(1, 4, 3), uint3(1, 2, 4), uint3(1, 5, 2)
};

ParticleOutput ParticleVS(uint vertex_id : SV_VertexID, uint instance_id : SV_InstanceID)
{
    static const float2 corners[6] = {
        float2(-1, -1), float2(-1, 1), float2(1, 1),
        float2(-1, -1), float2(1, 1), float2(1, -1)
    };
    ParticleData particle = Particles[DrawAliveIndices[ParticleOptions.x * (1 + PassValue) + instance_id]];
    uint visual_metadata = asuint(particle.PhysicsMetadata.z);
    uint facing = visual_metadata & 0xffu;
    uint renderer = (visual_metadata >> 8u) & 0xffu;
    uint primitive = (visual_metadata >> 16u) & 0xffu;
    float2 corner = vertex_id < 6 ? corners[vertex_id] : 0;
    float progress =
        saturate(1.0 - particle.PositionLife.w / max(particle.InitialVelocityMaxLife.w, 0.0001));
    float size = lerp(particle.SizeRotation.x, particle.SizeRotation.y, progress);
    float elapsed = particle.InitialVelocityMaxLife.w - particle.PositionLife.w;
    // Segment SizeRotation.zw carries authored UV repeat/scroll metadata, not rotation.
    float rotation = renderer == 2u ? 0.0 : particle.SizeRotation.z + particle.SizeRotation.w * elapsed;
    float sine;
    float cosine;
    sincos(rotation, sine, cosine);
    float2 rotated = float2(
        corner.x * cosine - corner.y * sine, corner.x * sine + corner.y * cosine);
    float3 camera_forward = LodViewForward.xyz;
    float3 axis_x = LodViewRight.xyz;
    float3 axis_y = LodViewUp.xyz;
    if (renderer == 1)
    {
        axis_x = float3(1, 0, 0);
        axis_y = float3(0, 0, 1);
    }
    else if (renderer == 2)
    {
        float3 segment_direction = particle.InitialVelocityMaxLife.xyz;
        segment_direction.y = 0.0;
        axis_y = length(segment_direction) > 0.0001
            ? normalize(segment_direction)
            : float3(0, 0, 1);
        axis_x = float3(axis_y.z, 0, -axis_y.x);
    }
    else if (facing == 1)
    {
        float3 current_velocity = particle.Authored.x != 0 ? particle.CurrentVelocityDrag.xyz :
            particle.InitialVelocityMaxLife.xyz + float3(0, particle.PhysicsMetadata.x * elapsed, 0);
        float3 projected = current_velocity - camera_forward * dot(current_velocity, camera_forward);
        if (length(projected) > 0.0001) axis_y = normalize(projected);
        axis_x = normalize(cross(axis_y, camera_forward));
    }
    float stretch = facing == 1 || renderer == 2 ? particle.PhysicsMetadata.y : 1.0;
    float3 world = particle.PositionLife.xyz + axis_x * rotated.x * size +
                   axis_y * rotated.y * size * stretch;
    float3 normal = -camera_forward;
    if (renderer == 1 || renderer == 2)
    {
        normal = float3(0, 1, 0);
        float terrain_y = 0.0;
        if (HsTrySampleMeadowGroundHeight(world.xz, terrain_y))
            world.y = terrain_y + 0.045;
    }

    if (renderer == 3)
    {
        // Keep the legacy ShockShell geometry until its dedicated surface-shell profile is implemented.
        uint selector = visual_metadata >> 24u;
        bool legacy_shell = selector == 0u && primitive == 11u;
        uint mesh = selector == 0u ? (primitive == 7u ? 0u : primitive == 10u ? 6u : 1u) : selector - 1u;
        float3 local;
        float3 local_normal;
        float2 mesh_uv;
        if (legacy_shell)
        {
            uint source_vertex = vertex_id < 24u ? vertex_id : 0u;
            uint3 face = OctahedronFaces[source_vertex / 3u];
            uint corner_index = source_vertex % 3u;
            uint vertex = corner_index == 0u ? face.x : corner_index == 1u ? face.y : face.z;
            local = OctahedronVertices[vertex];
            local_normal = normalize(local);
            mesh_uv = local.xy * 0.5 + 0.5;
        }
        else
        {
            uint first = VfxMeshAtlas.Load(20 + mesh * 12);
            uint count = VfxMeshAtlas.Load(24 + mesh * 12);
            uint source_vertex = vertex_id < count ? vertex_id : 0u;
            uint address = 100 + (first + source_vertex) * 48;
            local = asfloat(VfxMeshAtlas.Load3(address));
            local_normal = asfloat(VfxMeshAtlas.Load3(address + 12));
            mesh_uv = asfloat(VfxMeshAtlas.Load2(address + 24));
        }
        local.xy = float2(local.x * cosine - local.y * sine,
                          local.x * sine + local.y * cosine);
        local_normal.xy = float2(local_normal.x * cosine - local_normal.y * sine,
                                 local_normal.x * sine + local_normal.y * cosine);
        if (particle.Authored.x != 0) local.z -= 0.5;
        float3 velocity = particle.Authored.x != 0 ? particle.CurrentVelocityDrag.xyz :
            particle.InitialVelocityMaxLife.xyz + float3(0, particle.PhysicsMetadata.x * elapsed, 0);
        float3 forward = length(velocity) > 0.0001 ? normalize(velocity) : float3(0, 1, 0);
        float3 reference = abs(forward.y) < 0.95 ? float3(0, 1, 0) : float3(1, 0, 0);
        float3 mesh_x = normalize(cross(reference, forward));
        float3 mesh_y = normalize(cross(forward, mesh_x));
        float3 scaled_local = local * size;
        world = particle.PositionLife.xyz + mesh_x * scaled_local.x +
                mesh_y * scaled_local.y + forward * scaled_local.z;
        normal = normalize(mesh_x * local_normal.x + mesh_y * local_normal.y + forward * local_normal.z);
        corner = mesh_uv * 2.0 - 1.0;
    }

    ParticleOutput output;
    output.Position = mul(float4(world, 1.0), ViewProjection);
    output.Uv = corner * 0.5 + 0.5;
    output.LocalUv = corner;
    output.Color = lerp(particle.StartColor, particle.EndColor, progress);
    output.WorldPosition = world;
    output.Facing = facing;
    uint sprite_metadata = asuint(particle.PhysicsMetadata.w);
    output.Sprite = sprite_metadata & 0xffffu;
    output.FrameGrid = max(uint2((sprite_metadata >> 16u) & 0xffu,
                                 (sprite_metadata >> 24u) & 0xffu), 1u);
    output.Progress = progress;
    output.Normal = normal;
    output.Renderer = renderer;
    output.Primitive = primitive;
    // ExactRing stores gameplay-radius / quad-half-extent in the otherwise
    // unused Ground stretch lane. Segment keeps its authored repeat/scroll.
    output.SegmentMetadata = renderer == 1u && primitive == 18u
        ? float2(particle.PhysicsMetadata.y, 0.0) : particle.SizeRotation.zw;
    output.GroundMotion = 0.0;
    output.GroundGradient = particle.Authored.x != 0 ? float2(particle.Authored.w, particle.CollisionMaterial.w) : 0.0;
    output.RingGeometry = 0.0;
    output.GapRange = 0;
    output.PreviewTiming = 0.0;
    output.AuthoredBallistic = particle.Authored.x;
    return output;
}

// Persistent ground outputs are drawn directly from the frame's command upload.
// They do not consume a slot in the simulated particle pool.
ParticleOutput GroundRingVS(uint vertex_id : SV_VertexID, uint instance_id : SV_InstanceID)
{
    static const float2 corners[6] = {
        float2(-1, -1), float2(-1, 1), float2(1, 1),
        float2(-1, -1), float2(1, 1), float2(1, -1)
    };
    const ParticleSpawnCommandGpu command = ParticleSpawnCommands[instance_id];
    const uint quad_id = vertex_id / 6u;
    const uint quad_vertex = vertex_id % 6u;
    const float2 cell_corner = corners[quad_vertex] * 0.5 + 0.5;
    const uint kQuadGrid = 8u;
    const uint cell_x = quad_id % kQuadGrid;
    const uint cell_y = quad_id / kQuadGrid;
    float2 corner = ((float2(cell_x, cell_y) + cell_corner) / float(kQuadGrid)) * 2.0 - 1.0;
    const float extent = command.SizeRange.x;
    const bool is_annulus = (command.Metadata.z >= 5 && command.Metadata.z <= 8) || command.Metadata.z == 10 || command.Metadata.z == 11;
    const bool is_safe_sector = command.Metadata.z == 9;
    const bool is_hex = command.Metadata.z == 12;
    const bool is_authored_additive = command.Metadata.z >= 13 && command.Metadata.z <= 18;
    const bool is_axial_fracture = command.Metadata.z == 15;
    const bool is_repeating_chevron = command.Metadata.z == 16;
    const bool is_state_ring = command.Metadata.z == 19;
    const bool is_polar_rune = command.Metadata.z == 20;
    const bool is_line = command.Metadata.z > 0 && command.Metadata.z <= 4;
    const bool is_cone = command.Metadata.z == 3 || command.Metadata.z == 4;
    const float2 half_extent = is_safe_sector ? command.ShapeExtentSpeedMin.yy : is_annulus ? (command.ShapeExtentSpeedMin.y + command.ShapeExtentSpeedMin.z).xx : is_axial_fracture
        ? float2(max(command.ShapeExtentSpeedMin.x, command.ShapeExtentSpeedMin.z * 3.0),
                 command.ShapeExtentSpeedMin.y * 0.5 + command.ShapeExtentSpeedMin.z) : is_repeating_chevron
        ? command.ShapeExtentSpeedMin.xy + command.ShapeExtentSpeedMin.z : is_line
        ? (is_cone ? command.ShapeExtentSpeedMin.xx : command.ShapeExtentSpeedMin.xy) + command.ShapeExtentSpeedMin.z : extent.xx;
    float2 local = corner * half_extent;
    // Circumscribed outside, inscribed hole: the existing analytic mask keeps the exact radii.
    const bool bounded_annulus = (command.Metadata.z == 5u || command.Metadata.z == 6u) &&
        command.ShapeExtentSpeedMin.x > command.ShapeExtentSpeedMin.y * 0.45;
    if (bounded_annulus)
    {
        const uint radial_ring = quad_id / 32u;
        const uint segment = quad_id % 32u;
        const uint segment_vertex = quad_vertex;
        const bool next = segment_vertex == 2u || segment_vertex == 4u || segment_vertex == 5u;
        const bool outer_vertex = segment_vertex == 1u || segment_vertex == 2u || segment_vertex == 4u;
        const float angle = float(segment + (next ? 1u : 0u)) * (-6.28318530718 / 32.0);
        const float inner_r = max(0.0, command.ShapeExtentSpeedMin.x - 0.0001);
        const float outer_r = command.ShapeExtentSpeedMin.y / 0.99518472667 + 0.0001;
        const float radial_t = float(radial_ring + (outer_vertex ? 1u : 0u)) * 0.5;
        const float radius = lerp(inner_r, outer_r, radial_t);
        local = float2(cos(angle), sin(angle)) * radius;
        corner = local / half_extent;
    }
    const float3 forward = (is_line || is_safe_sector || is_axial_fracture || is_repeating_chevron)
        ? command.DirectionLifetimeMax.xyz : float3(0,0,1);
    const float3 right = float3(forward.z,0,-forward.x);
    float3 world = command.PositionLifetimeMin.xyz + right * local.x + forward * local.y;
    float terrain_y = 0.0;
    if (HsTrySampleMeadowGroundHeight(world.xz, terrain_y))
        world.y = terrain_y + 0.045;

    ParticleOutput output;
    output.Position = mul(float4(world, 1.0), ViewProjection);
    output.Uv = corner * 0.5 + 0.5;
    output.LocalUv = (is_line || is_annulus || is_safe_sector || is_hex || is_authored_additive || is_state_ring || is_polar_rune) ? local : corner;
    output.Color = command.StartColor;
    output.WorldPosition = world;
    output.Facing = 0u;
    output.Sprite = 0u;
    output.Progress = 0.0;
    output.FrameGrid = uint2(1u, 1u);
    output.Normal = float3(0.0, 1.0, 0.0);
    output.Renderer = 1u;
    output.Primitive = command.Metadata.z != 0 ? 19u + command.Metadata.z : command.Metadata.x;
    output.SegmentMetadata = is_line ? command.SpeedConeGravityStretch.xy : float2(command.SpeedConeGravityStretch.w, 0.0);
    output.GroundMotion = is_line ? command.ShapeExtentSpeedMin.xyz : command.RotationRange.xyz;
    output.GroundGradient = float2(command.Metadata.y, command.SizeRange.y);
    output.RingGeometry = (is_annulus || is_safe_sector || is_hex || is_authored_additive || is_state_ring || is_polar_rune)
        ? command.ShapeExtentSpeedMin : 0.0;
    output.GapRange = (is_annulus || is_safe_sector || is_hex || is_repeating_chevron || is_state_ring || is_polar_rune)
        ? command.Modes.xy : uint2(0, 0);
    output.PreviewTiming = command.EndColor.xyz;
    output.AuthoredBallistic = 0;
    return output;
}

// Authored owner-follow meshes use the same transient command upload as the
// persistent ground outputs.  The packet's direction is a velocity in metres
// per second; only its orientation is used here so the owner position remains
// authoritative on the CPU side.
ParticleOutput OwnerMeshVS(uint vertex_id : SV_VertexID, uint instance_id : SV_InstanceID)
{
    const ParticleSpawnCommandGpu command = ParticleSpawnCommands[PassValue + instance_id];
    const uint mesh = min(max(command.Metadata.x, 1u), 7u) - 1u;
    const uint first = VfxMeshAtlas.Load(20 + mesh * 12);
    const uint count = VfxMeshAtlas.Load(24 + mesh * 12);
    const uint source_vertex = count > 0u ? min(vertex_id, count - 1u) : 0u;
    const uint address = 100 + (first + source_vertex) * 48;
    const float3 local = asfloat(VfxMeshAtlas.Load3(address));
    const float3 local_normal = asfloat(VfxMeshAtlas.Load3(address + 12));
    const float2 mesh_uv = asfloat(VfxMeshAtlas.Load2(address + 24));

    const float3 forward = length(command.DirectionLifetimeMax.xyz) > 0.0001
        ? normalize(command.DirectionLifetimeMax.xyz) : float3(0, 0, 1);
    const float3 reference = abs(forward.y) < 0.95 ? float3(0, 1, 0) : float3(1, 0, 0);
    const float3 axis_x = normalize(cross(reference, forward));
    const float3 axis_y = normalize(cross(forward, axis_x));
    const float3 scale = max(command.ShapeExtentSpeedMin.xyz, float3(0.00001, 0.00001, 0.00001));
    float local_z = local.z, longitudinal_derivative = 1.0;
    const float head_ratio = command.RotationRange.y;
    if (head_ratio > 0.0)
    {
        const float minimum_z = command.EndColor.x, hinge_z = command.EndColor.y, maximum_z = command.EndColor.z;
        const float target_hinge = lerp(minimum_z, maximum_z, 1.0 - head_ratio);
        const bool tail = local.z < hinge_z;
        longitudinal_derivative = tail ? (target_hinge - minimum_z) / (hinge_z - minimum_z)
                                      : (maximum_z - target_hinge) / (maximum_z - hinge_z);
        local_z = tail ? minimum_z + (local.z - minimum_z) * longitudinal_derivative
                       : target_hinge + (local.z - hinge_z) * longitudinal_derivative;
    }
    const float3 normal = normalize(axis_x * (local_normal.x / scale.x) + axis_y * (local_normal.y / scale.y) +
                                    forward * (local_normal.z / (scale.z * longitudinal_derivative)));
    const float3 world = command.PositionLifetimeMin.xyz +
        axis_x * (local.x * scale.x) + axis_y * (local.y * scale.y) +
        forward * ((local_z - 0.5) * scale.z) + normal * command.RotationRange.z;

    ParticleOutput output;
    output.Position = mul(float4(world, 1.0), ViewProjection);
    output.Uv = mesh_uv;
    output.LocalUv = mesh_uv * 2.0 - 1.0;
    output.Color = command.StartColor;
    output.WorldPosition = world;
    output.Facing = 0u;
    output.Sprite = 0u;
    output.Progress = saturate(1.0 - local.z);
    output.FrameGrid = uint2(1u, 1u);
    output.Normal = normal;
    output.Renderer = 4u;
    output.Primitive = mesh;
    output.SegmentMetadata = float2(command.RotationRange.x, 0.0);
    output.GroundMotion = 0.0;
    output.GroundGradient = float2(command.Metadata.y, command.SizeRange.y);
    output.RingGeometry = 0.0;
    output.GapRange = 0;
    output.PreviewTiming = 0.0;
    output.AuthoredBallistic = 0;
    return output;
}

struct OitOutput
{
    float4 Accumulation : SV_Target0;
    float4 Revealage : SV_Target1;
};

// Weighted-blended OIT weight; cubes are explicit multiplies (bases stay positive).
float HsOitWeight(float alpha, float z)
{
    const float coverage = min(1.0, alpha * 10.0) + 0.01;
    const float depth = 1.0 - z * 0.9;
    return clamp(coverage * coverage * coverage * 1e8 * (depth * depth * depth), 1e-2, 3e3);
}

float FlameHash(float2 p)
{
    return frac(sin(dot(p, float2(127.1, 311.7))) * 43758.5453);
}

float FlameNoise(float2 p)
{
    float2 cell = floor(p);
    float2 f = smoothstep(0.0, 1.0, frac(p));
    float a = FlameHash(cell);
    float b = FlameHash(cell + float2(1, 0));
    float c = FlameHash(cell + float2(0, 1));
    float d = FlameHash(cell + float2(1, 1));
    return lerp(lerp(a, b, f.x), lerp(c, d, f.x), f.y);
}

float FlameFbm(float2 p)
{
    float value = 0.0;
    float amplitude = 0.55;
    [unroll] for (uint octave = 0; octave < 4; ++octave)
    {
        value += FlameNoise(p) * amplitude;
        p = p * 2.03 + float2(17.0, 9.0);
        amplitude *= 0.5;
    }
    return value / 0.9125;
}

float FlameDensity(float2 uv, float progress, bool ground)
{
    float2 p = uv;
    float t = CameraTime.w * (ground ? 1.6 : 2.4) + progress * 4.0;
    float warp = FlameFbm(p * (ground ? 3.0 : 2.8) + float2(t * 0.18, -t * 0.12));
    p += (warp - 0.5) * (ground ? 0.18 : 0.24);
    float density;
    if (ground)
    {
        float radius = length(p);
        float bed = 1.0 - smoothstep(0.72, 0.98, radius);
        float tongues = smoothstep(0.18, 0.62, FlameFbm(p * 4.5 + float2(t, -t * 0.7)));
        density = bed * tongues;
    }
    else
    {
        float height = saturate(p.y * 0.5 + 0.5);
        float taper = lerp(1.0, 0.22, height);
        float width = abs(p.x) / max(taper, 0.08);
        float body = 1.0 - smoothstep(0.45, 1.0, width);
        float tip = 1.0 - smoothstep(0.72, 1.0, height);
        density = body * tip * smoothstep(0.15, 0.72, FlameFbm(p * 3.4 + float2(t * 0.3, -t)));
    }
    float aa = max(fwidth(density), 0.002);
    return smoothstep(0.15 - aa, 0.62 + aa, density);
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
        if (base.a >= 0.98) discard; // opaque eyes and ornaments wrote depth already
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
    // Keep authored opaque features in the depth pass; the jelly body transmits the floor.
    const float alpha = base.a * 0.52;
    const float z = saturate(length(input.WorldPosition - CameraTime.xyz) / 180.0);
    const float weight = HsOitWeight(alpha, z);
    OitOutput output;
    output.Accumulation = float4(color * alpha * weight, alpha * weight);
    output.Revealage = alpha.xxxx;
    return output;
}

float4 SampleVfxGradient(float row, float coordinate)
{
    uint width, rows;
    VfxGradientLut.GetDimensions(width, rows);
    // Texel-centred rows prevent style bleeding; X interpolates authored stops.
    const float2 uv = float2((saturate(coordinate) * (width - 1) + 0.5) / width,
                             (row + 0.5) / rows);
    return VfxGradientLut.SampleLevel(LinearClamp, uv, 0);
}

float4 GroundGradient(ParticleOutput input, float coordinate)
{
    const float4 gradient = SampleVfxGradient(input.GroundGradient.x, coordinate);
    return float4(gradient.rgb * input.GroundGradient.y,
                  gradient.a * input.Color.a);
}

#include "vfx_ribbon.hlsli"

float GroundSectorDistance(float2 p, float radius, float half_angle)
{
    const float radial = length(p);
    if (half_angle >= 3.14159265) return radial-radius;
    const float angle = abs(atan2(p.x,p.y));
    const float2 edge = float2(sin(half_angle),cos(half_angle));
    const float2 mirrored = float2(abs(p.x),p.y);
    const float edge_distance = length(mirrored-edge*clamp(dot(mirrored,edge),0.0,radius));
    const float arc_distance = angle <= half_angle ? abs(radial-radius) : length(mirrored-edge*radius);
    const bool inside = radial <= radius && angle <= half_angle;
    return min(edge_distance,arc_distance)*(inside ? -1.0 : 1.0);
}

float GroundMarkerSegmentDistance(float2 p, float2 a, float2 b)
{
    const float2 segment = b - a;
    return length(p - a - segment * saturate(dot(p - a, segment) / max(dot(segment, segment), 0.000001)));
}

// Signed angle difference wrapped to [-pi, pi]; equals atan2(sin(delta), cos(delta))
// up to float rounding without the sin/cos/atan2 round trip.
float HsWrapAngle(float delta)
{
    return delta - 6.28318530718 * round(delta * 0.159154943092);
}

float GroundExactRingMask(ParticleOutput input, out float gradient_coordinate)
{
    // ExactRing stores gameplay radius / quad half extent in SegmentMetadata.
    const float radius = length(input.LocalUv);
    const float hitbox_radius = input.SegmentMetadata.x;
    const float half_width = (1.0 - hitbox_radius) * 0.5;
    const float aa = max(fwidth(radius), 0.0001) * 0.5;
    float mask = 1.0 - smoothstep(half_width - aa, half_width + aa,
                                  abs(radius - hitbox_radius));
    const float phase = frac(CameraTime.w * input.GroundMotion.x);
    const float pulse_radius = hitbox_radius * (1.0 - phase * input.GroundMotion.z);
    const float inward_band = 1.0 - smoothstep(half_width - aa, half_width + aa,
                                               abs(radius - pulse_radius));
    const float inside = 1.0 - smoothstep(hitbox_radius - half_width - aa,
                                         hitbox_radius - half_width, radius);
    mask = max(mask, inward_band * inside * input.GroundMotion.y * (1.0 - phase));
    float distance_to_band = abs(radius - hitbox_radius);
    if (inside * input.GroundMotion.y > 0.0)
        distance_to_band = min(distance_to_band, abs(radius - pulse_radius));
    gradient_coordinate = distance_to_band / max(half_width, 0.00001);
    return mask;
}

float GroundHexConstellationMask(ParticleOutput input, out float gradient_coordinate)
{
    const float progress = input.PreviewTiming.x;
    const float collapse = smoothstep(0.70, 1.0, progress);
    const float radius = input.RingGeometry.y * (1.0 - collapse);
    const float half_width = input.RingGeometry.z * 0.5;
    const float aa = max(fwidth(input.LocalUv.x) + fwidth(input.LocalUv.y), 0.0001) * 0.5;
    float mask = 0.0;
    float distance_to_edge = 1000000.0;
    [unroll] for (uint segment = 0; segment < 6; ++segment)
    {
        const float angle = float(segment) * 1.0471975512;
        const float2 a = radius * float2(cos(angle), sin(angle));
        const float2 b = radius * float2(cos(angle + 1.0471975512),
                                          sin(angle + 1.0471975512));
        const float lit = input.PreviewTiming.y > 0.5
            ? saturate(progress * (6.0 / 0.70) - float(segment))
            : saturate(progress * 8.0);
        if (lit > 0.0)
        {
            const float distance = GroundMarkerSegmentDistance(
                input.LocalUv, a, lerp(a, b, lit));
            mask = max(mask, 1.0 - smoothstep(half_width - aa,
                                              half_width + aa, distance));
            distance_to_edge = min(distance_to_edge, distance);
        }
    }
    gradient_coordinate = distance_to_edge / max(half_width, 0.00001);
    return mask * (1.0 - collapse);
}

float GroundBossSignatureMask(ParticleOutput input, out float gradient_coordinate)
{
    const float accent_time = smoothstep(0.0, 0.12, input.PreviewTiming.x) *
        (1.0 - smoothstep(0.65, 1.0, input.PreviewTiming.x));
    if (input.Primitive == 18)
    {
        // Keep the gameplay circle on the same exact-ring SDF as other ground rings.
        float border_coordinate;
        const float border = GroundExactRingMask(input, border_coordinate);
        const float radius = length(input.LocalUv);
        const float gameplay_radius = input.SegmentMetadata.x;
        const float half_width = (1.0 - gameplay_radius) * 0.5;
        const float aa = max(fwidth(radius), 0.0001) * 0.5;
        const float accent_distance = abs(radius - gameplay_radius * 0.78);
        const float accent = (1.0 - smoothstep(half_width * 0.5 - aa,
            half_width * 0.5 + aa, accent_distance)) *
            (1.0 - smoothstep(gameplay_radius - aa, gameplay_radius, radius));
        gradient_coordinate = min(border_coordinate,
            accent_distance / max(half_width, 0.00001));
        return max(border, accent * 0.45 * accent_time);
    }
    if (input.Primitive == 22)
    {
        const float range = input.GroundMotion.x;
        const float width = input.GroundMotion.z;
        const float distance = GroundSectorDistance(input.LocalUv, range,
                                                     input.GroundMotion.y);
        const float aa = max(fwidth(distance), 0.0001);
        const float border = 1.0 - smoothstep(width * 0.5 - aa,
                                               width * 0.5 + aa, abs(distance));
        const float accent_distance = abs(distance + min(range * 0.14, width * 3.0));
        const float accent = (1.0 - smoothstep(width * 0.5 - aa,
            width * 0.5 + aa, accent_distance)) *
            (1.0 - smoothstep(-aa, aa, distance));
        gradient_coordinate = min(abs(distance), accent_distance) / max(width, 0.00001);
        return max(border, accent * 0.45 * accent_time);
    }

    const float radius = length(input.LocalUv);
    const float inner = input.RingGeometry.x;
    const float outer = input.RingGeometry.y;
    const float width = input.RingGeometry.z;
    const float distance_to_border = inner > 0.0
        ? min(radius - inner, outer - radius) : outer - radius;
    gradient_coordinate = distance_to_border / max(width, 0.00001);
    if (radius < inner || radius > outer) return 0.0;
    const float aa = max(fwidth(radius), 0.0001);
    const float angle = atan2(input.LocalUv.y, input.LocalUv.x);
    float gap_coverage = 1.0;
    for (uint gap = 0; gap < input.GapRange.y; ++gap)
    {
        const float delta = abs(HsWrapAngle(angle - GroundGapAngles[input.GapRange.x + gap]));
        const float gap_distance = (delta - input.RingGeometry.w) * radius;
        if (gap_distance < 0.0) return 0.0;
        gap_coverage = min(gap_coverage, saturate(gap_distance / aa));
    }
    const float inside = saturate(distance_to_border / aa);
    const float border = 1.0 - smoothstep(width * 0.5 - aa,
                                           width * 0.5 + aa, distance_to_border);
    const float accent_distance = abs(radius - (inner + outer) * 0.5);
    const float accent = 1.0 - smoothstep(width * 0.5 - aa,
                                          width * 0.5 + aa, accent_distance);
    gradient_coordinate = min(distance_to_border, accent_distance) / max(width, 0.00001);
    return max(border, accent * 0.45 * accent_time) * inside * gap_coverage;
}

float GroundCrossRingMask(ParticleOutput input, out float gradient_coordinate)
{
    const float2 p = input.LocalUv;
    const float radius = input.RingGeometry.y;
    const float edge = input.RingGeometry.z;
    const float progress = input.PreviewTiming.x;
    const float contraction = smoothstep(0.0, 0.62, progress);
    const float release = smoothstep(0.62, 1.0, progress);
    const float ring_radius = lerp(lerp(radius, radius * 0.48, contraction),
                                   radius * 0.82, release);
    const float radial = length(p);
    const float aa = max(fwidth(radial), 0.0001);
    const float ring_distance = abs(radial - ring_radius);
    const float ring = 1.0 - smoothstep(edge * 0.5 - aa,
                                        edge * 0.5 + aa, ring_distance);
    const float2 q = abs(p);
    const float half_bar = edge * 0.9;
    const float arm = radius * 0.32;
    const float vertical = max(q.x - half_bar, q.y - arm);
    const float horizontal = max(q.y - half_bar, q.x - arm);
    const float cross_distance = min(vertical, horizontal);
    const float cross = (1.0 - smoothstep(-aa, aa, cross_distance)) *
        smoothstep(0.08, 0.28, progress);
    gradient_coordinate = min(ring_distance, abs(cross_distance)) /
        max(edge, 0.00001);
    return max(ring, cross * 0.72) * (1.0 - smoothstep(radius, radius + aa, radial));
}

float GroundBrokenHexMask(ParticleOutput input, out float gradient_coordinate)
{
    const float2 p = input.LocalUv;
    const float gameplay_radius = input.RingGeometry.y;
    const float edge = input.RingGeometry.z;
    const float break_half_angle = input.RingGeometry.w;
    const float break_direction = input.PreviewTiming.y;
    const float snap = smoothstep(0.0, 0.24, input.PreviewTiming.x);
    const float hex_radius = gameplay_radius * (1.0 - 0.12 * snap);
    const float radial = length(p);
    const float aa = max(fwidth(p.x) + fwidth(p.y), 0.0001) * 0.5;
    gradient_coordinate = 1.0;
    if (radial > gameplay_radius) return 0.0;
    const float angle_to_break = HsWrapAngle(atan2(p.y, p.x) - break_direction);
    float hex_distance = 1000000.0;
    [unroll] for (uint segment = 0; segment < 6; ++segment)
    {
        const float angle = float(segment) * 1.0471975512;
        const float2 a = hex_radius * float2(cos(angle), sin(angle));
        const float2 b = hex_radius * float2(cos(angle + 1.0471975512),
                                              sin(angle + 1.0471975512));
        hex_distance = min(hex_distance, GroundMarkerSegmentDistance(p, a, b));
    }
    const float break_clip = smoothstep(break_half_angle - aa / max(radial, 0.01),
                                         break_half_angle + aa / max(radial, 0.01),
                                         abs(angle_to_break));
    const float border = (1.0 - smoothstep(edge * 0.5 - aa,
                                            edge * 0.5 + aa, hex_distance)) * break_clip;
    const float2 crack_a = gameplay_radius * 0.70 *
        float2(cos(break_direction - break_half_angle),
               sin(break_direction - break_half_angle));
    const float2 crack_b = gameplay_radius * 0.96 *
        float2(cos(break_direction - break_half_angle),
               sin(break_direction - break_half_angle));
    const float2 crack_c = gameplay_radius * 0.70 *
        float2(cos(break_direction + break_half_angle),
               sin(break_direction + break_half_angle));
    const float2 crack_d = gameplay_radius * 0.96 *
        float2(cos(break_direction + break_half_angle),
               sin(break_direction + break_half_angle));
    const float crack_distance = min(GroundMarkerSegmentDistance(p, crack_a, crack_b),
                                     GroundMarkerSegmentDistance(p, crack_c, crack_d));
    const float fracture = (1.0 - smoothstep(edge * 0.35 - aa,
                                              edge * 0.35 + aa, crack_distance)) * snap;
    gradient_coordinate = min(hex_distance, crack_distance) / max(edge, 0.00001);
    return max(border, fracture * 0.85);
}

float GroundAxialFractureMask(ParticleOutput input, out float gradient_coordinate)
{
    const float2 p = input.LocalUv;
    const float hitbox_radius = input.RingGeometry.x;
    const float length_world = input.RingGeometry.y;
    const float width = input.RingGeometry.z;
    const float extent = length_world * 0.5 *
        lerp(0.55, 1.0, smoothstep(0.0, 0.32, input.PreviewTiming.x));
    const float offset = min(hitbox_radius * 0.32, length_world * 0.08);
    const float2 a = float2(-offset * 0.5, -extent);
    const float2 b = float2(offset, -extent * 0.25);
    const float2 c = float2(-offset, extent * 0.35);
    const float2 d = float2(offset * 0.35, extent);
    float distance = min(GroundMarkerSegmentDistance(p, a, b),
                         GroundMarkerSegmentDistance(p, b, c));
    distance = min(distance, GroundMarkerSegmentDistance(p, c, d));
    const float2 branch_end = float2(min(hitbox_radius, width * 2.0), extent * 0.42);
    const float branch = GroundMarkerSegmentDistance(p, c, branch_end);
    const float aa = max(fwidth(p.x) + fwidth(p.y), 0.0001) * 0.5;
    const float core = 1.0 - smoothstep(width * 0.5 - aa,
                                         width * 0.5 + aa, distance);
    const float branch_mask = (1.0 - smoothstep(width * 0.3 - aa,
                                                width * 0.3 + aa, branch)) * 0.55;
    gradient_coordinate = min(distance, branch) / max(width, 0.00001);
    return max(core, branch_mask);
}

float GroundRepeatingChevronMask(ParticleOutput input, out float gradient_coordinate)
{
    const float2 p = input.LocalUv;
    const float half_width = input.RingGeometry.x;
    const float half_length = input.RingGeometry.y;
    const float edge = input.RingGeometry.z;
    const float spacing = input.RingGeometry.w;
    gradient_coordinate = 1.0;
    if (abs(p.x) >= half_width || abs(p.y) >= half_length) return 0.0;
    const float aa = max(fwidth(p.x) + fwidth(p.y), 0.0001) * 0.5;
    float distance = 1000000.0;
    [unroll] for (uint index = 0; index < 7; ++index)
    {
        const float y = half_length - spacing * (float(index) + 0.5);
        const float2 left = float2(-half_width * 0.65, y - spacing * 0.20);
        const float2 crest = float2(0.0, y + spacing * 0.18);
        const float2 right = float2(half_width * 0.65, y - spacing * 0.20);
        distance = min(distance, GroundMarkerSegmentDistance(p, left, crest));
        distance = min(distance, GroundMarkerSegmentDistance(p, crest, right));
    }
    const float lane = saturate(min(half_width - abs(p.x),
                                    half_length - abs(p.y)) / aa);
    const float appear = smoothstep(0.0, 0.18, input.PreviewTiming.x);
    const float dissipate = 1.0 - smoothstep(0.72, 1.0, input.PreviewTiming.x);
    gradient_coordinate = distance / max(edge, 0.00001);
    return (1.0 - smoothstep(edge * 0.5 - aa,
                             edge * 0.5 + aa, distance)) * lane * appear * dissipate;
}

float GroundBrokenCrownMask(ParticleOutput input, out float gradient_coordinate)
{
    const float2 p = input.LocalUv;
    const float inner = input.RingGeometry.x;
    const float outer = input.RingGeometry.y;
    const float width = input.RingGeometry.z;
    const float radial = length(p);
    const float aa = max(fwidth(radial), 0.0001);
    gradient_coordinate = 1.0;
    if (radial < inner || radial > outer) return 0.0;
    const float phase = frac(input.PreviewTiming.y);
    const float angle = atan2(p.y, p.x) + phase * 0.55;
    const float sector = frac(angle * (6.0 / 6.28318530718));
    const float arc = smoothstep(0.10, 0.14, sector) *
        (1.0 - smoothstep(0.82, 0.87, sector));
    const float rim_distance = outer - radial;
    const float rim = 1.0 - smoothstep(width * 0.5 - aa,
                                       width * 0.5 + aa, rim_distance);
    const float pulse = 0.5 + 0.5 * cos(phase * 6.28318530718);
    const float tooth_radius = lerp(outer - width * 1.5, inner + width, pulse);
    const float tooth_distance = abs(radial - tooth_radius);
    const float tooth_angle = abs(sector - 0.5);
    const float tooth = (1.0 - smoothstep(width * 0.5 - aa,
                                          width * 0.5 + aa, tooth_distance)) *
        (1.0 - smoothstep(0.14, 0.27, tooth_angle));
    gradient_coordinate = min(rim_distance, tooth_distance) / max(width, 0.00001);
    return max(rim * arc, tooth * 0.65) *
        saturate(min(radial - inner, outer - radial) / aa);
}

float GroundClosedCrownMask(ParticleOutput input, out float gradient_coordinate)
{
    const float radius = length(input.LocalUv);
    const float boundary = input.RingGeometry.y;
    const float width = input.RingGeometry.z;
    const float aa = max(fwidth(radius), 0.0001);
    const float distance = abs(radius - boundary);
    const float rim = 1.0 - smoothstep(width * 0.5 - aa,
                                       width * 0.5 + aa, distance);
    const float pulse = 0.90 + 0.10 * cos(input.PreviewTiming.y * 6.28318530718);
    gradient_coordinate = distance / max(width, 0.00001);
    return rim * pulse;
}

// Each particle PSO passes a literal renderer class, so DXC folds the branches it
// can never take and only the mesh PSO pays the light-list register budget.
OitOutput ShadeParticle(ParticleOutput input, uint renderer, bool mesh_renderer)
{
    const bool mesh = mesh_renderer && renderer == 3u;
    float mask = 1.0;
    if (renderer == 0)
    {
        if (input.Primitive == 17)
        {
            mask = FlameDensity(input.LocalUv, input.Progress, false);
        }
        else
        {
            float2 mask_uv = input.Uv;
            uint frame_count = input.FrameGrid.x * input.FrameGrid.y;
            if (frame_count > 1)
            {
                uint frame = min((uint)(input.Progress * frame_count), frame_count - 1u);
                mask_uv = (mask_uv + float2(frame % input.FrameGrid.x,
                                            frame / input.FrameGrid.x)) /
                          float2(input.FrameGrid);
            }
            mask = VfxMasks.Sample(MaterialSampler, float3(mask_uv, input.Sprite));
        }
    }
    else if (renderer == 1)
    {
        float2 p = input.LocalUv;
        if (input.Primitive == 38)
        {
            const float radius = length(p);
            const float inner = input.RingGeometry.x;
            const float outer = input.RingGeometry.y;
            const float center = (inner + outer) * 0.5;
            const float width = outer - inner;
            const float radial_distance = abs(radius - center);
            const float radial_aa = max(fwidth(radius), 0.0001);
            const float ring = 1.0 - smoothstep(width * 0.5 - radial_aa,
                                                 width * 0.5 + radial_aa, radial_distance);
            if (input.GapRange.y == 1)
            {
                // Charge progress reveals the six existing ring segments in order.
                const float coordinate = frac((atan2(p.y, p.x) + 3.14159265359) /
                    6.28318530718) * float(input.GapRange.x);
                const float segment_index = floor(coordinate);
                const float local = frac(coordinate);
                const float lit = saturate(input.PreviewTiming.x *
                    float(input.GapRange.x) - segment_index);
                const float aa = max(fwidth(local), 0.001);
                const float border = smoothstep(0.035 - aa, 0.035 + aa,
                    min(local, 1.0 - local));
                const float reveal = 1.0 - smoothstep(lit - aa, lit + aa, local);
                mask = ring * border * reveal;
            }
            else
            {
                const float angle = atan2(p.y, p.x) + input.PreviewTiming.y *
                    (0.09 * 6.28318530718);
                const float edge = abs(sin(angle * (0.5 * input.GapRange.x)));
                const float angular_aa = max(fwidth(edge), 0.001);
                const float segment = smoothstep(0.18 - angular_aa, 0.18 + angular_aa, edge);
                mask = ring * segment;
            }
            const float4 gradient = SampleVfxGradient(input.GroundGradient.x,
                saturate(radial_distance / max(width * 0.5, 0.0001)));
            input.Color = float4(input.Color.rgb * gradient.rgb,
                                  input.Color.a * gradient.a);
        }
        else if (input.Primitive == 39)
        {
            const float radius = length(p);
            const float outer = input.RingGeometry.y;
            const float edge = input.RingGeometry.z;
            const float aa = max(fwidth(radius), 0.0001);
            const float clip_footprint = 1.0 - smoothstep(outer - aa, outer + aa, radius);
            const float rings = float(input.GapRange.y);
            const float ring_step = outer * 0.42 / max(rings - 1.0, 1.0);
            const float nearest = clamp(round((radius - outer * 0.54) / ring_step),
                                        0.0, rings - 1.0);
            const float ring_distance = abs(radius - (outer * 0.54 + nearest * ring_step));
            const float ring = 1.0 - smoothstep(edge * 0.5 - aa,
                                                edge * 0.5 + aa, ring_distance);
            const float angle = atan2(p.y, p.x) - input.PreviewTiming.y;
            const float spoke_distance = abs(sin(angle * (0.5 * float(input.GapRange.x)))) * radius;
            const float spoke = (1.0 - smoothstep(edge * 0.35 - aa,
                                                  edge * 0.35 + aa, spoke_distance)) *
                                smoothstep(outer * 0.48, outer * 0.58, radius);
            mask = max(ring, spoke * 0.75) * clip_footprint;
            if (input.PreviewTiming.z > 0.0)
                mask *= lerp(1.0, VfxAuthoredMask.Sample(LinearClamp,
                    float3(input.Uv, input.PreviewTiming.z - 1.0)), input.RingGeometry.w);
            input.Color = GroundGradient(input,
                saturate(min(ring_distance, spoke_distance) / max(edge, 0.0001)));
        }
        else if (input.Primitive == 28)
        {
            const float radius = length(p);
            const float angle = abs(atan2(p.x, p.y));
            const float inner = input.RingGeometry.x;
            const float outer = input.RingGeometry.y;
            const float half_angle = input.RingGeometry.w;
            // Safety geometry remains authoritative: all decoration is clipped to it.
            if (radius < inner || radius > outer || angle > half_angle) discard;
            const float aa = max(fwidth(radius), 0.0001);
            const float radial_clip = saturate(min(radius - inner, outer - radius) / aa);
            const float angular_clip = half_angle >= 3.14159265 ? 1.0 : saturate((half_angle - angle) * radius / aa);
            const float band = outer - inner;
            const float marker_radius = inner + band * 0.55;
            const float2 local = p - float2(0, marker_radius);
            const float size = min(0.30, band * 0.15);
            const float width = input.RingGeometry.z;
            // Fixed double chevrons point outwards along the authoritative direction.
            float arrow_distance = GroundMarkerSegmentDistance(local, float2(-size, -size * 0.3), float2(0, size * 0.7));
            arrow_distance = min(arrow_distance, GroundMarkerSegmentDistance(local, float2(size, -size * 0.3), float2(0, size * 0.7)));
            arrow_distance = min(arrow_distance, GroundMarkerSegmentDistance(local, float2(-size, -size * 1.1), float2(0, -size * 0.1)));
            arrow_distance = min(arrow_distance, GroundMarkerSegmentDistance(local, float2(size, -size * 1.1), float2(0, -size * 0.1)));
            const float arrow = 1.0 - smoothstep(width * 0.5, width * 0.5 + aa, arrow_distance);
            const float decoration_radius = size * 1.35;
            const float local_radius = length(local);
            const float local_angle = atan2(local.y, local.x) + input.PreviewTiming.y;
            const float spoke_spacing = 6.28318530718 / float(input.GapRange.x);
            const float spoke_delta = abs(frac(local_angle / spoke_spacing + 0.5) - 0.5) * spoke_spacing;
            const float spoke_distance = abs(sin(spoke_delta)) * local_radius;
            const float spokes = (1.0 - smoothstep(width * 0.2, width * 0.2 + aa, spoke_distance)) *
                smoothstep(size * 0.25, size * 0.4, local_radius) * (1.0 - smoothstep(decoration_radius - aa, decoration_radius, local_radius));
            const float ring_spacing = decoration_radius / float(input.GapRange.y);
            const float nearest_ring = clamp(round(local_radius / ring_spacing), 1.0, float(input.GapRange.y));
            const float ring_distance = abs(local_radius - nearest_ring * ring_spacing);
            const float rings = 1.0 - smoothstep(width * 0.2, width * 0.2 + aa, ring_distance);
            mask = max(arrow, max(spokes, rings) * 0.16) * radial_clip * angular_clip;
            input.Color = GroundGradient(input, saturate(local_radius / max(decoration_radius, 0.0001)));
        }
        else if (input.Primitive == 26 || input.Primitive == 27 || input.Primitive == 29 || input.Primitive == 30)
        {
            const float radius = length(p);
            const float angle = atan2(p.y, p.x);
            const float start_radius = input.RingGeometry.x;
            const float final_radius = input.RingGeometry.y;
            const float width = input.RingGeometry.z;
            const float aa = max(fwidth(radius), 0.0001);
            // Gaps remain in world space while the small tick offset settles.
            float gap_coverage = 1.0;
            for (uint gap = 0; gap < input.GapRange.y; ++gap)
            {
                const float delta = abs(HsWrapAngle(angle - GroundGapAngles[input.GapRange.x + gap]));
                const float gap_distance = (delta - input.RingGeometry.w) * radius;
                if (gap_distance < 0.0) discard;
                gap_coverage = min(gap_coverage, saturate(gap_distance / aa));
            }
            if (input.Primitive == 26 || input.Primitive == 29)
            {
                const float start_edge = 1.0 - smoothstep(width * 0.5, width * 0.5 + aa, abs(radius - start_radius));
                const float final_edge = 1.0 - smoothstep(width * 0.5, width * 0.5 + aa, abs(radius - final_radius));
                const float arc = angle * final_radius;
                const float dash_distance = abs(frac(arc / 0.55 + 0.5) - 0.5) * 0.55;
                const float dash_aa = max(fwidth(arc), 0.0001);
                const float dashed = 1.0 - smoothstep(0.1375 - dash_aa, 0.1375 + dash_aa, dash_distance);
                const float oscillation = 0.5 + 0.5 * cos(input.PreviewTiming.y * 6.28318530718);
                mask = (input.Primitive == 29 ? final_edge : max(start_edge, final_edge * dashed)) * gap_coverage * (0.6 + 0.4 * oscillation);
                input.Color = GroundGradient(input, saturate((radius - start_radius) / (final_radius - start_radius)));
            }
            else
            {
                const uint tick_count = asuint(input.PreviewTiming.z);
                const float settle = smoothstep(0.0, 0.8, input.PreviewTiming.x);
                const float spacing = 6.28318530718 / float(tick_count);
                const float offset = spacing * 0.18 * (1.0 - settle);
                const float tick_angle = round((angle - offset) / spacing) * spacing + offset;
                const float2 radial = float2(cos(tick_angle), sin(tick_angle));
                const float2 tangent = float2(-radial.y, radial.x);
                // A 20 cm radial bar ends at the final boundary; width is 1.2 cm.
                const float2 local = float2(dot(p, tangent), dot(p, radial) - (final_radius - 0.1));
                const float2 q = abs(local) - float2(0.006, 0.1);
                const float distance = length(max(q, 0.0)) + min(max(q.x, q.y), 0.0);
                const float tick_aa = max(fwidth(distance), 0.0001);
                mask = (1.0 - smoothstep(-tick_aa, tick_aa, distance)) * gap_coverage;
                input.Color = GroundGradient(input, saturate((radius - start_radius) / (final_radius - start_radius)));
            }
        }
        else if (input.Primitive == 24 || input.Primitive == 25)
        {
            const float radius = length(p);
            const float inner = input.RingGeometry.x;
            const float outer = input.RingGeometry.y;
            const float edge = input.RingGeometry.z;
            const float band = outer - inner;
            const float distance_to_edge = inner > 0.0 ? min(radius - inner, outer - radius) : outer - radius;
            const float aa = max(fwidth(radius), 0.0001);
            // Discard all safe-space pixels. Neither border glow nor body crosses a gap.
            if (radius < inner || radius > outer) discard;
            const float angle = atan2(p.y, p.x);
            float gap_coverage = 1.0;
            for (uint gap = 0; gap < input.GapRange.y; ++gap)
            {
                float delta = abs(HsWrapAngle(angle - GroundGapAngles[input.GapRange.x + gap]));
                float gap_distance = (delta - input.RingGeometry.w) * radius;
                if (gap_distance < 0.0) discard;
                gap_coverage = min(gap_coverage, saturate(gap_distance / aa));
            }
            const float inside = saturate(distance_to_edge / aa) * gap_coverage;
            if (input.Primitive == 24)
            {
                float leading = 1.0 - smoothstep(edge, edge + aa, outer - radius);
                float trailing_edge = inner > 0.0 ? (1.0 - smoothstep(edge, edge + aa, radius - inner)) * 0.45 : 0.0;
                // Authored wavefront keeps a short, 20 cm inward glow behind the leading edge.
                float trailing_glow = 0.35 * exp(-max(0.0, outer - radius - edge) / 0.20);
                float boundary = max(max(leading, trailing_edge), trailing_glow);
                float phase = frac(CameraTime.w * input.GroundMotion.x);
                float pulse_radius = outer - phase * band * input.GroundMotion.z;
                float pulse = 1.0 - smoothstep(edge * 0.5, edge * 0.5 + aa, abs(radius - pulse_radius));
                mask = max(boundary, pulse * input.GroundMotion.y * (1.0 - phase)) * inside;
                input.Color = GroundGradient(input, saturate(distance_to_edge / max(edge, 0.0001)));
            }
            else
            {
                float radial = (radius - inner) / band;
                float phase = CameraTime.w * input.SegmentMetadata.x;
                float2 flow = float2(cos(angle + radial), sin(angle + radial)) * (radial * 2.0 + phase);
                mask = inside * (0.45 + 0.55 * FlameNoise(flow));
                input.Color = GroundGradient(input, radial);
            }
        }
        else if (input.Primitive == 22 || input.Primitive == 23)
        {
            const float range = input.GroundMotion.x;
            const float half_angle = input.GroundMotion.y;
            const float width = input.GroundMotion.z;
            const float distance = GroundSectorDistance(p,range,half_angle);
            const float aa = max(fwidth(distance),0.0001);
            const float inside = 1.0-smoothstep(-aa,aa,distance);
            const float radius = length(p);
            const float angle = atan2(p.x,p.y);
            if (input.Primitive == 22)
            {
                const float border=1.0-smoothstep(width*0.5-aa,width*0.5+aa,abs(distance));
                const float travel=radius+abs(angle)*0.15- CameraTime.w*input.SegmentMetadata.y;
                const float repeat_distance=abs(frac(travel/input.SegmentMetadata.x+0.5)-0.5)*input.SegmentMetadata.x;
                const float pattern_aa=max(fwidth(travel),0.0001);
                const float marks=(1.0-smoothstep(width*0.5-pattern_aa,width*0.5+pattern_aa,repeat_distance))*inside;
                mask=max(border,marks*0.45);
                input.Color=GroundGradient(input,saturate(abs(distance)/max(width,0.0001)));
            }
            else
            {
                const float pattern=(radius/range+angle/(2.0*half_angle)*0.35-CameraTime.w*input.SegmentMetadata.y)*input.SegmentMetadata.x;
                const float phase=abs(frac(pattern+0.5)-0.5);
                const float pattern_aa=max(fwidth(pattern),0.0001);
                mask=inside*(1.0-smoothstep(0.16-pattern_aa,0.16+pattern_aa,phase));
                input.Color=GroundGradient(input,saturate(radius/range));
            }
        }
        else if (input.Primitive == 20 || input.Primitive == 21)
        {
            // Local coordinates and extents are metres: neither endpoint nor
            // width changes when the border/hatch pattern moves.
            const float2 half_extent = input.GroundMotion.xy;
            const float edge_width = input.GroundMotion.z;
            const float2 q = abs(p) - half_extent;
            const float box_distance = length(max(q,0.0)) + min(max(q.x,q.y),0.0);
            const float aa = max(fwidth(box_distance),0.0001);
            const float inside = 1.0 - smoothstep(-aa,aa,box_distance);
            if (input.Primitive == 20)
            {
                const float border = 1.0 - smoothstep(edge_width*0.5-aa,edge_width*0.5+aa,abs(box_distance));
                const float spacing = input.SegmentMetadata.x;
                const float travel = p.y + half_extent.y + abs(p.x)*0.65 - CameraTime.w*input.SegmentMetadata.y;
                const float repeat_distance = abs(frac(travel/spacing+0.5)-0.5)*spacing;
                const float chevron_aa = max(fwidth(travel),0.0001);
                const float chevron = (1.0-smoothstep(edge_width*0.5-chevron_aa,edge_width*0.5+chevron_aa,repeat_distance))*inside;
                mask=max(border,chevron*0.45);
                input.Color=GroundGradient(input,saturate(abs(box_distance)/max(edge_width,0.0001)));
            }
            else
            {
                const float2 uv=p/(2.0*half_extent)+0.5;
                const float pattern=(uv.y+uv.x*0.35-CameraTime.w*input.SegmentMetadata.y)*input.SegmentMetadata.x;
                const float phase=abs(frac(pattern+0.5)-0.5);
                const float hatch_aa=max(fwidth(pattern),0.0001);
                mask=inside*(1.0-smoothstep(0.16-hatch_aa,0.16+hatch_aa,phase));
                input.Color=GroundGradient(input,saturate(abs(p.x)/half_extent.x));
            }
        }
        else if (input.Primitive == 17)
        {
            mask = FlameDensity(p, input.Progress, true);
        }
        else if (input.Primitive == 18)
        {
            float gradient_coordinate;
            mask = GroundExactRingMask(input, gradient_coordinate);
            input.Color = GroundGradient(input, gradient_coordinate);
        }
        else if (input.Primitive == 19)
        {
            // Slow inward flow is cosmetic and stays inside the exact boundary.
            // The authored alpha/HDR keeps the body less prominent than its edge.
            const float radius = length(p);
            const float angle = atan2(p.y, p.x);
            const float phase = CameraTime.w * input.SegmentMetadata.x;
            const float2 flow = float2(cos(angle + radius), sin(angle + radius)) *
                                (radius * 2.0 + phase);
            const float body = 1.0 - smoothstep(0.72, 0.98, radius);
            mask = body * (0.45 + 0.55 * FlameNoise(flow));
            input.Color = GroundGradient(input, radius);
        }
        else
        {
        float radius = length(p);
        if (input.Primitive == 1)
            mask = 1.0 - smoothstep(0.82, 1.0, radius);
        else if (input.Primitive == 2)
            mask = 1.0 - smoothstep(0.01375, 0.0325, abs(radius - 0.82));
        else if (input.Primitive == 3)
        {
            float angle = abs(atan2(p.x, max(p.y, 0.0001)));
            mask = (1.0 - smoothstep(0.52, 0.64, angle)) *
                   (1.0 - smoothstep(0.82, 1.0, radius)) * step(0.0, p.y);
        }
        else if (input.Primitive == 4)
        {
            float arm = abs(abs(p.x) - (0.25 + 0.45 * (p.y * 0.5 + 0.5)));
            mask = (1.0 - smoothstep(0.06, 0.14, arm)) *
                   (1.0 - smoothstep(0.82, 1.0, radius));
        }
        else if (input.Primitive == 5)
        {
            float ring = 1.0 - smoothstep(0.01125, 0.0275, abs(radius - 0.74));
            float spokes = 1.0 - smoothstep(0.035, 0.09,
                abs(sin(atan2(p.y, p.x) * 4.0)) * radius);
            mask = max(ring, spokes * smoothstep(0.2, 0.3, radius) *
                             (1.0 - smoothstep(0.65, 0.8, radius)));
        }
        else if (input.Primitive == 7)
        {
            float shaft = (1.0 - smoothstep(0.07, 0.15, abs(p.x))) *
                          step(-0.62, p.y) * step(p.y, 0.36);
            float head = (1.0 - smoothstep(0.04, 0.12,
                abs(abs(p.x) - (0.42 - p.y) * 0.48))) *
                step(0.20, p.y) * step(p.y, 0.72);
            mask = max(shaft, head);
        }
        else
        {
            float angle = atan2(p.y, p.x);
            float crack = abs(sin(angle * 7.0 + radius * 11.0 +
                                  sin(angle * 3.0) * 1.8));
            mask = (1.0 - smoothstep(0.1, 0.3, crack)) *
                   smoothstep(0.12, 0.25, radius) *
                   (1.0 - smoothstep(0.82, 1.0, radius));
        }
        }
    }
    else if (renderer == 2)
    {
        float half_width = input.Primitive == 16
            ? lerp(0.08, 0.68, saturate(input.LocalUv.y * 0.5 + 0.5))
            : 0.68;
        float across = 1.0 - smoothstep(half_width, min(half_width + 0.32, 1.0),
                                        abs(input.LocalUv.x));
        float ends = 1.0 - smoothstep(0.82, 1.0, abs(input.LocalUv.y));
        mask = across * ends;
        float repeat = max(input.SegmentMetadata.x, 0.01);
        float scroll = input.SegmentMetadata.y;
        float2 ribbon_uv = float2(input.LocalUv.x * 0.5 + 0.5,
                                  (input.LocalUv.y * 0.5 + 0.5) * repeat + CameraTime.w * scroll);
        uint frame_count = input.FrameGrid.x * input.FrameGrid.y;
        if (frame_count > 1)
        {
            uint frame = min((uint)(input.Progress * frame_count), frame_count - 1u);
            ribbon_uv = (ribbon_uv + float2(frame % input.FrameGrid.x,
                                            frame / input.FrameGrid.x)) /
                        float2(input.FrameGrid);
        }
        mask *= VfxMasks.Sample(MaterialSampler, float3(ribbon_uv, input.Sprite));
        mask *= 1.0 - smoothstep(0.86, 1.0, abs(input.LocalUv.y));
        if (input.Primitive == 13)
            mask *= step(0.42, frac((input.LocalUv.y * 0.5 + 0.5) * 7.0 + CameraTime.w * 5.0));
        else if (input.Primitive == 14)
            mask *= 0.55 + 0.45 * sin((input.LocalUv.y + CameraTime.w * 3.0) * 9.0);
        else if (input.Primitive == 15)
            mask *= 0.6 + 0.4 * step(0.5, frac((input.LocalUv.y * 0.5 + 0.5) * 5.0));
        else if (input.Primitive == 16)
            mask *= saturate(input.LocalUv.y * 0.5 + 0.5);
    }
    if (input.Primitive == 17)
    {
        float core = saturate(1.0 - abs(input.LocalUv.x) * 1.7) * saturate(input.LocalUv.y * 0.5 + 0.5);
        input.Color.rgb = lerp(float3(4.2, 0.12, 0.01), float3(7.0, 2.2, 0.18), core);
    }
    if (mesh && input.AuthoredBallistic != 0)
    {
        const float4 gradient = SampleVfxGradient(input.GroundGradient.x, input.Progress);
        input.Color = float4(gradient.rgb * input.GroundGradient.y, gradient.a * input.Color.a);
    }
    float alpha = input.Color.a * mask;
    if (mesh)
    {
        float3 view_direction = normalize(CameraTime.xyz - input.WorldPosition);
        if (input.Primitive == 11)
        {
            float fresnel_base = 1.0 - saturate(abs(dot(input.Normal, view_direction)));
            alpha *= 0.25 + 0.75 * (fresnel_base * sqrt(fresnel_base));
        }
        // Lighting never feeds alpha; reject before the light-list walk.
        clip(alpha - 0.001);
        HsSurfaceClosure surface=HsMaterialMakeSurfaceClosure(input.Color.rgb,normalize(input.Normal),1.0,0.0,1.0,1.0);
        surface.normal_is_world=true;
        input.Color.rgb=(input.Color.rgb*0.35)+HsLightListEvaluate(surface,input.WorldPosition,
            CameraTime.xyz,1.0,HsLightAllMask,true)*0.65;
    }
    clip(alpha - 0.001);
    if (renderer == 0 || mesh)
    {
        float2 screen_uv = input.Position.xy / ScreenSize.xy;
        const HsSurfaceSample surface = HsLoadSurface(screen_uv);
        if (HsSurfaceValid(surface))
        {
            float3 scene_world = HsSurfaceWorldPosition(surface);
            float scene_depth = dot(scene_world - CameraTime.xyz, CameraForwardSoftness.xyz);
            float particle_depth = dot(input.WorldPosition - CameraTime.xyz, CameraForwardSoftness.xyz);
            alpha *= saturate((scene_depth - particle_depth) / CameraForwardSoftness.w);
        }
    }
    float linear_depth = length(input.WorldPosition - CameraTime.xyz);
    float z = saturate(linear_depth / 180.0);
    float weight = HsOitWeight(alpha, z);
    OitOutput output;
    output.Accumulation = float4(HsFogSurface(input.Color.rgb, input.WorldPosition,
        input.Position.xy) * alpha * weight, alpha * weight);
    output.Revealage = alpha.xxxx;
    return output;
}

// Pool quads (bin 0): camera sprites, ground decals and segments; never renderer 3.
OitOutput ParticleBillboardPS(ParticleOutput input)
{
    return ShadeParticle(input, input.Renderer, false);
}

// Pool meshes (bins 1..8): ParticleDrawBin routes every renderer-3 particle here.
OitOutput ParticleMeshPS(ParticleOutput input)
{
    return ShadeParticle(input, 3u, true);
}

// Persistent ground outputs: GroundRingVS always emits renderer 1.
OitOutput ParticleGroundPS(ParticleOutput input)
{
    return ShadeParticle(input, 1u, false);
}

float4 GroundAddPS(ParticleOutput input) : SV_Target0
{
    float gradient_coordinate;
    float mask;
    if (input.PreviewTiming.y > 0.5 &&
        (input.Primitive == 18 || input.Primitive == 22 || input.Primitive == 24))
        mask = GroundBossSignatureMask(input, gradient_coordinate);
    else if (input.Primitive == 31)
        mask = GroundHexConstellationMask(input, gradient_coordinate);
    else if (input.Primitive == 32)
        mask = GroundCrossRingMask(input, gradient_coordinate);
    else if (input.Primitive == 33)
        mask = GroundBrokenHexMask(input, gradient_coordinate);
    else if (input.Primitive == 34)
        mask = GroundAxialFractureMask(input, gradient_coordinate);
    else if (input.Primitive == 35)
        mask = GroundRepeatingChevronMask(input, gradient_coordinate);
    else if (input.Primitive == 36)
        mask = GroundBrokenCrownMask(input, gradient_coordinate);
    else if (input.Primitive == 37)
        mask = GroundClosedCrownMask(input, gradient_coordinate);
    else
        mask = GroundExactRingMask(input, gradient_coordinate);
    if (input.Primitive == 31 && input.GapRange.y != 0xffffffffu)
        mask *= lerp(1.0, VfxAuthoredMask.Sample(LinearClamp,
                          float3(input.Uv, input.GapRange.y)), input.RingGeometry.w);
    const float4 color = GroundGradient(input, gradient_coordinate);
    const float alpha = color.a * mask;
    clip(alpha - 0.001);
    return float4(HsFogEmission(color.rgb, input.WorldPosition, input.Position.xy) * alpha, alpha);
}

OitOutput OwnerMeshPS(ParticleOutput input)
{
    const float4 gradient = SampleVfxGradient(input.GroundGradient.x, saturate(input.Progress));
    const float alpha = input.Color.a * gradient.a;
    clip(alpha - 0.001);

    const float3 normal = normalize(input.Normal);
    const float3 view_direction = normalize(CameraTime.xyz - input.WorldPosition);
    const float fresnel_base = 1.0 - saturate(abs(dot(normal, view_direction)));
    const float fresnel = fresnel_base * sqrt(fresnel_base);
    const float3 base=gradient.rgb*input.GroundGradient.y;
    HsSurfaceClosure surface=HsMaterialMakeSurfaceClosure(base,normal,1.0,0.0,1.0,1.0);
    surface.normal_is_world=true;
    const float3 direct=HsLightListEvaluate(surface,input.WorldPosition,CameraTime.xyz,1.0,HsLightAllMask,true);
    const float3 color=((base*0.35)+direct*0.65)*(1.0-0.35*saturate(input.SegmentMetadata.x))+
        base*fresnel*input.SegmentMetadata.x;
    const float linear_depth = length(input.WorldPosition - CameraTime.xyz);
    const float z = saturate(linear_depth / 180.0);
    const float weight = HsOitWeight(alpha, z);
    OitOutput output;
    output.Accumulation = float4(HsFogSurface(color, input.WorldPosition, input.Position.xy) * alpha * weight,
        alpha * weight);
    output.Revealage = alpha.xxxx;
    return output;
}

#endif // HS_PROJECT_VFX_GROUND_HLSLI
