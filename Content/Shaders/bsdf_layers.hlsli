#ifndef HS_BSDF_LAYERS_HLSLI
#define HS_BSDF_LAYERS_HLSLI

#include "bsdf_metallic_roughness.hlsli"

float HsBsdfThinTransmissionWeight(HsSurfaceClosure surface)
{
    return saturate(surface.transmission_weight) * (1.0 - HsBsdfMetallic(surface));
}

float3 HsBsdfThinTransmissionColor(HsSurfaceClosure surface)
{
    return saturate(surface.base_color) * saturate(surface.transmission_color);
}

bool HsBsdfHasLayers(HsSurfaceClosure surface)
{
    return surface.coat_weight > 0.0 || surface.anisotropy != 0.0 ||
        (surface.sheen_weight > 0.0 && any(surface.sheen_color > 0.0)) ||
        HsBsdfThinTransmissionWeight(surface) > 0.0;
}

HsSurfaceClosure HsBsdfOrientThinSurface(HsSurfaceClosure surface, float3 view)
{
    // The thin sheet has identical scattering on either face. Reflection-only
    // surfaces retain the original one-sided contract.
    if (HsBsdfThinTransmissionWeight(surface) > 0.0 && dot(surface.normal, view) < 0.0)
    {
        surface.normal = -surface.normal;
    }
    return surface;
}

void HsBsdfAnisotropicFrame(HsSurfaceClosure surface, float3 normal,
                          out float3 tangent, out float3 bitangent)
{
    float3 projected = surface.tangent - normal * dot(normal, surface.tangent);
    float length_squared = dot(projected, projected);
    tangent = length_squared > 0.0 ? projected * rsqrt(length_squared) : HsBsdfTangent(normal);
    bitangent = cross(normal, tangent);
}

float2 HsBsdfAnisotropicAlpha(HsSurfaceClosure surface)
{
    float alpha = HsBsdfAlpha(surface);
    // Keep the geometric mean equal to the original alpha. The sign rotates
    // the long axis by 90 degrees; zero anisotropy uses the untouched base path.
    float aspect = sqrt(1.0 - 0.9 * abs(clamp(surface.anisotropy, -1.0, 1.0)));
    float2 axes = float2(alpha / aspect, alpha * aspect);
    return surface.anisotropy < 0.0 ? axes.yx : axes;
}

float HsBsdfAnisotropicD(float3 half_local, float2 alpha)
{
    float2 stretched = half_local.xy / alpha;
    float denominator = dot(stretched, stretched) + half_local.z * half_local.z;
    return 1.0 / (HsBsdfPi * alpha.x * alpha.y * denominator * denominator);
}

float HsBsdfAnisotropicSmithDenominator(float3 direction_local, float2 alpha)
{
    float2 stretched = alpha * direction_local.xy;
    return direction_local.z + sqrt(dot(stretched, stretched) + direction_local.z * direction_local.z);
}

// View-only anisotropic GGX terms. The frame, axis roughness, view Smith
// denominator and view Schlick weight are shared by every light and IBL sample.
struct HsBsdfAnisotropicView
{
    float3 tangent, bitangent;
    float2 alpha;
    float view_smith_denominator, view_fresnel;
};

HsBsdfAnisotropicView HsBsdfPrepareAnisotropicView(HsSurfaceClosure surface, float3 normal, float3 view)
{
    HsBsdfAnisotropicView result;
    HsBsdfAnisotropicFrame(surface, normal, result.tangent, result.bitangent);
    result.alpha = HsBsdfAnisotropicAlpha(surface);
    result.view_smith_denominator = HsBsdfAnisotropicSmithDenominator(
        HsBsdfToLocal(view, result.tangent, result.bitangent, normal), result.alpha);
    result.view_fresnel = HsBsdfPow5(1.0 - saturate(dot(normal, view)));
    return result;
}

void HsBsdfAnisotropicEvaluateComponentsView(HsSurfaceClosure surface, float3 normal, float3 view,
    float3 light, float base_fresnel_override, HsBsdfGgxView prepared, HsBsdfAnisotropicView anisotropic,
    float3 f0, out float3 diffuse, out float3 specular)
{
    if (surface.anisotropy == 0.0)
    {
        HsBsdfBaseEvaluateOpticalComponentsView(surface, normal, view, light, base_fresnel_override,
            prepared, f0, diffuse, specular);
        return;
    }
    diffuse = 0.0;
    specular = 0.0;
    float no_v = dot(normal, view);
    float no_l = dot(normal, light);
    float3 half_sum = view + light;
    float half_length_squared = dot(half_sum, half_sum);
    if (no_v <= 0.0 || no_l <= 0.0 || half_length_squared <= 0.0)
    {
        return;
    }
    const float3 tangent = anisotropic.tangent, bitangent = anisotropic.bitangent;
    const float2 alpha = anisotropic.alpha;
    float3 half_local = HsBsdfToLocal(half_sum * rsqrt(half_length_squared), tangent, bitangent, normal);
    float distribution = HsBsdfAnisotropicD(half_local, alpha);
    float light_denominator = HsBsdfAnisotropicSmithDenominator(HsBsdfToLocal(light, tangent, bitangent, normal), alpha);
    float3 fresnel = HsBsdfSchlickFresnel(f0, saturate(0.5 * sqrt(half_length_squared)));
    if (base_fresnel_override >= 0.0)
        fresnel = lerp(fresnel, saturate(base_fresnel_override).xxx, saturate(surface.solid_transmission_weight));
    // 1 - Schlick(f0, c) = (1 - f0)(1 - (1 - c)^5), as in the isotropic lobe.
    const float3 one_minus_f0 = 1.0 - f0;
    float3 diffuse_transmission = one_minus_f0 * one_minus_f0 *
        ((1.0 - anisotropic.view_fresnel) * (1.0 - HsBsdfPow5(1.0 - no_l)));
    diffuse = diffuse_transmission * ((1.0 - HsBsdfMetallic(surface)) * surface.base_color) * HsBsdfInvPi;
    specular = distribution * fresnel / (anisotropic.view_smith_denominator * light_denominator);
}

