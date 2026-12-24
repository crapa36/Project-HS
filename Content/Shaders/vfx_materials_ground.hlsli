#ifndef HS_VFX_MATERIALS_GROUND_HLSLI
#define HS_VFX_MATERIALS_GROUND_HLSLI
#include "vfx_materials_air.hlsli"

// Metres from a point of a ground shape to its boundary; negative outside. A ratio below one makes a strip,
// Motion.z a sector of that half angle, Motion.w an annulus of that inner ratio.
float VfxGroundBorder(VfxEmitter e, float2 p, float half_length)
{
    if (e.motion.x < 0.99)
        return min((1.0 - abs(p.x)) * half_length, (1.0 - abs(p.y)) * half_length * e.motion.x);
    const float r = length(p);
    float border = min(1.0 - r, e.motion.w > 0.0 ? r - e.motion.w : 1.0);
    if (e.motion.z > 0.0)
    {
        const float turn = e.motion.z - abs(atan2(p.y, p.x));
        border = min(border, turn > 1.5 ? 1.0 : sin(turn) * r);
    }
    return border * half_length;
}

VfxShade VfxShadeGroundRing(VfxFragment at) { return VfxShadeShockRing(at, true); }

VfxShade VfxShadeGroundInflow(VfxFragment at)
{
    VfxShade shade = VfxNoShade();
    const float angle = atan2(at.p.y, at.p.x) / 6.2831853;
    const float n = VfxFbm(float2(angle * 5.0 + at.r * 0.6, at.r * 0.45 + at.time * 0.55) + at.seed);
    const float vein = pow(saturate(1.0 - abs(n - 0.5) * 6.0), 2.0);
    const float band = smoothstep(1.0, 0.55, at.r) * smoothstep(0.08, 0.35, at.r);
    const float value = vein * band;
    shade.emission = VfxHeat(at.e, value * 0.8) * value + at.e.cool * at.e.intensity * pow(saturate(1.0 - at.r), 2.0) * 0.18;
    shade.alpha = value * at.e.opacity;
    shade.softness = 0.0;
    return shade;
}

VfxShade VfxShadeGroundLane(VfxFragment at)
{
    VfxShade shade = VfxNoShade();
    // An arrow in metres: the head spans the true hit width, the shaft is drawn slimmer.
    const float range = at.span * 2.0, along = (at.p.x * 0.5 + 0.5) * range;
    const float head_half = at.e.motion.x * at.span, shaft_half = head_half * 0.72, across = abs(at.p.y) * head_half;
    const float head_length = min(head_half * 1.7, range * 0.4), past_neck = along - (range - head_length);
    const float slant = ((range - along) * head_half - across * head_length) / length(float2(head_half, head_length));
    const float neck = across > shaft_half ? past_neck : length(float2(past_neck, shaft_half - across));
    const float border = past_neck < 0.0 ? shaft_half - across : min(slant, neck);
    const float inside = smoothstep(0.0, 0.03, border);
    const float line_core = inside * smoothstep(0.075, 0.04, border), rim = inside * exp(-max(border, 0.0) * 6.0);
    const float shown = smoothstep(0.35, 1.3, along) * (1.0 - at.e.motion.y);
    const float toward_tip = lerp(0.5, 1.0, along / range);
    const float filled = at.e.motion.z * range;
    const float sweep = filled > 0.0 ? (step(along, filled) * 0.2 + exp(-abs(along - filled) * 7.0) * 0.4) * inside : 0.0;
    const float value = ((line_core * 0.62 + rim * 0.16 + inside * 0.09) * toward_tip + sweep) * shown;
    shade.emission = lerp(at.e.cool, at.e.hot, line_core * 0.5) * at.e.intensity * value;
    shade.alpha = saturate(at.e.opacity * inside + line_core * 0.2) * shown;
    shade.softness = 0.0;
    return shade;
}

