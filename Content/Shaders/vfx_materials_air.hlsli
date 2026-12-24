#ifndef HS_VFX_MATERIALS_AIR_HLSLI
#define HS_VFX_MATERIALS_AIR_HLSLI
#include "vfx_element.hlsli"
#include "vfx_symbols.hlsli"

VfxShade VfxShadeSpark(VfxFragment at)
{
    VfxShade shade = VfxNoShade();
    const float body = saturate(1.0 - abs(at.p.x));
    const float width = lerp(0.15, 1.0, saturate(at.p.x * 0.5 + 0.5));
    const float core = exp(-pow(at.p.y / width * 2.4, 2.0) * 1.6) * smoothstep(0.0, 0.35, body);
    const float fade = (1.0 - at.x) * smoothstep(0.0, 0.06, at.x);
    shade.emission = VfxHeat(at.e, core * lerp(1.15, 0.45, at.x)) * core * fade;
    shade.alpha = core * fade * at.e.opacity;
    shade.softness = 0.04;
    return shade;
}

VfxShade VfxShadeGlow(VfxFragment at)
{
    VfxShade shade = VfxNoShade();
    const float falloff = saturate(1.0 - at.r);
    shade.emission = lerp(at.e.cool, at.e.hot, pow(falloff, 6.0)) * at.e.intensity * falloff * falloff * falloff;
    shade.emission *= (1.0 - at.x) * (1.0 - at.x);
    shade.softness = 0.5;
    return shade;
}

// Gas along a path; vapor is the slower, thinner one.
VfxShade VfxShadeGas(VfxFragment at, bool vapor)
{
    VfxShade shade = VfxNoShade();
    if (at.p.x <= 0.0 || at.x >= 1.0) return shade;
    const float s = at.span;
    const float2 flow = vapor ? float2(s * 0.16 - at.time * 0.12, at.p.y * 0.22) : float2(s * 0.22 - at.time * 1.1, at.p.y * 0.12);
    const float warp = VfxFbm(flow * 1.7 + at.seed) - 0.5;
    const float shape = saturate(1.0 - abs(at.p.y + warp * (0.5 + at.x)));
    const float cut = lerp(0.12, 1.05, pow(at.x, vapor ? 0.75 : 0.6));
    if (shape * 1.55 <= cut) return shade;
    const float n = VfxFbm(flow + at.seed + float2(warp * 0.25, warp * 0.4));
    const float density = shape * (0.45 + 1.1 * n);
    const float mask = smoothstep(cut, cut + (vapor ? 0.5 : 0.22), density) * at.p.x * (1.0 - smoothstep(0.8, 1.0, at.x));
    const float heat = saturate((density - cut) * 1.5) * (1.0 - at.x) * (1.0 - at.x);
    shade.emission = VfxHeat(at.e, vapor ? heat * 0.55 : heat * 1.25) * mask;
    shade.alpha = mask * at.e.opacity;
    shade.softness = 0.1;
    return shade;
}

VfxShade VfxShadePlasma(VfxFragment at) { return VfxShadeGas(at, false); }
VfxShade VfxShadeVapor(VfxFragment at) { return VfxShadeGas(at, true); }

VfxShade VfxShadeOrb(VfxFragment at)
{
    VfxShade shade = VfxNoShade();
    const float angle = atan2(at.p.y, at.p.x) / 6.2831853;
    const float swirl = VfxFbm(float2(angle * 2.0 + at.r * 0.8 - at.time * 0.9, at.r * 0.45 - at.time * 0.35) + at.seed);
    const float shell = saturate(1.0 - at.r - (swirl - 0.5) * 0.55);
    if (shell <= 0.02) return shade;
    const float swirl2 = VfxFbm(float2(angle * 3.0 - at.r * 0.5 + at.time * 0.6, at.r * 0.7 + at.time * 0.2) + at.seed.yx);
    const float filament = pow(saturate(1.0 - abs(swirl2 - 0.5) * 5.0), 2.0) * saturate(1.0 - at.r);
    const float core = pow(saturate(1.0 - at.r * 2.3), 2.0);
    const float heat = saturate(shell * 1.1 * swirl + filament * 0.7 + core * 1.4);
    const float mask = smoothstep(0.02, 0.3, shell);
    shade.emission = VfxHeat(at.e, heat) * mask * (0.35 + heat);
    shade.alpha = mask * at.e.opacity;
    shade.softness = 0.2;
    return shade;
}