float3 HsBsdfSampleAnisotropicVisibleNormal(float3 view, float2 sample, float2 alpha,
                                         float3 tangent, float3 bitangent, float3 normal)
{
    // Heitz 2018: anisotropic stretch, visible disk sample, then unstretch the normal.
    return HsBsdfSampleVndfPrepared(HsBsdfPrepareVndfView(HsBsdfToLocal(view, tangent, bitangent, normal), alpha),
        sample, tangent, bitangent, normal);
}

HsSurfaceClosure HsBsdfCoatSurface(HsSurfaceClosure surface)
{
    return HsMaterialMakeSurfaceClosure(float3(0.04, 0.04, 0.04), surface.normal,
                                       surface.coat_roughness, 1.0, 1.0, 1.0);
}

// Production Friendly Microfacet Sheen BRDF, Estevez/Kulla 2017, equations 2
// and 3; the terminator modification is omitted because it is not reciprocal.
// The Lambda fit coefficients, the fit at 0.5 and the view Lambda depend only
// on the sheen roughness and view, so lights and IBL samples share them.
struct HsBsdfCharlieView
{
    float alpha, inverse_alpha;
    float a, b, c, d, e, half_fit, view_lambda;
};

float HsBsdfCharlieLambdaFit(float cosine, HsBsdfCharlieView fit)
{
    return fit.a / (1.0 + fit.b * pow(cosine, fit.c)) + fit.d * cosine + fit.e;
}

float HsBsdfCharlieLambda(float cosine, HsBsdfCharlieView fit)
{
    cosine = saturate(cosine);
    // Lambda(c) = exp(L(c)) below 0.5 and exp(2 L(0.5) - L(1 - c)) above:
    // one fit at the mirrored cosine serves both halves.
    const bool lower = cosine < 0.5;
    const float value = HsBsdfCharlieLambdaFit(lower ? cosine : 1.0 - cosine, fit);
    return exp(lower ? value : 2.0 * fit.half_fit - value);
}

HsBsdfCharlieView HsBsdfPrepareCharlieView(HsSurfaceClosure surface, float3 normal, float3 view)
{
    HsBsdfCharlieView result;
    result.alpha = max(surface.sheen_roughness * surface.sheen_roughness, 0.002);
    result.inverse_alpha = 1.0 / result.alpha;
    const float interpolation = (1.0 - result.alpha) * (1.0 - result.alpha);
    result.a = lerp(21.5473, 25.3245, interpolation);
    result.b = lerp(3.82987, 3.32435, interpolation);
    result.c = lerp(0.19823, 0.16801, interpolation);
    result.d = lerp(-1.97760, -1.27393, interpolation);
    result.e = lerp(-4.32054, -4.85967, interpolation);
    result.half_fit = 0.0;
    result.half_fit = HsBsdfCharlieLambdaFit(0.5, result);
    result.view_lambda = 0.0;
    result.view_lambda = HsBsdfCharlieLambda(dot(normal, view), result);
    return result;
}

// Unit normal, view and light directions.
float HsBsdfCharlieEvaluateView(HsBsdfCharlieView prepared, float3 normal, float3 view, float3 light)
{
    float no_v = dot(normal, view);
    float no_l = dot(normal, light);
    float3 half_sum = view + light;
    float half_length_squared = dot(half_sum, half_sum);
    if (no_v <= 0.0 || no_l <= 0.0 || half_length_squared <= 0.0)
    {
        return 0.0;
    }
    float no_h = saturate(dot(normal, half_sum * rsqrt(half_length_squared)));
    float distribution = (2.0 + prepared.inverse_alpha) *
        pow(max(0.0, 1.0 - no_h * no_h), 0.5 * prepared.inverse_alpha) / (2.0 * HsBsdfPi);
    float visibility = 1.0 / ((1.0 + prepared.view_lambda + HsBsdfCharlieLambda(no_l, prepared)) * 4.0 * no_v * no_l);
    return distribution * visibility;
}

