// Output-resolution, pre-exposed scene-linear effects. Display transforms and
// UI encoding remain in the existing post graph. Primary algorithm references:
// GPU Gems 3 chapters 27/28; GPU Gems 2 chapter24 (3D LUT sampling/shaping).
#include "hdr_post_abi.hlsli"
// Prepare limits the radius to32. Cooperative loading keeps foreground dilation
// from issuing one global texture read for every candidate at every pixel.
groupshared float CoCTile[72 * 72];
groupshared uint CoCTileMaximum;
groupshared uint CoCNeighborNear;

int2 OutputPixel(float2 uv)
{
    return clamp(int2(uv * OutputSize.xy), int2(0, 0), int2(OutputSize.xy) - 1);
}
float2 OutputUv(uint2 pixel) { return (float2(pixel) + 0.5) * OutputSize.zw; }
float3 FiniteRadiance(float3 value)
{
    return float3(isfinite(value.x) ? clamp(value.x, 0.0, 65504.0) : 0.0,
                  isfinite(value.y) ? clamp(value.y, 0.0, 65504.0) : 0.0,
                  isfinite(value.z) ? clamp(value.z, 0.0, 65504.0) : 0.0);
}
// Front selection needs only depth; motion/history are fetched once, for the
// selected texel, instead of for all four candidates.
float LoadRenderGuideDepth(int2 pixel, out bool transparent)
{
    const int3 location = int3(pixel, 0);
    float depth = OpaqueDepth.Load(location);
    transparent = false;
    if (Options.y != 0u)
    {
        const float hero_depth = TransparentDepth.Load(location);
        if (hero_depth > depth && TransparentClassification.Load(location).z > 0.0)
        {
            depth = hero_depth;
            transparent = true;
        }
    }
    return depth;
}
float4 LoadRenderGuide(int2 pixel, float depth, bool transparent)
{
    const int3 location = int3(pixel, 0);
    float2 motion;
    float confidence;
    if (transparent)
    {
        motion = TransparentMotion.Load(location);
        confidence = TransparentHistory.Load(location).y;
    }
    else
    {
        motion = OpaqueMotion.Load(location);
        confidence = OpaqueHistory.Load(location).y;
    }
    const bool valid = FrameParameters.y > 0.0 && confidence > 0.0 && all(isfinite(motion));
    return float4(depth, valid ? motion : 0.0, valid ? saturate(confidence) : 0.0);
}
[numthreads(8, 8, 1)]
void HdrPostGuidesCS(uint3 dispatch : SV_DispatchThreadID)
{
    if (any(dispatch.xy >= uint2(OutputSize.xy))) return;
    // Color/history coordinates are unjittered; current deformation guides are
    // in jittered render coordinates. Select actual nearest front from 2x2.
    const float2 render_position = (OutputUv(dispatch.xy) + JitterUv.xy) * RenderSize.xy - 0.5;
    const int2 first = int2(floor(render_position));
    int2 selected_pixel = clamp(first, int2(0, 0), int2(RenderSize.xy) - 1);
    bool selected_transparent;
    float selected_depth = LoadRenderGuideDepth(selected_pixel, selected_transparent);
    [unroll] for (uint index = 1u; index < 4u; ++index)
    {
        const int2 pixel = clamp(first + int2(index & 1u, index >> 1u), int2(0, 0), int2(RenderSize.xy) - 1);
        bool candidate_transparent;
        const float candidate_depth = LoadRenderGuideDepth(pixel, candidate_transparent);
        if (candidate_depth > selected_depth)
        {
            selected_depth = candidate_depth;
            selected_transparent = candidate_transparent;
            selected_pixel = pixel;
        }
    }
    float4 selected = LoadRenderGuide(selected_pixel, selected_depth, selected_transparent);
    const float2 raster_uv = (float2(selected_pixel) + 0.5) * RenderSize.zw;
    float distance = 1000000.0; // Infinite sky is outside the finite focus plane.
    if (selected.x > 0.0)
    {
        const float4 relative = mul(float4(raster_uv * float2(2, -2) + float2(-1, 1), selected.x, 1),
                                   InverseJitteredViewProjection);
        if (all(isfinite(relative)) && relative.w != 0.0)
            distance = max(dot(relative.xyz / relative.w - CameraRelativePosition.xyz, CameraForward.xyz), 0.0);
    }
    else if (FrameParameters.y > 0.0)
    {
        const float4 near_relative = mul(float4(raster_uv * float2(2,-2) + float2(-1,1),1,1),
            InverseJitteredViewProjection);
        if (all(isfinite(near_relative)) && near_relative.w != 0.0)
        {
            const float3 direction = normalize(near_relative.xyz / near_relative.w - CameraRelativePosition.xyz);
            const float4 previous = mul(float4(direction,0),PreviousUnjitteredViewProjection);
            if (all(isfinite(previous)) && previous.w > 0.0)
            {
                const float2 previous_uv = previous.xy / previous.w * float2(0.5,-0.5) + 0.5;
                if (all(previous_uv >= 0.0) && all(previous_uv < 1.0))
                {
                    selected.yz = previous_uv - (raster_uv - JitterUv.xy);
                    selected.w = 1.0;
                }
            }
        }
    }
    GuideOutput[dispatch.xy] = float4(distance, selected.yzw);
    if (Options.w != 0u)
    {
        // Thin-lens circle diameter = f^2/(N*(focus-f)) * (z-focus)/z.
        // Store signed radius in display pixels: foreground negative, far positive.
        const float radius = 0.5 * Lens.y * Lens.y / (Lens.z * (Lens.x - Lens.y)) *
            (distance - Lens.x) / max(distance, Lens.y) * OutputSize.x / Lens.w;
        CoCOutput[dispatch.xy] = clamp(radius, -EffectParameters.x, EffectParameters.x);
    }
    if (Options.x != 0u)
    {
        // selected_transparent is exactly the transparent-front test above.
        float2 normal;
        if (selected_transparent) normal = TransparentClassification.Load(int3(selected_pixel,0)).xy;
        else normal = OpaqueNormal.Load(int3(selected_pixel,0));
        NormalOutput[dispatch.xy] = normal;
    }
}
// PixelFootprint(depth) is depth times a dispatch-uniform factor. Callers
// evaluate this once per thread instead of two matrix transforms per tap.
float PixelFootprintScale()
{
    // Use the live rendering projection for rejection. The independent
    // physical lens controls CoC and must not stand in for the render FOV.
    const float4 a = mul(float4(0, 0, 1, 1), InverseJitteredViewProjection);
    const float4 b = mul(float4(2.0 * OutputSize.z, 0, 1, 1), InverseJitteredViewProjection);
    const float3 ray_a = a.xyz / a.w - CameraRelativePosition.xyz;
    const float3 ray_b = b.xyz / b.w - CameraRelativePosition.xyz;
    const float forward_a = dot(ray_a, CameraForward.xyz), forward_b = dot(ray_b, CameraForward.xyz);
    return forward_a > 0.0 && forward_b > 0.0 ? length(ray_a / forward_a - ray_b / forward_b) : 0.0;
}
// relative is InverseJitteredViewProjection applied to a far-plane raster point.
float3 ViewRayFromRelative(float4 relative)
{
    const float3 ray = relative.xyz / relative.w - CameraRelativePosition.xyz;
    return ray / dot(ray,CameraForward.xyz);
}
float3 DecodeNormal(float2 oct)
{
    float3 normal = float3(oct,1.0-abs(oct.x)-abs(oct.y));
    if (normal.z < 0.0)
        normal.xy = (1.0-abs(normal.yx))*float2(normal.x<0.0?-1.0:1.0,normal.y<0.0?-1.0:1.0);
    return normalize(normal);
}
[numthreads(8, 8, 1)]
void HdrPostMotionBlurCS(uint3 dispatch : SV_DispatchThreadID)
{
    if (any(dispatch.xy >= uint2(OutputSize.xy))) return;
    const float2 uv = OutputUv(dispatch.xy);
    const float4 guide = DisplayGuide.Load(int3(dispatch.xy, 0));
    const float3 center = FiniteRadiance(SourceHdr.Load(int3(dispatch.xy, 0)).rgb);
    const float2 velocity = guide.yz * FrameParameters.z;
    // Taps offset by |velocity * time| with |time| < 0.5. Under one pixel of
    // velocity per axis every tap loads this pixel, so the loop can only average
    // copies of center; invalid history always resolves to center.
    if (guide.w <= 0.0 || all(abs(velocity) * OutputSize.xy < 1.0))
    {
        ColorOutput[dispatch.xy] = float4(center, 1);
        return;
    }
    float3 color = 0.0; float normalization = 0.0;
    const float3 normal = DecodeNormal(DisplayNormal.Load(int3(dispatch.xy,0)));
    // The unprojected far-plane point is affine in raster UV, so each tap's
    // point is ray_origin + time * ray_step (one MAD per row, no 4x4 multiply).
    const float4 ray_origin = mul(float4((uv + JitterUv.xy) * float2(2,-2) + float2(-1,1), 1, 1),
                                  InverseJitteredViewProjection);
    const float4 ray_step = mul(float4(velocity * float2(2,-2), 0, 0), InverseJitteredViewProjection);
    const float plane_distance = guide.x * dot(normal,ViewRayFromRelative(ray_origin));
    const float footprint_scale = PixelFootprintScale();
    const float inverse_taps = 1.0 / float(Options.x);
    [loop] for (uint index = 0u; index < Options.x; ++index)
    {
        const float time = (float(index) + 0.5) * inverse_taps - 0.5;
        const float2 sample_uv = uv + velocity * time;
        if (any(sample_uv < 0.0) || any(sample_uv >= 1.0)) continue;
        const int2 sample_pixel = OutputPixel(sample_uv);
        const float sampled_depth = DisplayGuide.Load(int3(sample_pixel, 0)).x;
        const float denominator = dot(normal,ViewRayFromRelative(ray_origin + ray_step * time));
        const float expected_depth = guide.x == 1000000.0 ? guide.x : plane_distance / denominator;
        // Reject against the actual front's tangent plane. Neighbor depths from
        // different objects cannot enlarge this footprint or defeat rejection.
        if (!isfinite(expected_depth) || expected_depth <= 0.0 ||
            abs(sampled_depth-expected_depth) > expected_depth * footprint_scale) continue;
        // Match the tested guide texel. Filtering across an untested depth edge
        // would reintroduce foreground/background radiance after rejection.
        color += FiniteRadiance(SourceHdr.Load(int3(sample_pixel, 0)).rgb);
        normalization += 1.0;
    }
    ColorOutput[dispatch.xy] = float4(normalization > 0.0 ? color / normalization : center, 1);
}
// One 8x8 group per dilate tile: the largest near radius in the tile, 0 when
// none is positive. Out-of-range pixels count as 0, as in the dilate apron.
[numthreads(8, 8, 1)]
void HdrPostCoCTilesCS(uint3 dispatch : SV_DispatchThreadID, uint3 group : SV_GroupID,
                       uint3 local : SV_GroupThreadID)
{
    if (local.x == 0u && local.y == 0u) CoCTileMaximum = 0u;
    GroupMemoryBarrierWithGroupSync();
    const float near_radius = any(dispatch.xy >= uint2(OutputSize.xy)) ? 0.0 :
        max(-SignedCoC.Load(int3(dispatch.xy, 0)), 0.0);
    // Positive floats order as uints; a -0.0 bit pattern would not.
    if (near_radius > 0.0) InterlockedMax(CoCTileMaximum, asuint(near_radius));
    GroupMemoryBarrierWithGroupSync();
    if (local.x == 0u && local.y == 0u) CoCTileOutput[group.xy] = asfloat(CoCTileMaximum);
}
[numthreads(8, 8, 1)]
void HdrPostDilateCS(uint3 dispatch : SV_DispatchThreadID, uint3 group : SV_GroupID,
                     uint3 local : SV_GroupThreadID)
{
    const int budget = int(ceil(EffectParameters.x));
    const uint tile_width = 8u + 2u * uint(budget);
    const int2 tile_origin = int2(group.xy * 8u) - budget;
    if (local.x == 0u && local.y == 0u) { CoCTileMaximum = 0u; CoCNeighborNear = 0u; }
    GroupMemoryBarrierWithGroupSync();
    // The apron spans pixels [8g - budget, 8g + 7 + budget], i.e. exactly tiles
    // g - reach .. g + reach with reach = ceil(budget / 8) (5x5 at 12 px). Tiles
    // past the active extent hold stale data and map to zero apron texels.
    const int reach = (budget + 7) / 8;
    const uint neighbor_width = 2u * uint(reach) + 1u;
    const int2 last_tile = (int2(OutputSize.xy) - 1) / 8;
    [loop] for (uint neighbor = local.y * 8u + local.x; neighbor < neighbor_width * neighbor_width; neighbor += 64u)
    {
        const int2 tile = int2(group.xy) - reach + int2(neighbor % neighbor_width, neighbor / neighbor_width);
        if (all(tile >= 0) && all(tile <= last_tile) && CoCTileMax.Load(int3(tile, 0)) > 0.0)
            InterlockedOr(CoCNeighborNear, 1u);
    }
    GroupMemoryBarrierWithGroupSync();
    // Without a positive apron radius the search below can only produce 0.
    // Barriers stay in uniform control flow; the apron loop just runs empty.
    const bool near_present = CoCNeighborNear != 0u;
    const uint apron_texels = near_present ? tile_width * tile_width : 0u;
    float lane_maximum = 0.0;
    [loop] for (uint index = local.y * 8u + local.x; index < apron_texels; index += 64u)
    {
        const int2 pixel = tile_origin + int2(index % tile_width,index / tile_width);
        CoCTile[index] = any(pixel < 0) || any(pixel >= int2(OutputSize.xy)) ? 0.0 :
            max(-SignedCoC.Load(int3(pixel,0)),0.0);
        lane_maximum = max(lane_maximum, CoCTile[index]);
    }
    InterlockedMax(CoCTileMaximum, asuint(lane_maximum));
    GroupMemoryBarrierWithGroupSync();
    if (any(dispatch.xy >= uint2(OutputSize.xy))) return;
    if (!near_present) { ForegroundOutput[dispatch.xy] = 0.0; return; }
    float radius = 0.0;
    // No source circle in this tile can reach beyond its largest radius.
    const float tile_maximum = asfloat(CoCTileMaximum);
    const int search_budget = min(budget, int(ceil(tile_maximum)));
    [loop] for (int y = -search_budget; y <= search_budget; ++y)
    {
        // x*x+y*y <= r*r <= tile_maximum^2 bounds each row to a disk chord. The
        // small bias only admits extra columns, which the exact test still rejects.
        const int row_budget = min(search_budget,
            int(sqrt(max(tile_maximum * tile_maximum - float(y * y), 0.0)) + 0.01));
        [loop] for (int x = -row_budget; x <= row_budget; ++x)
        {
            const int2 tile_pixel = int2(local.xy) + budget + int2(x,y);
            const float near_radius = CoCTile[uint(tile_pixel.y) * tile_width + uint(tile_pixel.x)];
            if (float(x*x + y*y) <= near_radius * near_radius) radius = max(radius, near_radius);
        }
    }
    ForegroundOutput[dispatch.xy] = radius;
}
// Golden-angle disk: float3(cos(i*2.39996323), sin(i*2.39996323), 1) *
// sqrt((i+0.5)/32), folded at compile time instead of per-tap sin/cos/sqrt.
static const float3 DoFDisk[32] =
{
    float3(0.125000000, 0.000000000, 0.125000000),
    float3(-0.159645045, 0.146247939, 0.216506351),
    float3(0.024436233, -0.278438271, 0.279508497),
    float3(0.201222239, 0.262458779, 0.330718914),
    float3(-0.369267557, -0.065318232, 0.375000000),
    float3(0.349802466, -0.222515695, 0.414578099),
    float3(-0.117002080, 0.435241902, 0.450693909),
    float3(-0.223135653, -0.429634124, 0.484122918),
    float3(0.484115115, 0.176798065, 0.515388203),
    float3(-0.503641109, 0.207895727, 0.544862368),
    float3(0.242788296, -0.518824482, 0.572821962),
    float3(0.179414372, 0.572001296, 0.599478940),
    float3(-0.540757005, -0.313379740, 0.625000000),
    float3(0.634369524, -0.139464358, 0.649519053),
    float3(-0.387145847, 0.550675125, 0.673145601),
    float3(-0.089439652, -0.690199644, 0.695970545),
    float3(0.549071755, 0.462758261, 0.718070331),
    float3(-0.738878471, 0.030554941, 0.739509973),
    float3(0.538955128, -0.536332332, 0.760345316),
    float3(-0.036058190, 0.779791515, 0.780624750),
    float3(-0.512817529, -0.614526796, 0.800390530),
    float3(0.812359593, 0.109301839, 0.819679816),
    float3(-0.688310643, 0.478908612, 0.838525492),
    float3(0.188086063, -0.836061381, 0.856956825),
    float3(0.435033261, 0.759191058, 0.875000000),
    float3(-0.850448409, -0.271316244, 0.892678554),
    float3(0.826102404, -0.381680257, 0.910013736),
    float3(-0.357888208, 0.855155559, 0.927024811),
    float3(-0.319407328, -0.888033760, 0.943729304),
    float3(0.849908632, 0.446688166, 0.960143218),
    float3(-0.944034648, 0.248844495, 0.976281209),
    float3(0.536595815, -0.834529766, 0.992156742)
};
[numthreads(8, 8, 1)]
void HdrPostDoFCS(uint3 dispatch : SV_DispatchThreadID)
{
    if (any(dispatch.xy >= uint2(OutputSize.xy))) return;
    const float2 uv = OutputUv(dispatch.xy);
    const float center_coc = SignedCoC.Load(int3(dispatch.xy, 0));
    const float center_depth = DisplayGuide.Load(int3(dispatch.xy, 0)).x;
    const float3 center = FiniteRadiance(SourceHdr.Load(int3(dispatch.xy, 0)).rgb);
    const float gather_radius = max(max(center_coc, 0.0), ForegroundRadius.Load(int3(dispatch.xy, 0)));
    if (gather_radius == 0.0) { ColorOutput[dispatch.xy] = float4(center, 1); return; }
    float3 near_color = 0.0, far_color = 0.0;
    float near_weight = 0.0, far_weight = 0.0;
    const uint taps = 32u;
    const float center_footprint = center_depth * PixelFootprintScale();
    [loop] for (uint index = 0u; index < taps; ++index)
    {
        const float2 offset = DoFDisk[index].xy * gather_radius;
        const float2 sample_uv = uv + offset * OutputSize.zw;
        if (any(sample_uv < 0.0) || any(sample_uv >= 1.0)) continue;
        const int2 pixel = OutputPixel(sample_uv);
        const float coc = SignedCoC.Load(int3(pixel, 0));
        const float depth = DisplayGuide.Load(int3(pixel, 0)).x;
        const float3 sample_color = FiniteRadiance(SourceHdr.Load(int3(pixel, 0)).rgb);
        const float distance_pixels = DoFDisk[index].z * gather_radius; // length(offset)
        const float near_radius = max(-coc, 0.0);
        if (near_radius > 0.0 && distance_pixels < near_radius && depth <= center_depth + center_footprint)
        {
            const float aperture_weight = 1.0 / max(near_radius * near_radius, 1.0);
            near_color += sample_color * aperture_weight; near_weight += aperture_weight;
        }
        if (center_coc > 0.0 && coc > 0.0 && distance_pixels < min(center_coc, coc) &&
            depth >= center_depth - center_footprint)
        {
            far_color += sample_color; far_weight += 1.0;
        }
    }
    // Coverage accumulated the same aperture weights as near_weight.
    const float near_coverage = near_weight * gather_radius * gather_radius / float(taps);
    const float3 far_result = far_weight > 0.0 ? far_color / far_weight : center;
    const float3 near_result = near_weight > 0.0 ? near_color / near_weight : far_result;
    ColorOutput[dispatch.xy] = float4(lerp(far_result, near_result, saturate(near_coverage)), 1);
}
// Callers whose input is already FiniteRadiance-bounded skip the re-clamp.
float3 ShapeFiniteHdr(float3 value) { return log2(1.0 + value) / EffectParameters.y; }
float3 ShapeHdr(float3 value) { return ShapeFiniteHdr(FiniteRadiance(value)); }
float3 UnshapeHdr(float3 value) { return exp2(saturate(value) * EffectParameters.y) - 1.0; }
float3 GradeInput(uint2 pixel)
{
    const int2 location = int2(pixel);
    const float3 center = FiniteRadiance(SourceHdr.Load(int3(location, 0)).rgb);
    if (FrameParameters.w <= 0.0) return center;
    // Exactly HsSharpenTemporal's five-tap math at display pixel centers, using
    // active-rectangle Loads so a larger persistent allocation cannot leak in.
    const int2 last = int2(OutputSize.xy) - 1;
    const float3 north = FiniteRadiance(SourceHdr.Load(int3(clamp(location + int2(0,-1),0,last),0)).rgb);
    const float3 south = FiniteRadiance(SourceHdr.Load(int3(clamp(location + int2(0,1),0,last),0)).rgb);
    const float3 east = FiniteRadiance(SourceHdr.Load(int3(clamp(location + int2(1,0),0,last),0)).rgb);
    const float3 west = FiniteRadiance(SourceHdr.Load(int3(clamp(location + int2(-1,0),0,last),0)).rgb);
    const float3 minimum = min(center,min(min(north,south),min(east,west)));
    const float3 maximum = max(center,max(max(north,south),max(east,west)));
    const float3 sharpened = center+saturate(FrameParameters.w)*(center-0.25*(north+south+east+west));
    return max(clamp(sharpened,minimum,maximum),0.0);
}
[numthreads(4, 4, 4)]
void HdrPostLutInitCS(uint3 dispatch : SV_DispatchThreadID)
{
    if (any(dispatch >= Options.z)) return;
    const float3 scene = UnshapeHdr(float3(dispatch) / float(Options.z - 1u));
    // Current ToneMapPS has no artistic grade. Identity defaults preserve it;
    // explicit scene-linear lift/gain and contrast around middle gray are baked.
    const float3 lifted = max(scene + GradeLift.xyz, 0.0);
    const float3 graded = pow(lifted / 0.18, GradeContrast.xyz) * 0.18 * GradeGain.xyz;
    // Store the shaped result, so the identity lattice remains exactly linear
    // under trilinear interpolation and does not bend HDR between LUT nodes.
    LutOutput[dispatch] = float4(ShapeHdr(graded), 1);
}
[numthreads(8, 8, 1)]
void HdrPostGradeCS(uint3 dispatch : SV_DispatchThreadID)
{
    if (any(dispatch.xy >= uint2(OutputSize.xy))) return;
    // GradeInput returns FiniteRadiance values or a clamp between them.
    const float3 coordinate = ShapeFiniteHdr(GradeInput(dispatch.xy));
    // Texture samples address texel centers; compensate all three axes.
    const float3 lut_uv = (coordinate * float(Options.z - 1u) + 0.5) / float(Options.z);
    const float3 shaped = GradeLut.SampleLevel(LinearClamp, lut_uv, 0).rgb;
    ColorOutput[dispatch.xy] = float4(FiniteRadiance(UnshapeHdr(shaped)), 1);
}
