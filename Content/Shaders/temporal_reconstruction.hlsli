#ifndef HS_TEMPORAL_RECONSTRUCTION_HLSLI
#define HS_TEMPORAL_RECONSTRUCTION_HLSLI

// Color textures contain working radiance: Cscene * current_pre_exposure.
// Motion is previous_unjittered_uv-current_unjittered_uv, independent of jitter.
// All render texture Loads are clamped to the active rectangle at origin zero;
// allocation capacity can exceed render_extent. History textures use output_extent.
// input.uv and stored output/history are unjittered logical coordinates. Only
// current render samples use current_jitter_uv; history motion is unjittered.
struct HsTemporalInput
{
    float2 uv;
    uint2 render_extent;
    uint2 output_extent;
    float2 current_jitter_uv;
    float current_depth;
    float expected_previous_depth;
    float2 motion_uv;
    float history_confidence;
    float reactive;
    bool moving_actor;
    float current_pre_exposure;
    float previous_pre_exposure;
    bool history_valid;
    float3 current_camera_origin;
    row_major float4x4 current_inverse_unjittered_view_projection;
    row_major float4x4 previous_unjittered_view_projection;
};

bool HsTemporalSkyPreviousUv(HsTemporalInput input, out float2 previous_uv)
{
    float2 unjittered_uv = input.uv;
    float4 world = mul(float4(unjittered_uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0),
                       input.current_inverse_unjittered_view_projection);
    float3 ray = abs(world.w) > 0.000001
        ? world.xyz / world.w - input.current_camera_origin : world.xyz;
    float4 previous_clip = mul(float4(ray, 0.0), input.previous_unjittered_view_projection);
    previous_uv = 0.0;
    if (!all(isfinite(previous_clip)) || previous_clip.w <= 0.0) return false;
    previous_uv = previous_clip.xy / previous_clip.w * float2(0.5, -0.5) + 0.5;
    return all(isfinite(previous_uv));
}

float3 HsTemporalEncode(float3 color)
{
    const float3 ycocg = float3(dot(color, float3(0.25, 0.5, 0.25)),
                                dot(color, float3(0.5, 0.0, -0.5)),
                                dot(color, float3(-0.25, 0.5, -0.25)));
    return ycocg * rcp(1.0 + ycocg.x);
}

float3 HsTemporalDecode(float3 ycocg)
{
    ycocg *= rcp(max(1.0 - ycocg.x, 1e-4));
    const float shared_part = ycocg.x - ycocg.z;
    return max(float3(shared_part + ycocg.y, ycocg.x + ycocg.z, shared_part - ycocg.y), 0.0);
}

float3 HsTemporalSampleHistory(Texture2D<float4> history, SamplerState linear_clamp,
                               float2 uv, float2 extent)
{
    const float2 position = uv * extent;
    const float2 center = floor(position - 0.5) + 0.5;
    const float2 f = position - center;
    const float2 w0 = f * (-0.5 + f * (1.0 - 0.5 * f));
    const float2 w1 = 1.0 + f * f * (-2.5 + 1.5 * f);
    const float2 w2 = f * (0.5 + f * (2.0 - 1.5 * f));
    const float2 w3 = f * f * (-0.5 + 0.5 * f);
    const float2 w12 = w1 + w2;
    const float2 texel = 1.0 / extent;
    const float2 uv0 = (center - 1.0) * texel;
    const float2 uv12 = (center + w2 / w12) * texel;
    const float2 uv3 = (center + 2.0) * texel;
    float4 sum = float4(history.SampleLevel(linear_clamp, uv12, 0).rgb, 1.0) * (w12.x * w12.y);
    sum += float4(history.SampleLevel(linear_clamp, float2(uv12.x, uv0.y), 0).rgb, 1.0) * (w12.x * w0.y);
    sum += float4(history.SampleLevel(linear_clamp, float2(uv0.x, uv12.y), 0).rgb, 1.0) * (w0.x * w12.y);
    sum += float4(history.SampleLevel(linear_clamp, float2(uv3.x, uv12.y), 0).rgb, 1.0) * (w3.x * w12.y);
    sum += float4(history.SampleLevel(linear_clamp, float2(uv12.x, uv3.y), 0).rgb, 1.0) * (w12.x * w3.y);
    return max(sum.rgb / sum.w, 0.0);
}