struct HsBsdfDirectView
{
    HsBsdfGgxView base, coat;
    HsBsdfAnisotropicView anisotropic;
    HsBsdfCharlieView sheen;
    float3 normal, view, f0;
    float no_v, solid_f0, coat_entry;
};

float HsBsdfCoatFresnel(float cosine);

HsBsdfDirectView HsBsdfPrepareDirectView(HsSurfaceClosure surface, float3 view, float3 normal)
{
    // The oriented unit frame is shared by the substrate and inherited coat.
    HsBsdfDirectView result = (HsBsdfDirectView)0;
    result.normal = normal; result.view = view;
    result.no_v = saturate(dot(normal, view));
    result.solid_f0 = HsBsdfSolidDielectricF0(surface);
    const float dielectric = lerp(0.04, result.solid_f0, saturate(surface.solid_transmission_weight));
    result.f0 = lerp(dielectric.xxx, surface.base_color, saturate(surface.metallic));
    result.coat_entry = 1.0 - saturate(surface.coat_weight) * HsBsdfCoatFresnel(result.no_v);
    if (surface.anisotropy == 0.0)
        result.base = HsBsdfPrepareGgxView(surface, normal, view);
    else
        result.anisotropic = HsBsdfPrepareAnisotropicView(surface, normal, view);
    if (surface.coat_weight > 0.0)
    {
        result.coat = HsBsdfPrepareGgxView(HsBsdfCoatSurface(surface), normal, view);
    }
    if (surface.sheen_weight > 0.0 && any(surface.sheen_color > 0.0))
        result.sheen = HsBsdfPrepareCharlieView(surface, normal, view);
    return result;
}

float HsBsdfCoatFresnel(float cosine)
{
    return 0.04 + 0.96 * HsBsdfPow5(1.0 - saturate(cosine));
}

bool HsBsdfCanUseCoatedIbl(HsSurfaceClosure surface)
{
    return !surface.unlit && surface.coat_weight > 0.0 &&
        surface.anisotropy == 0.0 && HsBsdfThinTransmissionWeight(surface) == 0.0 &&
        !(surface.sheen_weight > 0.0 && any(surface.sheen_color > 0.0));
}

float3 HsBsdfCoatedDiffuseKernel(float coat_weight)
{
    const float w = saturate(coat_weight), a = 1.0 - 0.04 * w, b = 0.96 * w;
    // Exact band0..2 cosine-SH ratios for (1-q)*(a-b*q), q=(1-NoL)^5.
    const float m0 = a * (20.0 / 21.0) - b * (1.0 / 21.0 - 1.0 / 66.0);
    const float m1 = a * (2.0 / 3.0 - 1.0 / 84.0) - b * (1.0 / 84.0 - 1.0 / 429.0);
    const float m2 = a * (0.5 - 1.0 / 252.0) - b * (1.0 / 252.0 - 1.0 / 2002.0);
    return float3(m0, 1.5 * m1, 6.0 * m2 - 2.0 * m0);
}

void HsBsdfCoatedIblFactors(HsSurfaceClosure surface, float no_v, float4 base_dfg,
    float2 coat_dfg, float base_fresnel_override,
    float3 f0, float entry,
    out float3 diffuse, out float3 substrate_specular, out float coat_specular)
{
    const float w = saturate(surface.coat_weight);
    // ZW integrates the same GGX DFG against the full coat exit Fresnel.
    const float2 dfg = max(base_dfg.xy - w * base_dfg.zw, 0.0);
    substrate_specular = f0 * dfg.x + dfg.y;
    if (base_fresnel_override >= 0.0)
        substrate_specular = lerp(substrate_specular,
            saturate(base_fresnel_override).xxx * (dfg.x + dfg.y), saturate(surface.solid_transmission_weight));
    substrate_specular *= entry;
    coat_specular = w * (0.04 * coat_dfg.x + coat_dfg.y);
    // The exit factor is carried by the weighted diffuse SH convolution.
    diffuse = (1.0 - HsBsdfSchlickFresnel(f0, no_v)) * (1.0 - f0) *
        (1.0 - HsBsdfMetallic(surface)) * surface.base_color * entry;
}

void HsBsdfCoatedIblFactors(HsSurfaceClosure surface, float no_v, float4 base_dfg,
    float2 coat_dfg, float base_fresnel_override,
    out float3 diffuse, out float3 substrate_specular, out float coat_specular)
{
    HsBsdfCoatedIblFactors(surface, no_v, base_dfg, coat_dfg, base_fresnel_override,
        HsBsdfF0(surface), 1.0 - saturate(surface.coat_weight) * HsBsdfCoatFresnel(no_v),
        diffuse, substrate_specular, coat_specular);
}

float3 HsBsdfSheenColor(HsSurfaceClosure surface)
{
    return saturate(surface.sheen_weight) * saturate(surface.sheen_color);
}

