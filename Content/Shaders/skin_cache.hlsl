#include "frame_constants.hlsli"
#include "contact_map.hlsli"

// Skinning packs mesh, clip and vertex count into PassValue (8, 4 and 20 bits)
// and passes the normalized animation time in SceneDrawMaterial.
ByteAddressBuffer SkinSource : register(t0, space3);
struct SkinMatrixElement
{
    row_major float4x4 value;
};
StructuredBuffer<SkinMatrixElement> SkinMatrices : register(t2, space3);
RWByteAddressBuffer SkinOutput : register(u0);
RWByteAddressBuffer SkinBounds : register(u1, space3);

static const uint kSourceVertexStride = 76;
static const uint kDeformedVertexStride = 36;

uint4 LoadBoneIndices(uint base)
{
    const uint2 packed = SkinSource.Load2(base + 24);
    return uint4(packed.x & 0xffffu, packed.x >> 16u,
                 packed.y & 0xffffu, packed.y >> 16u);
}

// Only the affine 3x4 rows are consumed. A zero-weight influence adds a signed
// zero, so skipping it saves its three row fetches without changing the blend.
float3x4 BlendSkinMatrices(uint matrix_base, uint4 bone_indices, float4 bone_weights)
{
    float3x4 skin = (float3x4)SkinMatrices[matrix_base + bone_indices.x].value * bone_weights.x;
    [branch] if (bone_weights.y != 0.0)
        skin += (float3x4)SkinMatrices[matrix_base + bone_indices.y].value * bone_weights.y;
    [branch] if (bone_weights.z != 0.0)
        skin += (float3x4)SkinMatrices[matrix_base + bone_indices.z].value * bone_weights.z;
    [branch] if (bone_weights.w != 0.0)
        skin += (float3x4)SkinMatrices[matrix_base + bone_indices.w].value * bone_weights.w;
    return skin;
}