VfxShade VfxShadeStar(VfxFragment at)
{
    VfxShade shade = VfxNoShade();
    const float angle = atan2(at.p.y, at.p.x) / 6.2831853;
    const float ray = VfxNoise(float2(angle * 3.0 + at.seed.x, at.seed.y));
    const float fine = VfxNoise(float2(angle * 9.0 + at.seed.y, at.seed.x));
    const float spikes = pow(saturate(ray * 0.7 + fine * 0.5), 5.0) * 2.6;
    const float reach = saturate(1.0 - at.r);
    const float core = exp(-at.r * at.r * 26.0);
    const float cross_flare = exp(-abs(at.p.y) * 60.0) * pow(reach, 2.0) + exp(-abs(at.p.x) * 60.0) * pow(reach, 3.0) * 0.6;
    const float value = core + spikes * reach * reach * exp(-at.r * 2.4) + cross_flare * 0.6;
    shade.emission = VfxHeat(at.e, saturate(value * (1.2 - 0.6 * at.x))) * value * pow(1.0 - at.x, 1.6);
    shade.alpha = saturate(value) * at.e.opacity * (1.0 - at.x);
    shade.softness = 0.3;
    return shade;
}

VfxShade VfxShadeShockRing(VfxFragment at, bool ground)
{
    VfxShade shade = VfxNoShade();
    const float angle = atan2(at.p.y, at.p.x) / 6.2831853;
    const float n = VfxFbm(float2(angle * 4.0, at.r * 0.5 - at.time * 0.8) + at.seed);
    const float streak = smoothstep(0.25, 0.75, VfxNoise(float2(angle * 5.0, at.r * 0.3) + at.seed));
    const float front = 0.86 + (VfxNoise(float2(angle * 2.0, at.r * 0.2) + at.seed) - 0.5) * (ground ? 0.1 : 0.22) +
        (ground ? (VfxNoise(float2(angle * 11.0, at.r * 0.4 - at.time) + at.seed) - 0.5) * 0.14 : 0.0);
    const float outer = smoothstep(front + 0.07, front, at.r);
    const float tail = exp(-max(front - at.r, 0.0) * lerp(11.0, 4.0, at.x)) * (0.2 + 0.8 * streak);
    const float rim = exp(-abs(front - at.r) * 26.0) * (0.6 + 0.4 * streak) * (ground ? 0.25 + 0.75 * streak : 1.0);
    const float broken = smoothstep(at.x * 0.85, at.x * 0.85 + 0.3, n + 0.12);
    const float surge = lerp(0.0, 1.5, smoothstep(0.38, 0.66, VfxNoise(float2(angle * 2.0, 0.13) + at.seed.yx)));
    const float sector = ground && at.e.motion.y > 0.0 ? smoothstep(at.e.motion.y + 0.06, at.e.motion.y - 0.16, abs(atan2(at.p.y, at.p.x)) + (n - 0.5) * 0.2) : 1.0;
    const float mask = outer * broken * (1.0 - at.x) * surge * sector;
    shade.emission = VfxHeat(at.e, saturate(rim * 0.85 + tail * 0.3) * (1.0 - 0.6 * at.x)) * (rim * 0.45 + tail * tail * 0.7) * mask;
    shade.alpha = (rim * 0.8 + tail * 0.4) * mask * at.e.opacity;
    shade.softness = ground ? 0.0 : 0.3;
    return shade;
}

VfxShade VfxShadeRing(VfxFragment at) { return VfxShadeShockRing(at, false); }