float4 HsResolveTemporal(HsTemporalInput input, Texture2D<float4> scene_color,
                         Texture2D<float4> history_color_depth, SamplerState linear_clamp)
{
    const bool surface_valid = input.current_depth > 0.0;
    const float2 render_position = (input.uv + input.current_jitter_uv) * float2(input.render_extent);
    const int2 center = clamp(int2(render_position), int2(0, 0), int2(input.render_extent) - 1);
    float3 filtered = 0.0, mean = 0.0, square = 0.0;
    float3 minimum = 3.402823466e+38, maximum = -3.402823466e+38;
    float filter_weight = 0.0;
    [unroll] for (int y = -1; y <= 1; ++y)
    {
        [unroll] for (int x = -1; x <= 1; ++x)
        {
            const int2 coordinate = clamp(center + int2(x, y), int2(0, 0), int2(input.render_extent) - 1);
            const float3 value = HsTemporalEncode(scene_color.Load(int3(coordinate, 0)).rgb);
            const float2 offset = float2(center + int2(x, y)) + 0.5 - render_position;
            const float weight = exp(-2.29 * dot(offset, offset));
            filtered += value * weight;
            filter_weight += weight;
            mean += value;
            square += value * value;
            minimum = min(minimum, value);
            maximum = max(maximum, value);
        }
    }
    filtered /= filter_weight;
    const float4 current = float4(HsTemporalDecode(filtered), surface_valid
        ? (input.moving_actor ? -input.current_depth : input.current_depth) : 0.0);
    const float confidence = surface_valid ? input.history_confidence : 1.0;
    if (!input.history_valid || !(confidence > 0.0) ||
        !(input.previous_pre_exposure > 0.0) || !(input.current_pre_exposure > 0.0)) return current;

    float2 previous_uv = input.uv + input.motion_uv;
    if (!surface_valid && !HsTemporalSkyPreviousUv(input, previous_uv)) return current;
    if (!all(isfinite(previous_uv)) || any(previous_uv < 0.0) || any(previous_uv > 1.0)) return current;
    float3 history = HsTemporalSampleHistory(history_color_depth, linear_clamp, previous_uv,
        float2(input.output_extent)) * (input.current_pre_exposure / input.previous_pre_exposure);
    if (!all(isfinite(history))) return current;
    history = HsTemporalEncode(history);

    mean /= 9.0;
    const float3 deviation = 1.25 * sqrt(max(square / 9.0 - mean * mean, 0.0));
    minimum = max(minimum, mean - deviation);
    maximum = min(maximum, mean + deviation);
    const float3 box_center = 0.5 * (minimum + maximum);
    const float3 box_extent = 0.5 * (maximum - minimum) + 1e-5;
    const float3 units = abs((history - box_center) / box_extent);
    history = box_center + (history - box_center) / max(1.0, max(units.x, max(units.y, units.z)));

    float blend = lerp(0.05, 0.2, saturate(length((previous_uv - input.uv) * float2(input.output_extent)) / 40.0));
    const float4 history_depth = history_color_depth.GatherAlpha(linear_clamp, previous_uv);
    const float4 history_distance = abs(history_depth);
    const float history_back = min(min(history_distance.x, history_distance.y), min(history_distance.z, history_distance.w));
    const float expected = surface_valid ? input.expected_previous_depth : 0.0;
    float uncovered = saturate((history_back - 1.03 * expected) * 20.0 / max(expected, 1e-6));
    if (!input.moving_actor && any(history_depth < 0.0)) uncovered = 1.0;
    filtered = lerp(filtered, mean, uncovered);
    blend = max(max(blend, uncovered), max(1.0 - saturate(confidence), saturate(input.reactive)));
    return float4(HsTemporalDecode(lerp(history, filtered, blend)), current.a);
}

float3 HsSharpenTemporalTaps(float3 center, float3 north, float3 south, float3 east, float3 west,
                             float strength)
{
    float3 minimum = min(center, min(min(north, south), min(east, west)));
    float3 maximum = max(center, max(max(north, south), max(east, west)));
    float3 sharpened = center + saturate(strength) * (center - 0.25 * (north + south + east + west));
    return max(clamp(sharpened, minimum, maximum), 0.0);
}

// Optional output-space sharpening is separate from reconstruction so provider
// sharpening and this stage cannot both be enabled by the same resolved plan.
float3 HsSharpenTemporal(Texture2D<float4> reconstructed, SamplerState linear_clamp,
                        float2 uv, uint2 output_extent, float strength)
{
    float2 texel = 1.0 / float2(output_extent);
    float3 center = reconstructed.SampleLevel(linear_clamp, uv, 0).rgb;
    float3 north = reconstructed.SampleLevel(linear_clamp, uv + float2(0.0, -texel.y), 0).rgb;
    float3 south = reconstructed.SampleLevel(linear_clamp, uv + float2(0.0, texel.y), 0).rgb;
    float3 east = reconstructed.SampleLevel(linear_clamp, uv + float2(texel.x, 0.0), 0).rgb;
    float3 west = reconstructed.SampleLevel(linear_clamp, uv + float2(-texel.x, 0.0), 0).rgb;
    return HsSharpenTemporalTaps(center, north, south, east, west, strength);
}

#endif