[numthreads(64, 1, 1)]
void SkinCacheCS(uint3 dispatch_id : SV_DispatchThreadID)
{
    const uint mesh = PassValue & 0xffu;
    const uint clip = (PassValue >> 8u) & 0xfu;
    const uint vertex_count = PassValue >> 12u;
    const uint vertex = dispatch_id.x;
    if (vertex >= vertex_count) return;

    const uint base = vertex * kSourceVertexStride;
    const float3 source_position = asfloat(SkinSource.Load3(base));
    float3 position = source_position;
    float3 normal = asfloat(SkinSource.Load3(base + 12));
    const uint4 bone_indices = LoadBoneIndices(base);
    const float4 bone_weights = asfloat(SkinSource.Load4(base + 32));
    const uint4 tangent_bits = SkinSource.Load4(base + 56);
    float3 tangent = asfloat(tangent_bits.xyz);

    if (mesh == HS_MESH_ARCHER)
    {
        const float3x4 skin = BlendSkinMatrices(0u, bone_indices, bone_weights);
        position = mul(skin, float4(position, 1.0));
        // Match the monster deformation path: blended/sheared skin matrices
        // require the cofactor inverse-transpose for correct normals.
        const float3x3 linear_skin = (float3x3)skin;
        const float3x3 cofactor = float3x3(
            cross(linear_skin[1], linear_skin[2]),
            cross(linear_skin[2], linear_skin[0]),
            cross(linear_skin[0], linear_skin[1]));
        const float determinant = dot(linear_skin[0], cofactor[0]);
        normal = normalize(mul(cofactor, normal) * (determinant < 0.0 ? -1.0 : 1.0));
        tangent = normalize(mul((float3x3)skin, tangent));
    }
    else if (mesh >= HS_MESH_MONSTER_MELEE && mesh <= HS_MESH_BOSS_FINAL)
    {
        const uint asset = mesh - HS_MESH_MONSTER_MELEE;
        const uint4 clip_meta = MonsterClipMeta[asset][min(clip, 4u)];
        const float normalized_time = saturate(asfloat(SceneDrawMaterial));
        const float frame_position =
            normalized_time * max((float)clip_meta.y - 1.0, 0.0);
        const uint frame0 = min((uint)floor(frame_position), clip_meta.y - 1u);
        const uint frame1 = min(frame0 + 1u, clip_meta.y - 1u);
        const float frame_alpha = frac(frame_position);
        const uint matrix_base0 = MonsterAssetMeta[asset].x + clip_meta.x +
                                  frame0 * clip_meta.w;
        const uint matrix_base1 = MonsterAssetMeta[asset].x + clip_meta.x +
                                  frame1 * clip_meta.w;
        const float3x4 skin0 = BlendSkinMatrices(matrix_base0, bone_indices, bone_weights);
        // The last clip frame clamps frame1 to frame0: reuse the blend (lerp(x, x, a) == x).
        float3x4 skin1 = skin0;
        [branch] if (matrix_base1 != matrix_base0)
            skin1 = BlendSkinMatrices(matrix_base1, bone_indices, bone_weights);
        // Cached deformation is the authoritative raster/shadow/history input.
        // Interpolating the two authored matrix frames removes the stepped
        // clip sampling that the legacy VS fallback still uses.
        const float3x4 skin = lerp(skin0, skin1, frame_alpha);
        position = mul(skin, float4(position, 1.0));
        const float3x3 linear_skin = (float3x3)skin;
        const float3x3 cofactor = float3x3(
            cross(linear_skin[1], linear_skin[2]),
            cross(linear_skin[2], linear_skin[0]),
            cross(linear_skin[0], linear_skin[1]));
        const float determinant = dot(linear_skin[0], cofactor[0]);
        normal = normalize(mul(cofactor, normal) * (determinant < 0.0 ? -1.0 : 1.0));
        tangent = normalize(mul(linear_skin, tangent));

        if (mesh == HS_MESH_MONSTER_SUICIDE && clip == HS_CHARACTER_CLIP_DRAW)
        {
            const float progress = normalized_time;
            const float phase = progress * 48.0;
            const float bubble = sin(source_position.x * 43.0 + phase) *
                sin(source_position.y * 37.0 - phase * 0.73) *
                sin(source_position.z * 41.0 + phase * 0.61);
            position += normal * (0.006 * progress * bubble);
        }
    }

    const uint output_base = vertex * kDeformedVertexStride;
    SkinOutput.Store3(output_base, asuint(position));
    SkinOutput.Store3(output_base + 12, asuint(normal));
    SkinOutput.Store3(output_base + 24, asuint(tangent));
}

groupshared float3 BoundMinimum[64];
groupshared float3 BoundMaximum[64];

[numthreads(64, 1, 1)]
void SkinBoundsCS(uint thread_id : SV_GroupIndex)
{
    const uint vertex_count = PassValue >> 12u;
    float3 minimum = float3(3.402823466e+38, 3.402823466e+38, 3.402823466e+38);
    float3 maximum = -minimum;
    for (uint vertex = thread_id; vertex < vertex_count; vertex += 64u)
    {
        const float3 position = asfloat(SkinOutput.Load3(vertex * kDeformedVertexStride));
        minimum = min(minimum, position);
        maximum = max(maximum, position);
    }
    BoundMinimum[thread_id] = minimum;
    BoundMaximum[thread_id] = maximum;
    GroupMemoryBarrierWithGroupSync();

    for (uint width = 32u; width != 0u; width >>= 1u)
    {
        if (thread_id < width)
        {
            BoundMinimum[thread_id] =
                min(BoundMinimum[thread_id], BoundMinimum[thread_id + width]);
            BoundMaximum[thread_id] =
                max(BoundMaximum[thread_id], BoundMaximum[thread_id + width]);
        }
        GroupMemoryBarrierWithGroupSync();
    }
    if (thread_id == 0u)
    {
        const float3 center = (BoundMinimum[0] + BoundMaximum[0]) * 0.5;
        const float radius = length(BoundMaximum[0] - center) + 0.0001;
        SkinBounds.Store4(0, asuint(float4(center, max(radius, 0.0001))));
    }
}

RWByteAddressBuffer ContactMap : register(u2, space3);