VfxShade VfxShadeSpear(VfxFragment at)
{
    VfxShade shade = VfxNoShade();
    const float u = at.p.x * 0.5 + 0.5;
    const float n = VfxFbm(float2(u * 0.7 + at.time * 2.4, at.p.y * 0.18) + at.seed);
    const float outline = 2.7 * pow(u, 1.5) * pow(saturate(1.0 - u), 0.85);
    const float d = abs(at.p.y) / max(outline, 0.001);
    // Dense at the axis, torn into streaks toward the tail; no readable outline.
    const float shell = saturate(exp(-d * d * 2.6) + (n - 0.55) * 1.3 * (1.0 - u) * saturate(d * 1.5)) * smoothstep(1.25, 0.7, d);
    const float needle = exp(-pow(at.p.y * 14.0, 2.0)) * smoothstep(0.05, 0.55, u) * smoothstep(1.0, 0.93, u);
    const float mask = shell * shell * (3.0 - 2.0 * shell) * smoothstep(0.0, 0.35, u);
    const float heat = saturate(shell * n * 1.35 + needle);
    shade.emission = VfxHeat(at.e, heat) * (mask * (0.15 + n * 0.75) + needle);
    shade.alpha = saturate(mask * 0.6 + needle) * at.e.opacity;
    shade.emission *= 1.0 - at.x;
    shade.alpha *= 1.0 - at.x;
    return shade;
}

VfxShade VfxShadeArc(VfxFragment at)
{
    VfxShade shade = VfxNoShade();
    const float bend = (VfxNoise(float2(at.p.x * 0.23, 0.0) + at.seed) - 0.5) * 1.3 +
        (VfxNoise(float2(at.p.x * 0.9, 0.3) + at.seed) - 0.5) * 0.45;
    const float d = abs(at.p.y - bend * (1.0 - at.p.x * at.p.x));
    const float ends = smoothstep(1.0, 0.65, abs(at.p.x));
    const float core = exp(-d * 48.0) * ends, halo = exp(-d * 11.0) * ends;
    const float flicker = step(0.35, at.random.z) * (0.5 + at.random.y);
    shade.emission = (at.e.hot * core + at.e.cool * halo * 0.35) * at.e.intensity * flicker;
    shade.alpha = core * at.e.opacity * flicker;
    return shade;
}

VfxShade VfxShadeTongue(VfxFragment at)
{
    VfxShade shade = VfxNoShade();
    // A tongue: bright and broad near the root, thinning to a wavering, darker tip.
    const float ahead = at.p.x * 0.5 + 0.5;
    const float2 rise = float2(-at.time * 0.7, 0.0);
    const float warp = VfxFbm(float2(at.p.x * 0.24, at.p.y * 0.1) + at.seed + rise) - 0.5;
    const float breadth = 0.8 * pow(saturate(1.0 - ahead), 0.7) * smoothstep(0.0, 0.22, ahead) + 0.001;
    const float d = abs(at.p.y + warp * 2.2 * ahead) / breadth;
    const float body = exp(-d * d * 1.8) * smoothstep(0.0, 0.16, ahead) * smoothstep(1.0, 0.7, ahead);
    if (body * 1.85 <= at.x * 0.45) return shade;
    const float n = VfxFbm(float2(at.p.x * 0.3, at.p.y * 0.34) + at.seed.yx + rise * 1.3 + warp * 0.3);
    const float density = saturate(body * (0.35 + 1.5 * smoothstep(0.25, 0.75, n)) - at.x * 0.45);
    const float heat = density * lerp(1.25, 0.35, ahead), shown = (1.0 - at.x) * smoothstep(0.0, 0.12, at.x);
    shade.emission = VfxHeat(at.e, heat) * density * (0.25 + 1.3 * heat) * shown;
    shade.alpha = density * at.e.opacity * 0.6 * shown;
    shade.softness = 0.35;
    return shade;
}