float HsBsdfSheenSubstrateScale(HsSurfaceClosure surface)
{
    float3 color = HsBsdfSheenColor(surface);
    // Estevez/Kulla 2017 layer by min(1-color*E(wo), 1-color*E(wi)).
    // Until a Charlie directional-albedo table is supplied, use the conservative
    // bound E<=1. This loses substrate energy but never substitutes the GGX DFG.
    return 1.0 - max(color.x, max(color.y, color.z));
}

float4 HsBsdfLayerProbabilities(HsSurfaceClosure surface, float3 view)
{
    float no_v = saturate(dot(normalize(surface.normal), view));
    float coat = saturate(surface.coat_weight) * HsBsdfCoatFresnel(no_v);
    float substrate = (1.0 - coat) * HsBsdfSheenSubstrateScale(surface);
    float transmission = HsBsdfThinTransmissionWeight(surface);
    float base_energy = max(0.0, HsBsdfLuminance(HsBsdfF0(surface))
        + HsBsdfLuminance((1.0 - HsBsdfMetallic(surface)) * surface.base_color));
    // These are proposal probabilities, not extra BRDF factors. Pdf and Sample
    // use the same view-dependent mixture and retain rejected VNDF reflections.
    float4 weights = float4(substrate * (1.0 - transmission) * base_energy,
                            coat, HsBsdfLuminance(HsBsdfSheenColor(surface)),
                            substrate * transmission * HsBsdfLuminance(HsBsdfThinTransmissionColor(surface)));
    float total = dot(weights, float4(1.0, 1.0, 1.0, 1.0));
    return total > 0.0 ? weights / total : float4(1.0, 0.0, 0.0, 0.0);
}

void HsBsdfEvaluateLayeredComponentsView(HsSurfaceClosure surface, float3 view, float3 normal,
    float3 light, float base_fresnel_override, HsBsdfDirectView prepared,
    out float3 diffuse, out float3 specular)
{
    diffuse = 0.0;
    specular = 0.0;
    float no_v = dot(normal, view);
    float no_l = dot(normal, light);
    if (no_v <= 0.0 || no_l == 0.0)
    {
        return;
    }
    float transmission = HsBsdfThinTransmissionWeight(surface);
    // A back light reaches only the thin-transmission lobe; sheen and coat need NoL > 0.
    if (no_l < 0.0 && transmission <= 0.0)
    {
        return;
    }
    float3 substrate_diffuse = 0.0;
    float3 substrate_specular = 0.0;
    if (no_l > 0.0)
    {
        HsBsdfAnisotropicEvaluateComponentsView(surface, normal, view, light,
            base_fresnel_override, prepared.base, prepared.anisotropic, prepared.f0,
            substrate_diffuse, substrate_specular);
        substrate_diffuse *= 1.0 - transmission;
        substrate_specular *= 1.0 - transmission;
        if (transmission > 0.0)
        {
            const float3 scatter_dir = normalize(light + normal * 0.45);
            const float scatter_cosine = saturate(dot(view, -scatter_dir));
            const float scatter_squared = scatter_cosine * scatter_cosine;
            const float wrap_scatter = scatter_squared * scatter_squared * 0.18 * saturate(1.0 - no_l);
            substrate_diffuse += transmission * HsBsdfThinTransmissionColor(surface) * (HsBsdfInvPi * wrap_scatter);
        }
    }
    else
    {
        const float3 back_dir = normalize(light + normal * 0.35);
        const float back_cosine = saturate(dot(view, -back_dir));
        const float back_squared = back_cosine * back_cosine;
        const float view_scatter = back_squared * back_squared * 0.65;
        const float back_wrap = saturate((-no_l + 0.25) / 1.25);
        substrate_diffuse = transmission * HsBsdfThinTransmissionColor(surface) *
            (HsBsdfInvPi * (0.75 + view_scatter) * back_wrap / max(-no_l, 0.25));
    }
    float sheen_scale = HsBsdfSheenSubstrateScale(surface);
    substrate_diffuse *= sheen_scale;
    substrate_specular *= sheen_scale;
    diffuse = substrate_diffuse;
    specular = substrate_specular;
    if (no_l > 0.0 && surface.sheen_weight > 0.0 && any(surface.sheen_color > 0.0))
    {
        specular += HsBsdfSheenColor(surface) * HsBsdfCharlieEvaluateView(prepared.sheen,
            prepared.normal, prepared.view, light);
    }
    float coat_weight = saturate(surface.coat_weight);
    // The inherited coat normal attenuates entry and exit symmetrically. For
    // transmission the exit cosine is measured on the opposite sheet face.
    float coat_transmission = prepared.coat_entry
        * (1.0 - coat_weight * HsBsdfCoatFresnel(abs(no_l)));
    diffuse *= coat_transmission;
    specular *= coat_transmission;
    if (no_l > 0.0 && coat_weight > 0.0)
    {
        float3 coat_diffuse, coat_specular;
        HsBsdfBaseEvaluateOpticalComponentsView(HsBsdfCoatSurface(surface), prepared.normal,
            prepared.view, light, -1.0, prepared.coat, float3(0.04, 0.04, 0.04),
            coat_diffuse, coat_specular);
        specular += coat_weight * (coat_diffuse + coat_specular);
    }
}