VfxShade VfxShadeGroundZone(VfxFragment at)
{
    VfxShade shade = VfxNoShade();
    const float border = VfxGroundBorder(at.e, at.p, at.span);
    const float line_core = smoothstep(0.045, 0.02, abs(border - 0.045)), halo = exp(-max(border, 0.0) * 3.0) * step(0.0, border);
    const float n = VfxFbm(at.p * 0.4 + at.seed + at.time * 0.05);
    const float fade = pow(1.0 - at.x, 1.5);
    // A warning fills toward its border as its moment approaches.
    const float filled = lerp(at.e.motion.w, 1.0, at.e.motion.y);
    const float sweep = at.e.motion.y > 0.0 ? smoothstep(filled + 0.02, filled - 0.02, at.r) * 0.2 + exp(-abs(at.r - filled) * at.span * 9.0) * 0.45 : 0.0;
    const float value = (line_core + halo * (0.25 + 0.5 * n) + sweep * step(0.0, border)) * fade;
    shade.emission = lerp(at.e.cool, at.e.hot, line_core * 0.5) * at.e.intensity * value;
    shade.alpha = at.e.opacity * saturate(step(0.0, border) + line_core * 2.5) * fade;
    shade.softness = 0.0;
    return shade;
}

VfxShade VfxShadeGroundField(VfxFragment at)
{
    VfxShade shade = VfxNoShade();
    // A surface that burns or freezes: hot veins crawl over a dark, ragged bed.
    const float width = at.span * at.e.motion.x;
    const float2 metres = float2(at.p.x * at.span, at.p.y * width);
    const float inward = at.e.motion.x < 0.99 ? min((1.0 - abs(at.p.x)) * at.span, (1.0 - abs(at.p.y)) * width) / width : 1.0 - at.r;
    const float warp = VfxFbm(metres * 0.09 + at.seed) - 0.5;
    const float n = VfxFbm(metres * 0.19 + at.seed.yx + warp * 0.5 + float2(0.0, at.time * at.e.motion.y));
    const float edge = smoothstep(0.0, 0.22, inward + (n - 0.5) * 0.35);
    const float vein = pow(saturate(1.0 - abs(n - 0.5) * 7.0), 2.0);
    const float patches = smoothstep(0.48, 0.72, VfxFbm(metres * 0.07 - at.seed - at.time * at.e.motion.y * 0.4));
    const float value = (vein * 0.75 + patches * 0.16) * edge * at.e.motion.z;
    shade.emission = VfxHeat(at.e, saturate(value * 1.1)) * value;
    shade.alpha = edge * at.e.opacity * at.e.motion.z;
    shade.lit = 0.012;
    shade.softness = 0.0;
    return shade;
}

VfxShade VfxShadeGroundSigil(VfxFragment at)
{
    VfxShade shade = VfxNoShade();
    const float teeth = max(at.e.motion.y, 1.0), spin = at.time * at.e.motion.z;
    const float turn = atan2(at.p.y, at.p.x) / 6.2831853;
    const float unit = at.span;
    const float outer = smoothstep(0.045, 0.02, abs((at.r - 0.93) * unit)) + exp(-abs(at.r - 0.93) * unit * 9.0) * 0.25;
    const float dash = step(0.35, frac((turn + spin * 0.5) * teeth * 2.0));
    const float middle = smoothstep(0.035, 0.015, abs((at.r - 0.7) * unit)) * dash;
    const float wedge = abs(frac((turn - spin) * teeth) - 0.5) * 2.0;
    // Teeth of a jaw, rooted in the rim and pointing at whoever steps inside.
    const float claw = smoothstep(0.06, 0.0, wedge - saturate((at.r - 0.44) * 1.5) * 0.62) * smoothstep(0.88, 0.86, at.r) * (0.25 + 0.75 * at.r);
    const float inner = smoothstep(0.03, 0.012, abs((at.r - 0.4) * unit));
    const float value = (outer + middle * 0.8 + claw * 0.55 + inner * 0.7) * step(at.r, 1.0);
    const float held = 1.0 - at.x;
    shade.emission = lerp(at.e.cool, at.e.hot, saturate(value * 0.5)) * at.e.intensity * value * held;
    shade.alpha = saturate(at.e.opacity * step(at.r, 0.95) + value * 0.25) * held;
    shade.softness = 0.0;
    return shade;
}