VfxShade VfxShadeFlame(VfxFragment at)
{
    if (at.e.stretch_seconds > 0.0) return VfxShadeTongue(at);
    VfxShade shade = VfxNoShade();
    const float cut = lerp(0.12, 0.95, at.x * at.x);
    if (1.55 - at.r <= cut) return shade;
    const float rise = -at.time * 0.25;
    const float warp = VfxFbm(at.p * 0.21 + at.seed + float2(0.0, rise)) - 0.5;
    const float n = VfxFbm(at.p * 0.27 + at.seed.yx + warp * 0.5 + float2(0.0, rise));
    const float body = saturate(1.0 - at.r + (n - 0.5) * 1.1);
    if (body <= cut) return shade;
    const float mask = smoothstep(cut, cut + 0.25, body);
    const float lick = VfxFbm(at.p * 0.62 + at.seed + warp + float2(0.0, rise * 1.6));
    const float heat = saturate((body - cut) * 1.5 * (0.1 + 1.5 * smoothstep(0.34, 0.68, n)) * (0.35 + 1.3 * smoothstep(0.32, 0.66, lick))) *
        lerp(1.15, 0.2, sqrt(at.x));
    const float burn = 1.0 - smoothstep(0.35, 0.9, at.x);
    // Cooling gas keeps only the purest part of its colour and goes dark between the lobes.
    const float3 pure = at.e.cool / max(max(at.e.cool.r, at.e.cool.g), max(at.e.cool.b, 0.001));
    shade.emission = VfxHeat(at.e, heat) * mask * burn * (0.03 + heat * heat * 1.9) * lerp(1.0, pure * 0.7, smoothstep(0.15, 0.7, at.x));
    shade.lit = 0.015;
    shade.alpha = mask * at.e.opacity * lerp(0.35, 1.0, smoothstep(0.05, 0.45, heat)) * (1.0 - smoothstep(0.6, 1.0, at.x));
    shade.softness = 0.35;
    return shade;
}

VfxShade VfxShadeSmoke(VfxFragment at)
{
    VfxShade shade = VfxNoShade();
    // The noise lies in [0, 1], which bounds what its later samples can still add.
    const float edge = at.r + (VfxFbm(at.p * 0.11 + at.seed) - 0.5) * 0.9;
    const float cut = lerp(0.18, 0.85, at.x), least = max(edge - 0.275, 0.0);
    if (at.r >= 1.0 || (1.0 - least * least) * 1.65 <= cut) return shade;
    const float warp = VfxFbm(at.p * 0.19 + at.seed) - 0.5;
    const float n = VfxFbm(at.p * 0.24 + at.seed.yx + warp * 0.35 + at.time * 0.03);
    const float rough = edge + (n - 0.5) * 0.55;
    const float body = saturate(1.0 - rough * rough) * (0.35 + n * 1.3);
    const float density = smoothstep(cut, cut + 0.5, body) * smoothstep(1.0, 0.8, at.r);
    shade.alpha = density * at.e.opacity * smoothstep(0.0, 0.08, at.x) * (1.0 - smoothstep(0.55, 1.0, at.x));
    [branch] if (shade.alpha > 0.0)
    {
        const float2 bump = float2(VfxFbm(at.p * 0.24 + at.seed.yx + float2(0.03, 0.0)), VfxFbm(at.p * 0.24 + at.seed.yx + float2(0.0, 0.03)));
        const float3 normal = normalize(float3(at.p + (n - bump) * 6.0, -sqrt(saturate(1.0 - at.r * at.r)) - 0.25));
        const float3 positive = 0.05 + 0.32 * saturate(normal), negative = 0.05 + 0.32 * saturate(-normal);
        shade.lit = at.e.cool * (0.22 + HsSixWayResponse(at.light, positive, negative));
        shade.emission = at.e.hot * density * (1.0 - smoothstep(0.0, 0.35, at.x)) * shade.alpha;
    }
    shade.softness = 0.5;
    return shade;
}

VfxShade VfxShadeShard(VfxFragment at)
{
    VfxShade shade = VfxNoShade();
    const float angle = atan2(at.p.y, at.p.x);
    const float edge = 0.55 + 0.25 * cos(angle * 3.0 + at.random.x * 6.0) + 0.12 * cos(angle * 5.0 + at.random.y * 6.0);
    shade.alpha = smoothstep(edge, edge - 0.12, at.r) * (1.0 - smoothstep(0.75, 1.0, at.x));
    shade.lit = at.e.cool * lerp(0.35, 1.3, saturate(0.5 + dot(at.p, float2(0.5, 0.7)) + at.random.z * 0.3));
    shade.emission = at.e.hot * at.e.intensity * shade.alpha * pow(1.0 - at.x, 4.0);
    shade.softness = 0.02;
    return shade;
}