float3 HsBsdfEvaluateLayeredComponentsView(HsSurfaceClosure surface, float3 view, float3 normal,
    float3 light, float base_fresnel_override, HsBsdfDirectView prepared, out float3 diffuse)
{
    float3 specular;
    HsBsdfEvaluateLayeredComponentsView(surface, view, normal, light, base_fresnel_override,
        prepared, diffuse, specular);
    return diffuse + specular;
}

float3 HsBsdfEvaluateLayeredComponentsPrepared(HsSurfaceClosure surface, float3 view, float3 normal,
    float3 light, float base_fresnel_override, out float3 diffuse)
{
    return HsBsdfEvaluateLayeredComponentsView(surface, view, normal, light, base_fresnel_override,
        HsBsdfPrepareDirectView(surface, view, normal), diffuse);
}

float3 HsBsdfEvaluateLayeredOpticalPrepared(HsSurfaceClosure surface, float3 view, float3 normal,
                                            float3 wi, float base_fresnel_override)
{
    float3 diffuse;
    return HsBsdfEvaluateLayeredComponentsPrepared(surface, view, normal, normalize(wi),
        base_fresnel_override, diffuse);
}

float3 HsBsdfEvaluateOptical(HsSurfaceClosure surface, float3 wo, float3 wi, float base_fresnel_override)
{
    if (surface.unlit)
    {
        return 0.0;
    }
    if (!HsBsdfHasLayers(surface))
    {
        return HsBsdfBaseEvaluateOptical(surface, wo, wi, base_fresnel_override);
    }
    float3 view = normalize(wo);
    surface = HsBsdfOrientThinSurface(surface, view);
    float3 normal = normalize(surface.normal);
    return HsBsdfEvaluateLayeredOpticalPrepared(surface, view, normal, wi, base_fresnel_override);
}

float3 HsBsdfEvaluate(HsSurfaceClosure surface, float3 wo, float3 wi)
{
    return HsBsdfEvaluateOptical(surface, wo, wi, -1.0);
}

// Point/spot lights share prepared view and normal; each light is normalized once.
void HsBsdfEvaluateComponentsOpticalView(HsSurfaceClosure surface, float3 view, float3 normal,
    float3 wi, float base_fresnel_override, HsBsdfDirectView prepared,
    out float3 diffuse, out float3 specular)
{
    diffuse = 0.0;
    specular = 0.0;
    if (!surface.unlit)
    {
        float3 light = normalize(wi);
        if (HsBsdfHasLayers(surface))
        {
            HsBsdfEvaluateLayeredComponentsView(surface, view, normal, light,
                base_fresnel_override, prepared, diffuse, specular);
        }
        else
        {
            HsBsdfBaseEvaluateOpticalComponentsView(surface, normal, view, light,
                base_fresnel_override, prepared.base, prepared.f0, diffuse, specular);
        }
    }
    specular = max(specular, 0.0);
}

void HsBsdfEvaluateComponentsOpticalPrepared(HsSurfaceClosure surface, float3 view, float3 normal,
    bool flip_thin_normal, float3 wi, float base_fresnel_override,
    out float3 diffuse, out float3 specular)
{
    HsSurfaceClosure oriented = surface;
    if (flip_thin_normal) oriented.normal = -oriented.normal;
    HsBsdfEvaluateComponentsOpticalView(oriented, view, normal, wi, base_fresnel_override,
        HsBsdfPrepareDirectView(oriented, view, normal), diffuse, specular);
}

void HsBsdfEvaluateComponentsOptical(HsSurfaceClosure surface, float3 wo, float3 wi, float base_fresnel_override,
                              out float3 diffuse, out float3 specular)
{
    float3 view = normalize(wo);
    bool flip = HsBsdfThinTransmissionWeight(surface) > 0.0 && dot(surface.normal, view) < 0.0;
    float3 normal = normalize(flip ? -surface.normal : surface.normal);
    HsBsdfEvaluateComponentsOpticalPrepared(surface, view, normal, flip, wi, base_fresnel_override, diffuse, specular);
}

void HsBsdfEvaluateComponents(HsSurfaceClosure surface, float3 wo, float3 wi,
                              out float3 diffuse, out float3 specular)
{
    HsBsdfEvaluateComponentsOptical(surface, wo, wi, -1.0, diffuse, specular);
}

// Author thickness is the low path optical distance. Hero front/back depths
// can supply the actual refracted path instead; opacity remains coverage.
float3 HsBsdfSolidBeerLambert(HsSurfaceClosure surface, float optical_path_m)
{
    return exp(-max(surface.absorption_per_m, 0.0) * max(optical_path_m, 0.0));
}