VfxShade VfxShadeGroundRune(VfxFragment at)
{
    VfxShade shade = VfxNoShade();
    // Motion: points of the star, spin, drawn fraction of the circle (0: all of it).
    static const float letters = 20.0;
    const float unit = at.span, points = clamp(at.e.motion.y, 3.0, 9.0), turn = atan2(at.p.y, at.p.x) / 6.2831853 + 0.5;
    const float drawn = at.e.motion.w > 0.0 ? smoothstep(at.e.motion.w, at.e.motion.w - 0.03, turn) : 1.0;
    const float pen = at.e.motion.w > 0.0 && at.e.motion.w < 1.0 ? exp(-abs(turn - at.e.motion.w) * 60.0) : 0.0;
    const float line_width = max(0.016 / unit, 0.007);
    float d = min(abs(at.r - 0.965) - line_width, min(abs(at.r - 0.9), abs(at.r - 0.68)) - line_width * 0.3);
    d = min(d, abs(at.r - 0.24) - line_width * 0.3);
    const float cell = (turn - at.time * at.e.motion.z * 0.35) * letters;
    const float2 letter = float2((frac(cell) - 0.5) * 6.2831853 * 0.79 / letters, at.r - 0.79) / 0.17;
    const float rune = (VfxRuneStrokes(letter, VfxRandom4(at.e.seed, (uint)(floor(cell) + 4000.0) % (uint)letters)) * 0.17) - line_width * 0.45;
    d = min(d, rune);
    const float spin = at.time * at.e.motion.z * 6.2831853;
    float star = 1.0;
    [loop] for (float i = 0.0; i < points; i += 1.0)
    {
        const float angle = spin + i * 6.2831853 / points;
        star = min(star, abs(dot(at.p, float2(cos(angle), sin(angle))) - 0.68 * cos(6.2831853 / points)));
    }
    d = min(d, max(star - line_width * 0.4, at.r - 0.68));
    const float stroke = smoothstep(line_width * 0.9, 0.0, d), halo = exp(-max(d, 0.0) * 22.0);
    const float wash = (1.0 - at.r) * (0.1 + 0.16 * VfxFbm(at.p * 0.3 + at.seed + at.time * 0.04));
    const float value = ((stroke * 0.85 + halo * 0.22 + wash) * drawn + pen * step(0.6, at.r) * 0.9) * step(at.r, 0.995) * (1.0 - at.x) * smoothstep(0.0, 0.04, at.x + at.time);
    shade.emission = lerp(at.e.cool, at.e.hot, stroke * 0.6) * at.e.intensity * value;
    shade.alpha = saturate(at.e.opacity * step(at.r, 0.97) + stroke * 0.25) * (1.0 - at.x) * drawn;
    shade.softness = 0.0;
    return shade;
}

VfxShade VfxShadeGroundScorch(VfxFragment at)
{
    VfxShade shade = VfxNoShade();
    static const float cracks = 11.0;
    const float n = VfxFbm(at.p * 0.35 + at.seed);
    const float turn = (atan2(at.p.y, at.p.x) / 6.2831853 + 0.5) * cracks;
    const float2 ray = VfxRandom4(at.e.seed + 71u, (uint)turn % (uint)cracks).xy;
    const float wander = (VfxNoise(float2(at.r * 0.55, ray.x) + at.seed, 0) - 0.5) * 0.9 + (ray.y - 0.5) * 0.3;
    const float crack_distance = abs(frac(turn) - 0.5 - wander) * at.r * 6.2831853 / cracks;
    const float crack_length = 0.45 + 0.5 * ray.x;
    const float crack = smoothstep(0.022 * (1.0 - at.r / crack_length) + 0.004, 0.0, crack_distance) * step(at.r, crack_length) *
        smoothstep(0.1, 0.3, at.r);
    const float shape = smoothstep(0.0, 0.5, 1.0 - at.r + (n - 0.55) * 0.9);
    const float fade = 1.0 - smoothstep(0.55, 1.0, at.x);
    const float ember = crack * smoothstep(0.42, 0.58, VfxNoise(at.p * 0.9 + at.seed, 0)) * pow(1.0 - at.x, 5.0);
    shade.alpha = shape * at.e.opacity * fade;
    shade.lit = float3(0.012, 0.011, 0.012);
    shade.emission = VfxHeat(at.e, ember * 0.8) * ember;
    shade.softness = 0.0;
    return shade;
}
#endif