VfxShade VfxShadeColumn(VfxFragment at)
{
    VfxShade shade = VfxNoShade();
    // Light that pours upward: threads run inside a soft tube, dense at the foot and gone at the top.
    const float u = at.p.x * 0.5 + 0.5;
    const float width = lerp(0.62, 0.34, smoothstep(0.0, 0.3, u)) + 0.2 * exp(-u * 16.0);
    const float d = at.p.y / width;
    const float threads = smoothstep(0.42, 0.72, VfxNoise(float2(at.p.y * 0.55 + at.seed.x, u * 0.16 - at.time * 0.42 + at.seed.y)));
    const float veil = VfxFbm(float2(at.p.y * 0.21 + at.seed.y, u * 0.33 - at.time * 0.27));
    const float body = exp(-d * d * 2.2) * (0.12 + 0.55 * threads + 0.35 * veil);
    const float wall = exp(-pow((abs(d) - 0.85) * 7.0, 2.0)) * 0.28 * veil;
    const float core = exp(-pow(d * 5.5, 2.0)) * (0.35 + 0.65 * threads);
    const float shown = pow(saturate(1.0 - u), 1.35) * smoothstep(0.0, 0.05, u) * smoothstep(1.0, 0.75, abs(at.p.y)) * (1.0 - at.x);
    shade.emission = (at.e.cool * (body + wall) + at.e.hot * core * 0.8) * at.e.intensity * shown;
    shade.alpha = saturate(body + core) * at.e.opacity * shown;
    shade.softness = 0.4;
    return shade;
}

VfxShade VfxShadeGlyph(VfxFragment at)
{
    VfxShade shade = VfxNoShade();
    const float d = VfxSymbolDistance((uint)at.e.end.x, at.p, at.x, at.time);
    // Drawn in light: a fine bright contour around a veil that shimmers and thins toward the foot.
    const float inside = smoothstep(0.012, -0.012, d), rim = exp(-abs(d) * 70.0), halo = exp(-max(d, 0.0) * 12.0) * smoothstep(1.0, 0.7, at.r);
    const float veil = inside * lerp(0.12, 0.5, saturate(at.p.y * 0.6 + 0.5)) * (0.4 + 1.2 * VfxFbm(at.p * 0.3 + at.seed - float2(0.0, at.time * 0.25)));
    const float shown = smoothstep(0.0, 0.12, at.x) * (1.0 - smoothstep(0.35, 1.0, at.x));
    shade.emission = (at.e.hot * rim * 0.75 + at.e.cool * (veil * 1.1 + rim * 0.5 + halo * 0.22)) * at.e.intensity * shown;
    shade.alpha = saturate(rim * 0.5 + veil * 0.5) * at.e.opacity * shown;
    shade.softness = 0.15;
    return shade;
}

VfxShade VfxShadeSlash(VfxFragment at)
{
    VfxShade shade = VfxNoShade();
    // A crescent drawn from one end to the other, sharp outside and torn inside.
    const float2 q = at.p - float2(0.0, -0.75);
    const float turn = atan2(q.x, q.y) / 0.88;
    const float thickness = 0.4 * saturate(1.0 - turn * turn) + 0.002;
    const float depth = (1.38 - length(q)) / thickness;
    const float torn = VfxNoise(float2(turn * 0.35 - at.time * 0.8, depth * 0.5) + at.seed);
    const float drawn = lerp(-1.1, 1.3, saturate(at.x * 4.0));
    const float sweep = smoothstep(drawn, drawn - 0.12, turn) * smoothstep(lerp(-2.4, 1.1, at.x * at.x), lerp(-1.4, 1.6, at.x * at.x), turn + 0.4);
    const float edge = smoothstep(0.0, 0.06, depth) * exp(-max(depth, 0.0) * 5.0);
    const float wash = smoothstep(0.0, 0.1, depth) * saturate(1.0 - depth) * smoothstep(0.3, 0.7, torn);
    const float value = (edge * 1.3 + wash * 0.55) * sweep;
    shade.emission = VfxHeat(at.e, saturate(edge * 1.2 + wash * 0.4)) * value;
    shade.alpha = saturate(value) * at.e.opacity;
    shade.softness = 0.2;
    return shade;
}
#endif
