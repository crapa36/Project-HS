#ifndef HS_TERRAIN_GROUND_ABI_HLSLI
#define HS_TERRAIN_GROUND_ABI_HLSLI

inline uint SeededNoiseHash(uint value)
{
    value ^= value >> 16;
    value *= 0x7feb352du;
    value ^= value >> 15;
    value *= 0x846ca68bu;
    return value ^ (value >> 16);
}
inline float SeededNoiseRandom(uint value) { return float(SeededNoiseHash(value) & 0xffffffu) / 16777216.0f; }
inline float SeededNoiseGradient(uint key, float dx, float dy)
{
    const uint h = SeededNoiseHash(key);
    return (float(h & 0xffffu) / 32767.5f - 1.0f) * dx + (float(h >> 16) / 32767.5f - 1.0f) * dy;
}
inline float SeededGradientNoise(float x, float y, uint seed)
{
    const float ix = floor(x), iy = floor(y);
    const float fx = x - ix, fy = y - iy;
    const float ux = fx * fx * fx * (fx * (fx * 6.0f - 15.0f) + 10.0f);
    const float uy = fy * fy * fy * (fy * (fy * 6.0f - 15.0f) + 10.0f);
    const uint x0 = uint(int(ix)), x1 = uint(int(ix + 1.0f));
    const uint y0 = SeededNoiseHash(uint(int(iy))) ^ seed, y1 = SeededNoiseHash(uint(int(iy + 1.0f))) ^ seed;
    const float bottom = lerp(SeededNoiseGradient(x0 ^ y0, fx, fy), SeededNoiseGradient(x1 ^ y0, fx - 1.0f, fy), ux);
    const float top = lerp(SeededNoiseGradient(x0 ^ y1, fx, fy - 1.0f), SeededNoiseGradient(x1 ^ y1, fx - 1.0f, fy - 1.0f), ux);
    return clamp(lerp(bottom, top, uy) * 2.55f, -1.0f, 1.0f);
}

inline float TerrainWarpX(float x, float z, uint seed) { return SeededGradientNoise(x / 7.0f, z / 7.0f, seed + 413u); }
inline float TerrainWarpZ(float x, float z, uint seed) { return SeededGradientNoise(x / 7.0f, z / 7.0f, seed + 827u); }
inline float TerrainMeso(float x, float z, uint seed) { return SeededGradientNoise(x / 0.85f, z / 0.85f, seed + 571u); }
inline float TerrainVerge(float x, float z, uint seed) { return SeededGradientNoise(x / 2.3f, z / 2.3f, seed + 601u); }
inline float TerrainRoadEdge(float warp_x, float verge, float meso)
{
    return warp_x * 0.42f + verge * 0.30f + meso * 0.14f;
}
inline float TerrainPathCoverage(float worn) { return smoothstep(0.12f, 0.88f, worn); }
inline float TerrainBareCoverage(float x, float z, float warp_x, float warp_z, float meso, uint seed)
{
    const float bare_patch = SeededGradientNoise((x + 2.0f * warp_x) / 16.0f, (z + 2.0f * warp_z) / 16.0f, seed + 9u);
    return 0.48f * smoothstep(0.35f, 0.80f, bare_patch + 0.045f * meso);
}

inline float TerrainRoadAcross(float x, float z) { return x - sin(z * 0.085f) * 6.5f; }
inline float TerrainRoadHalfAxle(float z)
{
    const float wave = sin(z * 0.085f);
    return 0.82f * sqrt(1.0f + 0.5525f * 0.5525f * (1.0f - wave * wave));
}
inline float TerrainTrailDistance(float x, float z)
{
    return abs(0.90f * (z - (0.5f * x + 1.05f * sin(0.13f * x))));
}
// Carts of different gauges wandered over the road for decades, so each side holds
// several braided tracks that drift, widen, narrow and break off.
inline float TerrainWheelTracks(float offset, float along, float key)
{
    float untouched = 1.0f;
    for (int lane = 0; lane < 4; ++lane)
    {
        const float row = key + 3.7f * float(lane);
        const float centre = 0.12f * (float(lane) - 1.5f) + 0.14f * SeededGradientNoise(along / 4.3f, row, 7001u) +
            0.05f * SeededGradientNoise(along / 1.1f, row, 7003u);
        const float width = 0.24f + 0.10f * SeededGradientNoise(along / 1.3f, row, 7013u);
        const float used = smoothstep(-0.45f, 0.20f, SeededGradientNoise(along / 3.1f, row, 7027u) + (lane == 1 || lane == 2 ? 0.35f : 0.0f));
        // Overlapping tracks merge into one soft hollow rather than meeting in a crease.
        untouched *= 1.0f - used * smoothstep(0.0f, width, width - abs(offset - centre));
    }
    return 1.0f - untouched;
}
inline float TerrainRoadRuts(float x, float z)
{
    const float across = TerrainRoadAcross(x, z);
    // Torn, slumped banks keep the edges ragged.
    const float ragged = 0.07f * SeededGradientNoise(x / 0.45f, z / 0.45f, 7039u) + 0.03f * SeededGradientNoise(x / 0.15f, z / 0.15f, 7043u);
    const float ruts = TerrainWheelTracks(abs(across) - TerrainRoadHalfAxle(z) + ragged, z, across < 0.0f ? 0.5f : 20.5f);
    if (across <= 0.0f) return ruts;
    return max(ruts, TerrainWheelTracks(TerrainTrailDistance(x, z) - 0.82f + ragged, x, 40.5f) *
        smoothstep(0.1f, 0.9f, across));
}
inline float TerrainRoadBedCoverage(float x, float z)
{
    const float across = TerrainRoadAcross(x, z);
    const float bed = 1.0f - smoothstep(0.95f, 1.55f, abs(across));
    if (across <= 0.0f) return bed;
    return max(bed, 1.0f - smoothstep(0.85f, 1.45f, TerrainTrailDistance(x, z)));
}
inline float TerrainRoadMoisture(float x, float z, float ruts, float bed, uint seed)
{
    return 0.72f * SeededGradientNoise(x / 1.9f, z / 1.9f, seed + 5011u) +
        0.48f * SeededGradientNoise(x / 0.62f, z / 0.62f, seed + 5023u) + 0.42f * ruts + bed - 1.26f;
}
#endif