// Every view-only term of the layered mixture is prepared once per pixel: the
// lobe proposal probabilities, both shading frames, both VNDF stretched views
// and the direct-light view terms (substrate/coat Smith, anisotropic frame),
// which a caller that already holds them shares instead of recomputing. A
// sample derives one half vector and evaluates the mixture pdf once; the
// proposal lobe's own density is a term of that sum and is reused for its
// null-sample test.
struct HsBsdfSamplingContext
{
    float3 view;
    float3 normal;
    float4 probabilities;
    float3 tangent, bitangent;
    HsBsdfDirectView direct;
    HsBsdfVndfView substrate_vndf, coat_vndf;
    float substrate_specular_probability, coat_specular_probability;
    bool unlit;
    bool layered;
    bool rejected_view;
};

// The surface is oriented to the unit view (HsBsdfOrientThinSurface) and
// direct is its HsBsdfPrepareDirectView; HsBsdfSamplePrepared takes the same surface.
HsBsdfSamplingContext HsBsdfPrepareSamplingView(HsSurfaceClosure surface, HsBsdfDirectView direct)
{
    HsBsdfSamplingContext context = (HsBsdfSamplingContext)0;
    context.unlit = surface.unlit;
    if (context.unlit)
    {
        return context;
    }
    context.layered = HsBsdfHasLayers(surface);
    if (!context.layered)
    {
        return context;
    }
    context.view = direct.view;
    context.normal = direct.normal;
    context.direct = direct;
    context.rejected_view = dot(context.normal, context.view) <= 0.0;
    if (context.rejected_view)
    {
        return context;
    }
    context.probabilities = HsBsdfLayerProbabilities(surface, context.view);
    context.tangent = HsBsdfTangent(context.normal);
    context.bitangent = cross(context.normal, context.tangent);
    const float3 view_local = HsBsdfToLocal(context.view, context.tangent, context.bitangent, context.normal);
    context.substrate_specular_probability = HsBsdfSpecularProbability(surface);
    if (surface.anisotropy != 0.0)
    {
        context.substrate_vndf = HsBsdfPrepareVndfView(HsBsdfToLocal(context.view, direct.anisotropic.tangent,
            direct.anisotropic.bitangent, context.normal), direct.anisotropic.alpha);
    }
    else
    {
        context.substrate_vndf = HsBsdfPrepareVndfView(view_local, HsBsdfAlpha(surface).xx);
    }
    if (context.probabilities.y > 0.0)
    {
        const HsSurfaceClosure coat = HsBsdfCoatSurface(surface);
        context.coat_specular_probability = HsBsdfSpecularProbability(coat);
        context.coat_vndf = HsBsdfPrepareVndfView(view_local, HsBsdfAlpha(coat).xx);
    }
    return context;
}

// Substrate (x) and coat (y) lobe densities for one unit light direction with
// NoL > 0; zero where the half vector faces away, as in HsBsdfBasePdf.
float2 HsBsdfLayerLobePdfs(HsSurfaceClosure surface, HsBsdfSamplingContext context, float3 light, float no_l)
{
    const float3 half_sum = context.view + light;
    const float half_length_squared = dot(half_sum, half_sum);
    if (half_length_squared <= 0.0)
    {
        return 0.0;
    }
    const float3 half_vector = half_sum * rsqrt(half_length_squared);
    const float no_h = dot(context.normal, half_vector);
    if (no_h <= 0.0 || dot(context.view, half_vector) <= 0.0)
    {
        return 0.0;
    }
    const float diffuse_pdf = no_l * HsBsdfInvPi;
    float substrate_specular = 0.0;
    if (surface.anisotropy != 0.0)
    {
        const HsBsdfAnisotropicView anisotropic = context.direct.anisotropic;
        substrate_specular = HsBsdfAnisotropicD(HsBsdfToLocal(half_vector, anisotropic.tangent,
            anisotropic.bitangent, context.normal), anisotropic.alpha) / (2.0 * anisotropic.view_smith_denominator);
    }
    else
    {
        substrate_specular = HsBsdfDSquared(saturate(no_h), context.direct.base.alpha_squared) /
            (2.0 * context.direct.base.view_smith_denominator);
    }
    float2 result;
    result.x = lerp(diffuse_pdf, substrate_specular, context.substrate_specular_probability);
    result.y = context.probabilities.y > 0.0
        ? lerp(diffuse_pdf, HsBsdfDSquared(saturate(no_h), context.direct.coat.alpha_squared) /
            (2.0 * context.direct.coat.view_smith_denominator), context.coat_specular_probability)
        : 0.0;
    return result;
}