static const float kContactReach = 0.4;
// The weight of the body pushes it this far into soft soil.
static const float kSoilSink = 0.05;

void RaiseContact(uint word, float clearance)
{
    ContactMap.InterlockedMax(4u * word, uint(saturate(1.0 - clearance / kContactReach) * 65535.0));
}

float ContactClearance(uint word)
{
    return kContactReach * (1.0 - ContactMap.Load(4u * word) / 65535.0);
}

// PassValue: first word to clear.
[numthreads(256, 1, 1)]
void ContactClearCS(uint3 dispatch_id : SV_DispatchThreadID)
{
    ContactMap.Store(4u * (PassValue + dispatch_id.x), 0u);
}

// Ground position in fine cells from the window corner, then height above the ground.
float3 ContactVertex(uint index)
{
    float s, c;
    sincos(ContactBody.w, s, c);
    float3 p = asfloat(SkinOutput.Load3(index * kDeformedVertexStride));
    p.y += ContactScale.w;
    p *= ContactScale.xyz;
    const int2 corner = (ContactWindow.xy - kCoarseEdge / 2) * (kFineEdge / kCoarseEdge);
    const float2 world = ContactBody.xz + float2(p.x * c + p.z * s, -p.x * s + p.z * c);
    return float3(world / kSoilCellMetres - float2(corner), p.y);
}

// PassValue: triangle count. SkinSource holds the indices.
[numthreads(64, 1, 1)]
void ContactProjectCS(uint3 dispatch_id : SV_DispatchThreadID)
{
    if (dispatch_id.x >= PassValue) return;
    const uint3 indices = SkinSource.Load3(12u * dispatch_id.x);
    const float3 v[3] = {ContactVertex(indices.x), ContactVertex(indices.y), ContactVertex(indices.z)};
    for (uint corner = 0; corner < 3; ++corner)
    {
        const int2 cell = int2(floor(v[corner].xy));
        if (any(cell < 0) || any(cell >= kFineEdge)) continue;
        RaiseContact(kCoarseBase + (cell.y >> 3) * kCoarseEdge + (cell.x >> 3), v[corner].z);
        RaiseContact(kFineBase + cell.y * kFineEdge + cell.x, v[corner].z);
    }
    if (min(v[0].z, min(v[1].z, v[2].z)) > kSoilSink) return;
    const float2 e1 = v[1].xy - v[0].xy, e2 = v[2].xy - v[0].xy;
    const float area = e1.x * e2.y - e1.y * e2.x;
    if (abs(area) < 1e-4) return;
    const int2 low = max(int2(ceil(min(v[0].xy, min(v[1].xy, v[2].xy)) - 0.5)), 0);
    const int2 high = min(int2(floor(max(v[0].xy, max(v[1].xy, v[2].xy)) - 0.5)), kFineEdge - 1);
    for (int y = low.y; y <= high.y; ++y)
        for (int x = low.x; x <= high.x; ++x)
        {
            const float2 p = float2(x, y) + 0.5 - v[0].xy;
            const float2 b = float2(p.x * e2.y - p.y * e2.x, e1.x * p.y - e1.y * p.x) / area;
            if (any(b < 0.0) || b.x + b.y > 1.0) continue;
            RaiseContact(kFineBase + y * kFineEdge + x, v[0].z + b.x * (v[1].z - v[0].z) + b.y * (v[2].z - v[0].z));
        }
}

