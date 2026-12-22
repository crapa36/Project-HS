#ifndef HS_TRIANGLE_SAMPLE_HLSLI
#define HS_TRIANGLE_SAMPLE_HLSLI

struct HsTriangleSample
{
    bool valid;
    float3 barycentric;
    float3 dx;
    float3 dy;
    float clipW;
};

float HsTriangleClipAbsMax(float4 clip)
{
    return max(max(abs(clip.x), abs(clip.y)),
               max(abs(clip.z), abs(clip.w)));
}

HsTriangleSample HsSampleTriangle(float4 clip0, float4 clip1, float4 clip2,
                                  float2 sampleNdc, float2 viewportExtent)
{
    HsTriangleSample result = (HsTriangleSample)0;
    if (!all(isfinite(clip0)) || !all(isfinite(clip1)) || !all(isfinite(clip2)))
        return result;

    const float commonScale = max(max(HsTriangleClipAbsMax(clip0),
                                      HsTriangleClipAbsMax(clip1)),
                                  HsTriangleClipAbsMax(clip2));
    if (commonScale == 0.0)
        return result;

    clip0 /= commonScale;
    clip1 /= commonScale;
    clip2 /= commonScale;

    const float3 one = float3(1.0, 1.0, 1.0);
    const float3 v = float3(clip0.x - sampleNdc.x * clip0.w,
                            clip1.x - sampleNdc.x * clip1.w,
                            clip2.x - sampleNdc.x * clip2.w);
    const float3 u = float3(clip0.y - sampleNdc.y * clip0.w,
                            clip1.y - sampleNdc.y * clip1.w,
                            clip2.y - sampleNdc.y * clip2.w);

    const float3 cofactors = cross(v, u);
    const float determinant = cofactors.x + cofactors.y + cofactors.z;
    if (!isfinite(determinant) || determinant == 0.0)
        return result;

    const float3 barycentric = cofactors / determinant;
    if (!all(isfinite(barycentric)))
        return result;

    const float3 clipWVertices = float3(clip0.w, clip1.w, clip2.w);
    const float sampleWNormalized = dot(barycentric, clipWVertices);
    if (!isfinite(sampleWNormalized) || sampleWNormalized <= 0.0)
        return result;

    const float sampleW = sampleWNormalized * commonScale;
    if (!isfinite(sampleW) || sampleW <= 0.0)
        return result;

    const float3 dNdcX =
        cross(u, one) * (sampleWNormalized / determinant);
    const float3 dNdcY =
        cross(one, v) * (sampleWNormalized / determinant);
    const float3 dPixelX = dNdcX * (2.0 / viewportExtent.x);
    const float3 dPixelY = dNdcY * (-2.0 / viewportExtent.y);
    if (!all(isfinite(dPixelX)) || !all(isfinite(dPixelY)))
        return result;

    result.valid = true;
    result.barycentric = barycentric;
    result.dx = dPixelX;
    result.dy = dPixelY;
    result.clipW = sampleW;
    return result;
}

float3 HsInterpolate3(float3 a, float3 b, float3 c, float3 barycentric)
{
    return a * barycentric.x + b * barycentric.y + c * barycentric.z;
}

float2 HsInterpolate2(float2 a, float2 b, float2 c, float3 barycentric)
{
    return a * barycentric.x + b * barycentric.y + c * barycentric.z;
}

float3 HsGradient3(float3 a, float3 b, float3 c, float3 derivative)
{
    return a * derivative.x + b * derivative.y + c * derivative.z;
}

float2 HsGradient2(float2 a, float2 b, float2 c, float3 derivative)
{
    return a * derivative.x + b * derivative.y + c * derivative.z;
}

#endif