HsBsdfSampleResult HsBsdfSamplePrepared(HsSurfaceClosure surface, float3 wo,
    HsBsdfSamplingContext context, float u_lobe, float2 u_dir)
{
    if (context.unlit)
    {
        return (HsBsdfSampleResult)0;
    }
    if (!context.layered)
    {
        return HsBsdfBaseSample(surface, wo, u_lobe, u_dir);
    }
    HsBsdfSampleResult result = (HsBsdfSampleResult)0;
    if (context.rejected_view)
    {
        return result;
    }
    // 0: substrate, 1: coat, 2: sheen, 3: thin transmission.
    uint lobe = 3u;
    if (u_lobe < context.probabilities.x) lobe = 0u;
    else if (u_lobe < context.probabilities.x + context.probabilities.y) lobe = 1u;
    else if (u_lobe < context.probabilities.x + context.probabilities.y + context.probabilities.z) lobe = 2u;
    float3 light = 0.0;
    if (lobe <= 1u)
    {
        const bool anisotropic = lobe == 0u && surface.anisotropy != 0.0;
        const float3 tangent = anisotropic ? context.direct.anisotropic.tangent : context.tangent;
        const float3 bitangent = anisotropic ? context.direct.anisotropic.bitangent : context.bitangent;
        const bool specular = lobe == 1u
            ? 0.0 < context.coat_specular_probability
            : u_lobe / context.probabilities.x < context.substrate_specular_probability;
        if (specular)
        {
            HsBsdfVndfView vndf = context.coat_vndf;
            if (lobe == 0u) vndf = context.substrate_vndf;
            const float3 half_vector = HsBsdfSampleVndfPrepared(vndf, u_dir, tangent, bitangent, context.normal);
            if (dot(context.view, half_vector) <= 0.0)
            {
                return result;
            }
            light = reflect(-context.view, half_vector);
            if (dot(context.normal, light) <= 0.0)
            {
                return result;
            }
        }
        else
        {
            light = HsBsdfSampleCosineHemisphere(u_dir, tangent, bitangent, context.normal);
        }
    }
    else if (lobe == 2u)
    {
        const float cosine = u_dir.x;
        const float sine = sqrt(max(0.0, 1.0 - cosine * cosine));
        const float phi = 2.0 * HsBsdfPi * u_dir.y;
        light = HsBsdfToWorld(float3(sine * cos(phi), sine * sin(phi), cosine),
            context.tangent, context.bitangent, context.normal);
    }
    else
    {
        light = HsBsdfSampleCosineHemisphere(u_dir, context.tangent, context.bitangent, -context.normal);
    }
    result.wi = normalize(light);
    const float no_l = dot(context.normal, result.wi);
    // Reflection lobes have no density below the sheet; only sheen and
    // transmission proposals fall through to the transmission density.
    if (no_l == 0.0 || (no_l < 0.0 && lobe <= 1u))
    {
        return (HsBsdfSampleResult)0;
    }
    if (no_l < 0.0)
    {
        result.pdf = context.probabilities.w * (-no_l) * HsBsdfInvPi;
    }
    else
    {
        // The primary Charlie reference recommends uniform hemisphere sampling.
        const float2 lobe_pdfs = HsBsdfLayerLobePdfs(surface, context, result.wi, no_l);
        // A null proposal-lobe density rejects the sample exactly as its own sampler did.
        if (lobe <= 1u && (lobe == 0u ? lobe_pdfs.x : lobe_pdfs.y) <= 0.0)
        {
            return (HsBsdfSampleResult)0;
        }
        result.pdf = context.probabilities.x * lobe_pdfs.x + context.probabilities.y * lobe_pdfs.y
            + context.probabilities.z * (0.5 * HsBsdfInvPi);
    }
    result.f = HsBsdfEvaluate(surface, context.view, result.wi);
    result.valid = result.pdf > 0.0;
    if (!result.valid)
    {
        return (HsBsdfSampleResult)0;
    }
    return result;
}

float HsBsdfSpecularPdfPrepared(HsSurfaceClosure surface, float3 view, float3 normal, float3 light,
    float w_base, float w_coat, float w_sheen)
{
    const float no_v = dot(normal, view);
    const float no_l = dot(normal, light);
    if (no_v <= 0.0 || no_l <= 0.0) return 0.0;
    const float3 half_sum = view + light;
    const float half_len2 = dot(half_sum, half_sum);
    if (half_len2 <= 0.0) return 0.0;
    const float3 half_vec = half_sum * rsqrt(half_len2);
    const float no_h = dot(normal, half_vec);
    const float vo_h = dot(view, half_vec);
    float base_pdf = 0.0;
    if (no_h > 0.0 && vo_h > 0.0)
    {
        if (surface.anisotropy != 0.0)
        {
            float3 tangent, bitangent;
            HsBsdfAnisotropicFrame(surface, normal, tangent, bitangent);
            const float2 alpha = HsBsdfAnisotropicAlpha(surface);
            base_pdf = HsBsdfAnisotropicD(HsBsdfToLocal(half_vec, tangent, bitangent, normal), alpha) /
                (2.0 * HsBsdfAnisotropicSmithDenominator(HsBsdfToLocal(view, tangent, bitangent, normal), alpha));
        }
        else
        {
            const float alpha = HsBsdfAlpha(surface);
            const float a2 = alpha * alpha;
            const float denom = no_v + sqrt(a2 + (1.0 - a2) * no_v * no_v);
            base_pdf = HsBsdfDSquared(no_h, a2) / (2.0 * denom);
        }
    }
    if (w_coat <= 0.0 && w_sheen <= 0.0) return base_pdf;
    float coat_pdf = 0.0;
    if (w_coat > 0.0 && no_h > 0.0 && vo_h > 0.0)
    {
        const float alpha_c = HsBsdfAlpha(HsBsdfCoatSurface(surface));
        const float a2c = alpha_c * alpha_c;
        const float denom_c = no_v + sqrt(a2c + (1.0 - a2c) * no_v * no_v);
        coat_pdf = HsBsdfDSquared(no_h, a2c) / (2.0 * denom_c);
    }
    return w_base * base_pdf + w_coat * coat_pdf + w_sheen * (0.5 * HsBsdfInvPi);
}