// Presses the touching parts of the body into the soil and raises a rim around them.
[numthreads(8, 8, 1)]
void ContactSoilCS(uint3 dispatch_id : SV_DispatchThreadID)
{
    const int2 texel = int2(dispatch_id.xy);
    float lowest = kContactReach;
    for (int corner = 0; corner < 4; ++corner)
    {
        const int2 coarse = clamp(texel + int2(corner & 1, corner >> 1) * 8 - 4, 0, kFineEdge - 1) >> 3;
        lowest = min(lowest, ContactClearance(kCoarseBase + coarse.y * kCoarseEdge + coarse.x));
    }
    if (lowest >= kSoilSink) return;
    float press = 0.0, near = 0.0;
    for (int y = -2; y <= 2; ++y)
        for (int x = -2; x <= 2; ++x)
        {
            const int2 fine = clamp(texel + int2(x, y), 0, kFineEdge - 1);
            const float touch = saturate(1.0 - ContactClearance(kFineBase + fine.y * kFineEdge + fine.x) / kSoilSink);
            press += touch * (3 - abs(x)) * (3 - abs(y)) / 81.0;
            near = max(near, touch);
        }
    if (near <= 0.0) return;
    const float value = press - 0.35 * near * (1.0 - press);
    const int2 cell = (ContactWindow.xy - kCoarseEdge / 2) * (kFineEdge / kCoarseEdge) + texel;
    const uint address = HsSoilAddress(cell);
    const uint stored = ContactMap.Load(address);
    const float old = HsContactAge(stored, cell, 11, ContactStep.z) < 30.0 ? HsUnpackDent(stored) : 0.0;
    if (value < 0.0 ? old > 0.0 || value > 0.9 * old : value < 0.9 * old) return;
    const float merged = value < 0.0 ? min(old, value) : max(old, value);
    ContactMap.Store(address, uint(int(round(merged * 127.0))) << 24u | HsContactStamp(cell, 11, ContactStep.z));
}

// Trampled grass rises slowly back over 16 s; the blade's drop follows the square of its lean.
float GrassRebound(float age)
{
    return sqrt(1.0 - smoothstep(0.0, 16.0, age));
}

[numthreads(8, 8, 1)]
void ContactGrassCS(uint3 dispatch_id : SV_DispatchThreadID)
{
    const int2 from_center = ((int2(dispatch_id.xy) - ContactWindow.xy + kGrassEdge / 2) & (kGrassEdge - 1)) - kGrassEdge / 2;
    const int2 cell = ContactWindow.xy + from_center;
    const uint address = HsGrassAddress(cell);
    const uint4 stored = ContactMap.Load4(address);
    const float age = HsContactAge(stored.w, cell, 9, ContactStep.z);
    const bool touched = age < kContactUntouched;
    const bool under_body = all(abs(from_center) <= kCoarseEdge / 2 + 3);
    if (!touched && !under_body)
    {
        if (any(stored != 0u)) ContactMap.Store4(address, uint4(0, 0, 0, 0));
        return;
    }
    const float2 pressed = touched ? HsUnpackLean(stored.z) : 0.0;
    const float2 standing = pressed * GrassRebound(age);
    uint4 next = uint4(HsPackLean(standing), touched ? stored.x : 0u, HsPackLean(pressed), touched ? stored.w : 0u);
    if (under_body)
    {
        const int2 coarse = from_center + kCoarseEdge / 2;
        float best = 0.0;
        float2 push = 0.0;
        for (int y = -4; y <= 4; ++y)
            for (int x = -4; x <= 4; ++x)
            {
                const int2 body = coarse + int2(x, y);
                if (any(body < 0) || any(body >= kCoarseEdge)) continue;
                const float closeness = ContactMap.Load(4u * (kCoarseBase + body.y * kCoarseEdge + body.x)) / 65535.0;
                const float weight = closeness - length(float2(x, y)) / 5.0;
                if (weight <= 0.0) continue;
                best = max(best, weight);
                push -= weight * weight * float2(x, y);
            }
        // A body flattens grass long before it reaches the ground.
        const float flat = saturate(4.0 * best);
        if (flat > 0.08 && flat >= 0.9 * length(standing))
        {
            const float push_length = length(push);
            if (push_length > 1.0) push /= push_length;
            // A passing body drags the grass along; a still one only parts it.
            push = 0.5 * push + ContactStep.xy + 0.05 * float2(sin(ContactBody.w), cos(ContactBody.w));
            const float2 lean = lerp(standing, normalize(push) * flat, 1.0 - exp(-40.0 * ContactStep.w));
            next.x = next.z = HsPackLean(lean);
            next.w = HsContactStamp(cell, 9, ContactStep.z);
        }
    }
    ContactMap.Store4(address, next);
}
