#ifndef HS_VFX_SYMBOLS_HLSLI
#define HS_VFX_SYMBOLS_HLSLI
#include "vfx_emitter_abi.hlsli"

float VfxSegment(float2 p, float2 a, float2 b)
{
    const float2 along = b - a;
    return length(p - a - along * saturate(dot(p - a, along) / dot(along, along)));
}

// Distance to the outline of a symbol that fills about four fifths of the element; negative inside.
float VfxSymbolDistance(uint shape, float2 p, float x, float time)
{
    const float2 q = float2(abs(p.x), p.y);
    if (shape == VfxSymbolCross)
        return min(max(q.x - 0.2, abs(p.y) - 0.62), max(q.x - 0.62, abs(p.y) - 0.2));
    if (shape == VfxSymbolChevron)
    {
        const float slope = q.y + q.x * 0.85;
        return max(min(abs(slope - 0.55), abs(slope - 0.05)) * 0.76 - 0.12, q.x - 0.62);
    }
    if (shape == VfxSymbolClock)
    {
        const float sweep = time * 11.0;
        const float hands = min(VfxSegment(p, 0.0, float2(sin(sweep), cos(sweep)) * 0.5),
            VfxSegment(p, 0.0, float2(sin(sweep / 12.0), cos(sweep / 12.0)) * 0.32));
        const float hour = frac(atan2(p.y, p.x) / 6.2831853 * 12.0 + 0.5) - 0.5;
        const float ticks = max(abs(hour) * length(p) * 0.52 - 0.02, abs(length(p) - 0.62) - 0.07);
        return min(min(hands - 0.045, ticks), abs(length(p) - 0.8) - 0.035);
    }
    if (shape == VfxSymbolShield)
    {
        const float below = saturate(-p.y / 0.85);
        const float body = max(q.x - 0.62 * sqrt(1.0 - below * below), p.y - 0.62 - 0.1 * (1.0 - q.x / 0.62));
        return min(abs(body) - 0.045, max(min(q.x - 0.03, abs(p.y - 0.15) - 0.03), body + 0.16));
    }
    if (shape == VfxSymbolCrown)
    {
        const float peak = abs(frac(p.x / 0.66) - 0.5) * 2.0;
        const float band = max(q.x - 0.68, abs(p.y + 0.46) - 0.07);
        return min(band, max(q.x - 0.7 - 0.1 * p.y, max(-0.32 - p.y, (p.y - lerp(-0.12, 0.55, peak)) * 0.5)));
    }
    if (shape == VfxSymbolSkull)
    {
        const float skull = min(length(p - float2(0.0, 0.16)) - 0.55, max(q.x - 0.3, abs(p.y + 0.42) - 0.24));
        const float holes = min(min(length(q - float2(0.23, 0.08)) - 0.15, length((p - float2(0.0, -0.17)) * float2(1.6, 1.0)) - 0.08),
            max(abs(q.x - 0.1) - 0.018, abs(p.y + 0.55) - 0.12));
        return max(skull, -holes);
    }
    // Wings open feather by feather while they appear.
    const float unfold = smoothstep(0.0, 0.3, x);
    float wings = 1.0;
    [loop] for (uint i = 0; i < 7u; ++i)
    {
        const float order = i / 6.0;
        const float angle = lerp(-1.1, lerp(1.05, -0.6, order), unfold);
        const float reach = lerp(0.95, 0.42, order) * lerp(0.35, 1.0, unfold);
        const float2 root = float2(0.07 + 0.05 * order, 0.02 - 0.18 * order);
        const float2 toward = float2(cos(angle), sin(angle)), local = q - root;
        const float along = dot(local, toward) / reach;
        const float bow = dot(local, float2(-toward.y, toward.x)) + 0.16 * reach * along * along - 0.05 * reach;
        const float breadth = 0.052 * sqrt(saturate(along * 3.0)) * sqrt(saturate(1.0 - along)) + 0.001;
        wings = min(wings, max(abs(bow) - breadth, (max(-along, along - 1.0)) * reach));
    }
    return wings;
}

// One character of an invented alphabet: a stem and strokes chosen per cell, in a box of about one unit.
float VfxRuneStrokes(float2 p, float4 choice)
{
    float d = VfxSegment(p, float2(choice.x > 0.5 ? -0.18 : 0.0, -0.42), float2(choice.x > 0.5 ? -0.18 : 0.0, 0.42));
    const float side = choice.y > 0.5 ? 0.26 : -0.26;
    d = min(d, VfxSegment(p, float2(-0.18, choice.z * 0.7 - 0.35), float2(side, choice.w * 0.7 - 0.35)));
    d = min(d, VfxSegment(p, float2(0.0, 0.42 - choice.y * 0.5), float2(0.26, 0.1 - choice.x * 0.5)));
    return d;
}
#endif