// Samples only specular lobes (base GGX/anisotropic VNDF, coat GGX VNDF, optional sheen)
// so stochastic SSR never wastes dielectric ray budget on diffuse hemisphere samples.
HsBsdfSampleResult HsBsdfSampleSpecularPrepared(HsSurfaceClosure surface, float3 wo, float u_lobe, float2 u_dir)
{
    HsBsdfSampleResult result = (HsBsdfSampleResult)0;
    if (surface.unlit) return result;
    const float3 view = normalize(wo);
    if (HsBsdfThinTransmissionWeight(surface) > 0.0 && dot(surface.normal, view) < 0.0)
        surface.normal = -surface.normal;
    const float3 normal = normalize(surface.normal);
    const float no_v = dot(normal, view);
    if (no_v <= 0.0) return result;

    const float coat = saturate(surface.coat_weight) * HsBsdfCoatFresnel(no_v);
    const float substrate = (1.0 - coat) * HsBsdfSheenSubstrateScale(surface);
    const float transmission = HsBsdfThinTransmissionWeight(surface);
    const float w_base_raw = substrate * (1.0 - transmission) * max(HsBsdfLuminance(HsBsdfF0(surface)), 1e-4);
    const float w_coat_raw = coat;
    const float w_sheen_raw = (surface.sheen_weight > 0.0 && any(surface.sheen_color > 0.0))
        ? HsBsdfLuminance(HsBsdfSheenColor(surface)) : 0.0;
    const float w_total = w_base_raw + w_coat_raw + w_sheen_raw;
    const float w_base = w_total > 0.0 ? w_base_raw / w_total : 1.0;
    const float w_coat = w_total > 0.0 ? w_coat_raw / w_total : 0.0;
    const float w_sheen = w_total > 0.0 ? w_sheen_raw / w_total : 0.0;

    // Trim extreme grazing GGX VNDF tail slightly (FidelityFX SSSR style) to avoid fireflies.
    const float2 u_vndf = float2(u_dir.x * 0.96, u_dir.y);
    float3 tangent, bitangent;
    if (u_lobe < w_base)
    {
        float3 half_vector;
        if (surface.anisotropy != 0.0)
        {
            HsBsdfAnisotropicFrame(surface, normal, tangent, bitangent);
            half_vector = HsBsdfSampleAnisotropicVisibleNormal(view, u_vndf, HsBsdfAnisotropicAlpha(surface),
                tangent, bitangent, normal);
        }
        else
        {
            tangent = HsBsdfTangent(normal);
            bitangent = cross(normal, tangent);
            half_vector = HsBsdfSampleVisibleNormal(surface, view, u_vndf, tangent, bitangent, normal);
        }
        if (dot(view, half_vector) <= 0.0) return result;
        result.wi = reflect(-view, half_vector);
    }
    else if (u_lobe < w_base + w_coat)
    {
        tangent = HsBsdfTangent(normal);
        bitangent = cross(normal, tangent);
        const float3 half_vector = HsBsdfSampleVisibleNormal(HsBsdfCoatSurface(surface), view,
            u_vndf, tangent, bitangent, normal);
        if (dot(view, half_vector) <= 0.0) return result;
        result.wi = reflect(-view, half_vector);
    }
    else
    {
        tangent = HsBsdfTangent(normal);
        bitangent = cross(normal, tangent);
        const float cosine = u_dir.x;
        const float sine = sqrt(max(0.0, 1.0 - cosine * cosine));
        const float phi = 2.0 * HsBsdfPi * u_dir.y;
        result.wi = HsBsdfToWorld(float3(sine * cos(phi), sine * sin(phi), cosine),
            tangent, bitangent, normal);
    }
    result.wi = normalize(result.wi);
    if (dot(normal, result.wi) <= 0.0) return (HsBsdfSampleResult)0;
    result.pdf = HsBsdfSpecularPdfPrepared(surface, view, normal, result.wi, w_base, w_coat, w_sheen);
    result.valid = result.pdf > 0.0;
    return result;
}

uint HsBsdfReverseBits(uint bits)
{
    bits = (bits << 16) | (bits >> 16);
    bits = ((bits & 0x55555555u) << 1) | ((bits & 0xAAAAAAAAu) >> 1);
    bits = ((bits & 0x33333333u) << 2) | ((bits & 0xCCCCCCCCu) >> 2);
    bits = ((bits & 0x0F0F0F0Fu) << 4) | ((bits & 0xF0F0F0F0u) >> 4);
    return ((bits & 0x00FF00FFu) << 8) | ((bits & 0xFF00FF00u) >> 8);
}

#endif
