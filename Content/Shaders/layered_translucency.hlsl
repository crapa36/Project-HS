#include "project_hs.hlsl"

cbuffer LayeredTranslucencyConstants : HS_TRANSLUCENCY_CBV_BINDING
{
    uint4 LayeredTranslucencyInfo; // current layer, layer budget, phase, reserved.
};
Texture2D<float> LayeredTranslucencyFrontDepth[4] : HS_TRANSLUCENCY_SRV_REGISTER(HS_TRANSLUCENCY_SRV_FRONT_DEPTH);
Texture2D<uint2> LayeredTranslucencyFrontIdentity[4] : HS_TRANSLUCENCY_SRV_REGISTER(HS_TRANSLUCENCY_SRV_FRONT_IDENTITY);
Texture2D<uint> LayeredTranslucencyFrontOpticalComponent[4] : HS_TRANSLUCENCY_SRV_REGISTER(HS_TRANSLUCENCY_SRV_FRONT_OPTICAL_COMPONENT);
Texture2D<float4> LayeredTranslucencyBackground : HS_TRANSLUCENCY_SRV_REGISTER(HS_TRANSLUCENCY_SRV_BACKGROUND);

bool HsRefractedUv(float2 source_uv, float3 exit_world, bool water, out float2 uv, out float exit_depth)
{
    const float4 clip=mul(float4(exit_world,1.0),ViewProjection);
    uv=source_uv;
    exit_depth=0.0;
    if(clip.w<=0.0) return false;
    exit_depth=clip.z/clip.w;
    uv=HsSurfaceClipUv(clip);
    if(water)
    {
        // Fade the displacement over its own footprint at the edge of the available background.
        const float2 offset=uv-source_uv;
        const float2 margin=float2(offset.x<0.0 ? source_uv.x : 1.0-source_uv.x,
            offset.y<0.0 ? source_uv.y : 1.0-source_uv.y);
        const float2 room=margin/max(2.0*abs(offset),1e-6);
        uv=source_uv+offset*smoothstep(0.0,1.0,min(room.x,room.y));
    }
    return all(uv>=0.0) && all(uv<1.0);
}

// Ordered layers supply their current background and a path length for certified solids.
float3 HsTranslucencyLighting(HsSurfaceClosure surface, float3 world,
    float2 pixel, float3 view, float3 normal, float3 transmitted,
    float component_path, bool water, bool layer_transport, float3 layer_background, float3 world_dx, float3 world_dy)
{
#ifdef HS_CAPTURE_TRANSLUCENCY_DIAGNOSTICS
    if(IndirectArguments.Load(28u)==2u) { HsTranslucencyDiagnosticsAdd(27u); return 0.0; }
#endif
    surface.normal=normal;
    const float solid=saturate(surface.solid_transmission_weight);
    const bool total_internal=solid>0.0 && dot(transmitted,transmitted)==0.0;
    const float base_fresnel_override=total_internal ? 1.0 : -1.0;
    const HsBsdfDirectView prepared=HsBsdfPrepareDirectView(surface,view,normal);
    float3 diffuse,specular,ambient_specular,ambient_diffuse;
    EnvironmentLightingComponents(solid<1.0,surface,world,HsLightAllMask,
        ShadowVisibility(world,world_dx,world_dy),base_fresnel_override,prepared,diffuse,specular,ambient_specular,ambient_diffuse);
    if(solid==0.0) return HsFogSurface(diffuse+specular+surface.emission,world,pixel);
    const float nv=prepared.no_v;
    const float fresnel=total_internal ? 1.0 :
        HsBsdfSchlickFresnel(prepared.solid_f0.xxx,nv).x;
    if(total_internal)
    {
        // The actual solid interface has unit Fresnel under TIR. The shared
        // evaluator already applied it to the authored solid fraction, with
        // original GGX/anisotropy/layers/proposal/PDF and one ambient sample loop.
        return HsFogSurface(diffuse*(1.0-solid)+specular+surface.emission,world,pixel);
    }
    const float path_per_m=rcp(max(abs(water ? transmitted.y : dot(transmitted,normal)),1e-4));
    const float full_path=component_path>=0.0 ? component_path : surface.thickness_m*path_per_m;
    float optical_path=full_path;
    const bool into_water=water && transmitted.y<0.0;
    const int2 source_pixel=int2(pixel);
    const float2 source_uv=HsSurfaceRasterUv(source_pixel);
    float2 background_uv=source_uv;
    float background_view_depth=VmDepthRange.x;
    const bool fog_enabled=HsFogEnabled();
    int2 background_pixel=source_pixel;
    float background_depth=0.0;
    if(!layer_transport || into_water)
    {
        background_depth=SurfaceDepth.Load(int3(source_pixel,0));
        if(background_depth>0.0)
        {
            const float3 hit=HsReconstructSurfaceRelative(source_uv,background_depth)+SurfaceViewOrigin.xyz;
            if(into_water) optical_path=min(full_path,max(0.0,world.y-hit.y)*path_per_m);
            background_view_depth=HsFogViewDepth(hit);
        }
    }
    if(MaterialQualityOptions.w>0.0)
    {
        const uint next=LayeredTranslucencyInfo.x+1u;
        const bool has_next=layer_transport && next<LayeredTranslucencyInfo.y;
        float refraction_path=optical_path;
        if(into_water && has_next)
        {
            const float next_depth=LayeredTranslucencyFrontDepth[next].Load(int3(source_pixel,0));
            if(next_depth>background_depth)
            {
                // Refract to the first visible layer. The opaque bottom still bounds bulk absorption.
                const float next_y=HsReconstructSurfaceRelative(source_uv,next_depth).y+SurfaceViewOrigin.y;
                refraction_path=min(optical_path,max(0.0,world.y-next_y)*path_per_m);
            }
        }
        const float3 exit_world=world+transmitted*refraction_path;
        float2 uv;
        float exit_depth;
        if(HsRefractedUv(source_uv,exit_world,into_water,uv,exit_depth))
        {
            const int2 sample_pixel=int2(uv*ScreenSize.xy);
            if(any(sample_pixel!=source_pixel))
            {
                const int3 sample_location=int3(sample_pixel,0);
                const float opaque_depth=SurfaceDepth.Load(sample_location);
                float scene_depth=opaque_depth;
                if(has_next)
                    scene_depth=max(scene_depth,LayeredTranslucencyFrontDepth[next].Load(sample_location));
                const float2 raster_uv=HsSurfaceRasterUv(sample_pixel);
                float3 hit=0.0;
                bool accepted=layer_transport && scene_depth==0.0 && exit_depth>=0.0;
                if(scene_depth>0.0)
                {
                    hit=HsReconstructSurfaceRelative(raster_uv,scene_depth)+SurfaceViewOrigin.xyz;
                    if(into_water && scene_depth==opaque_depth) accepted=hit.y<=world.y;
                    else accepted=scene_depth<=exit_depth && dot(hit-exit_world,transmitted)>=0.0;
                }
                if(accepted)
                {
                    background_pixel=sample_pixel;
                    background_uv=raster_uv;
                    background_depth=opaque_depth;
                    background_view_depth=HsFogViewDepth(hit);
                    if(into_water)
                    {
                        // Even when a transparent layer supplies the color, only opaque geometry ends the water column.
                        if(opaque_depth>0.0 && opaque_depth!=scene_depth)
                            hit=HsReconstructSurfaceRelative(raster_uv,opaque_depth)+SurfaceViewOrigin.xyz;
                        optical_path=opaque_depth>0.0 ? min(full_path,max(0.0,world.y-hit.y)*path_per_m) : full_path;
                    }
                }
            }
        }
    }
    float3 background;
    if(layer_transport)
        background=all(background_pixel==source_pixel) ? layer_background :
            LayeredTranslucencyBackground.Load(int3(background_pixel,0)).rgb;
    else if(background_depth>0.0)
        background=fog_enabled ? VmRawOpaqueHdr.Load(int3(background_pixel,0)).rgb : HdrColor.Load(int3(background_pixel,0)).rgb;
    else background=EnvironmentSkyRadiance(transmitted);
    if(water)
    {
        // Sky/probe reflection follows Fresnel only; the turbid bottom must not dim it.
        // Only the direct sun lobe stays bounded against the scene seen through the water.
        const float seen=max(dot(background,float3(.2126,.7152,.0722)),1e-4);
        const float3 direct_specular=max(specular-ambient_specular,0.0);
        const float peak=max(direct_specular.r,max(direct_specular.g,direct_specular.b));
        specular=ambient_specular+direct_specular*min(1.0,.6*seen/max(peak,1e-6));
    }
    const float coat=saturate(surface.coat_weight);
    const float coat_transmission=prepared.coat_entry*
        (1.0-coat*HsBsdfCoatFresnel(abs(dot(transmitted,normal))));
    // The base closure supplies the authored interface/transmission tint.
    // Bulk Beer absorption remains the separately authored inverse-metre RGB.
    const float3 transmission_weight=saturate(surface.base_color)*HsBsdfSolidBeerLambert(surface,optical_path)*
        (solid*(1.0-fresnel)*coat_transmission);
    const float3 raw_surface=diffuse*(1.0-solid)+specular+surface.emission;
    if(!fog_enabled) return raw_surface+transmission_weight*background;
    const HsVolumetricTransport prefix=HsFogPrefix(world,pixel);
    if(layer_transport)
    {
        float3 through=layer_background-prefix.radiance;
        if(any(background_pixel!=source_pixel))
        {
            // The displaced texel carries its own camera-to-interface fog.
            const HsVolumetricTransport sampled=HsSampleVolumetricTransport(background_uv,HsFogViewDepth(world));
            if(sampled.transmittance>=0.001)
                through=max(background-sampled.radiance,0.0)*(prefix.transmittance/sampled.transmittance);
        }
        return prefix.radiance+prefix.transmittance*raw_surface+
            transmission_weight*through;
    }
    // Behind the interface, integrate only the front-to-background interval.
    // A missing opaque exit uses the global sky at the fog far distance.
    const HsVolumetricTransport interval=HsSampleVolumetricInterval(background_uv,
        HsFogViewDepth(world),background_view_depth);
    const float3 incoming=interval.radiance+interval.transmittance*background;
    return prefix.radiance+prefix.transmittance*(raw_surface+transmission_weight*incoming);
}

float3 HsTranslucencyLighting(HsSurfaceClosure surface, float3 world, float2 pixel, bool front, bool water,
    float3 world_dx, float3 world_dy)
{
    const float3 view=normalize(CameraTime.xyz-world);
    float3 normal=normalize(surface.normal);
    if(dot(normal,view)<0.0) normal=-normal;
    const float eta=front ? 1.0/surface.ior : surface.ior;
    const float3 transmitted=refract(-view,normal,eta);
    return HsTranslucencyLighting(surface,world,pixel,view,normal,transmitted,-1.0,water,false,0.0,world_dx,world_dy);
}

HsSurfaceClosure HsWaterSurfaceClosure(float thickness, float2 world_xz, HsSceneGradients gradients)
{
    // The mesh already accounts for the bulk relief. Feather only across the exposed half of the residual height.
    const float coverage=smoothstep(0.0,0.5*TerrainSourceHeightScale.x,thickness);
    const float ripple_tiles_per_metre=1.65;
    const float2 uv=world_xz*ripple_tiles_per_metre;
    const float2 dx=gradients.worldDx.xz*ripple_tiles_per_metre, dy=gradients.worldDy.xz*ripple_tiles_per_metre;
    const float2 ripple=MeadowWaterNormal.SampleGrad(EnvironmentWrap,
        float3(uv + CameraTime.w * float2(-.037,.012),0), dx, dy)*2-1;
    // The crossing wave train uses a rotated tile; turn its slopes back into world axes.
    const float2 cross_uv=float2(-uv.y,uv.x)*1.57 + CameraTime.w*float2(-.022,-.015);
    const float2 cross_wave=MeadowWaterNormal.SampleGrad(EnvironmentWrap,float3(cross_uv,0),
        float2(-dx.y,dx.x)*1.57,float2(-dy.y,dy.x)*1.57)*2-1;
    const float ripple_strength=coverage*lerp(.14,1.0,smoothstep(.032,.130,thickness));
    // The ripple tile holds gentle capillary ripples (p99 slope ~0.15), like a still puddle.
    const float2 slope=(ripple*.55 + float2(cross_wave.y,-cross_wave.x)*.30)*ripple_strength;
    const float3 normal=normalize(float3(slope.x,1,slope.y));
    // Soil breaks the wet edge while the open water reflects a narrower patch of sky.
    // A mirror-sharp lobe only shows the water toward the sun; keep the glint broader.
    const float roughness=lerp(.24,.11,coverage);
    // Muddy water tints what it transmits, so pools read darker and browner than the wet
    // soil around them from every direction. A diffuse body term picked up the backlit
    // forward scatter and blew out toward the sun.
    HsSurfaceClosure water=HsMaterialMakeSurfaceClosure(float3(.82,.78,.70),normal,roughness,0,1,coverage);
    water.solid_transmission_weight=1; water.ior=1.333;
    // Suspended soil removes blue first and attenuates strongly (turbid water reaches tens
    // per metre); clear-water absorption made shallow mud look icy and see-through.
    water.absorption_per_m=float3(10.0,16.0,28.0);
    water.thickness_m=max(0.0,thickness);
    water.normal_is_world=true;return water;
}

HsSurfaceClosure HsTranslucencyTransportSurface(SceneOutput input, bool front, HsSceneGradients gradients)
{
    HS_TRANSLUCENCY_DIAGNOSTICS_COUNT(18u);
    if(input.MaterialBindings.y == HS_MATERIAL_PROGRAM_WATER)
    {
        HS_TRANSLUCENCY_DIAGNOSTICS_COUNT(14u);
        return HsWaterSurfaceClosure(input.Uv.x,input.WorldPosition.xz,gradients);
    }
    const uint ordinal=input.MaterialBindings.y;
    if(!HsCharacterTranslucentOrdinalValid(ordinal)) { HS_TRANSLUCENCY_DIAGNOSTICS_COUNT(11u); discard; }
    // discard does not let DXC narrow the later dynamic material switch.
    const HsMaterialContext ctx=HsCharacterMaterialContext(input,front,gradients,ordinal,
        HsCharacterSurfaceContextDemand(ordinal) | HsContextShadingNormal | HsContextTangent);
    HS_TRANSLUCENCY_DIAGNOSTICS_COUNT(13u);
    const HsSurfaceClosure surface=HsCharacterClosureToWorld(HsCharacterEvaluateSurface(ctx,ordinal),ctx);
#ifdef HS_CAPTURE_TRANSLUCENCY_DIAGNOSTICS
    if(surface.opacity-0.001<0.0) HsTranslucencyDiagnosticsAdd(12u);
#endif
    clip(surface.opacity-0.001);
    return surface;
}

void HsTranslucencyClipOpacity(SceneOutput input, bool front, HsSceneGradients gradients)
{
    if(input.MaterialBindings.y == HS_MATERIAL_PROGRAM_WATER) return;
    const uint ordinal=input.MaterialBindings.y;
    if(!HsCharacterTranslucentOrdinalValid(ordinal)) { HS_TRANSLUCENCY_DIAGNOSTICS_COUNT(11u); discard; }
    const HsMaterialContext ctx=HsCharacterMaterialContext(input,front,gradients,ordinal,
        HsCharacterOpacityContextDemand(ordinal));
    const float opacity=HsCharacterEvaluateOpacity(ctx,ordinal);
#ifdef HS_CAPTURE_TRANSLUCENCY_DIAGNOSTICS
    if(opacity-0.001<0.0) HsTranslucencyDiagnosticsAdd(12u);
#endif
    clip(opacity-0.001);
}

float4 HsWeightedTranslucencyAccumulation(float3 color, float alpha, float3 world)
{
    const float z = saturate(length(world - CameraTime.xyz) / 180.0);
    // Both bases are positive, so cubes replace pow's log2/exp2 pairs exactly.
    const float coverage = min(1.0, alpha * 10.0) + 0.01, depth = 1.0 - z * 0.9;
    const float weight = clamp(coverage * coverage * coverage *
        1e8 * (depth * depth * depth), 1e-2, 3e3);
    return float4(color * alpha * weight, alpha * weight);
}

OitOutput CharacterTranslucentPS(SceneOutput input, bool front : SV_IsFrontFace)
{
    const HsSceneGradients gradients = RasterSceneGradients(input);
    if(!front && input.OpticalComponentId!=0u) discard;
    HsSurfaceClosure surface = HsTranslucencyTransportSurface(input, front, gradients);
    const float3 color = HsTranslucencyLighting(surface, input.WorldPosition, input.Position.xy, front,
        input.MaterialBindings.y==HS_MATERIAL_PROGRAM_WATER, gradients.worldDx, gradients.worldDy);
    const float alpha = saturate(surface.opacity);
    OitOutput output;
    output.Accumulation = HsWeightedTranslucencyAccumulation(color, alpha, input.WorldPosition);
    output.Revealage = alpha.xxxx;
    return output;
}

struct LayeredTranslucencyPeelFrontOutput
{
    uint2 InstanceKey : SV_Target0;
    uint OpticalComponentId : SV_Target1;
};

LayeredTranslucencyPeelFrontOutput LayeredTranslucencyPeelFrontPS(SceneOutput input HS_TRANSLUCENCY_DIAGNOSTICS_COVERAGE)
{
    const HsSceneGradients gradients=RasterSceneGradients(input);
    HS_TRANSLUCENCY_DIAGNOSTICS_ENTRY(input.Position.xy);
    if(input.InstanceKey.x==0u) { HS_TRANSLUCENCY_DIAGNOSTICS_COUNT(4u); discard; }
    const int3 pixel=int3(int2(input.Position.xy),0);
    const float opaque_depth=SurfaceDepth.Load(pixel);
    if(input.Position.z<=opaque_depth) { HS_TRANSLUCENCY_DIAGNOSTICS_COUNT(5u); discard; }
    if(LayeredTranslucencyInfo.x>0u)
    {
        const float previous=LayeredTranslucencyFrontDepth[LayeredTranslucencyInfo.x-1u].Load(pixel);
        if(previous<=0.0 || input.Position.z>=previous) { HS_TRANSLUCENCY_DIAGNOSTICS_COUNT(6u); discard; }
    }
    HsTranslucencyClipOpacity(input,true,gradients);
    HS_TRANSLUCENCY_DIAGNOSTICS_ACCEPT(input.Position.xy);
    LayeredTranslucencyPeelFrontOutput output;
    output.InstanceKey=input.InstanceKey;
    output.OpticalComponentId=input.OpticalComponentId;
    return output;
}

[earlydepthstencil]
OitOutput LayeredTranslucencyAccumulateUnpeeledPS(SceneOutput input HS_TRANSLUCENCY_DIAGNOSTICS_COVERAGE)
{
    const HsSceneGradients gradients=RasterSceneGradients(input);
    HS_TRANSLUCENCY_DIAGNOSTICS_ENTRY(input.Position.xy);
    // The read-only opaque DSV rejects z <= opaque before this shader runs.
    if(input.InstanceKey.x==0u) { HS_TRANSLUCENCY_DIAGNOSTICS_COUNT(4u); discard; }
    const int3 pixel=int3(int2(input.Position.xy),0);
    [loop] for(uint layer=0u;layer<LayeredTranslucencyInfo.y;++layer)
    {
        const uint descriptor=NonUniformResourceIndex(layer);
        const float front_depth=LayeredTranslucencyFrontDepth[descriptor].Load(pixel);
        if(input.Position.z<front_depth) continue;
        // Peeled depths strictly decrease. Only this layer can own a coincident fragment.
        if(input.Position.z==front_depth &&
            all(input.InstanceKey==LayeredTranslucencyFrontIdentity[descriptor].Load(pixel)) &&
            input.OpticalComponentId==LayeredTranslucencyFrontOpticalComponent[descriptor].Load(pixel))
        { HS_TRANSLUCENCY_DIAGNOSTICS_COUNT(10u); discard; }
        break;
    }
    const HsSurfaceClosure surface=HsTranslucencyTransportSurface(input,true,gradients);
    HS_TRANSLUCENCY_DIAGNOSTICS_ACCEPT(input.Position.xy);
    const float3 color=HsTranslucencyLighting(surface,input.WorldPosition,input.Position.xy,true,
        input.MaterialBindings.y==HS_MATERIAL_PROGRAM_WATER,gradients.worldDx,gradients.worldDy);
    const float alpha=saturate(surface.opacity);
    OitOutput output;
    output.Accumulation=HsWeightedTranslucencyAccumulation(color,alpha,input.WorldPosition);
    output.Revealage=float4(0.0,1.0,0.0,alpha);
    return output;
}

struct LayeredTranslucencyFrontGuideOutput
{
    float2 Motion;
    float2 History;
    float4 Classification;
    float2 Transport;
};

HsSurfaceClosure HsLayeredTranslucencySelectedSurface(SceneOutput input,uint hsHeroCoverage,
    HsSceneGradients gradients)
{
    HS_TRANSLUCENCY_DIAGNOSTICS_ENTRY(input.Position.xy);
    const uint layer=LayeredTranslucencyInfo.x;
    // A cleared front has zero identity and cannot authorize a composite.
    // Match the front peel's reserved-key rejection before its depth match.
    if(input.InstanceKey.x==0u) discard;
#ifdef HS_CAPTURE_TRANSLUCENCY_DIAGNOSTICS
    if(input.Position.z!=LayeredTranslucencyFrontDepth[layer].Load(int3(int2(input.Position.xy),0)))
    { HsTranslucencyDiagnosticsAdd(8u); discard; }
    if(any(input.InstanceKey!=LayeredTranslucencyFrontIdentity[layer].Load(int3(int2(input.Position.xy),0))))
    { HsTranslucencyDiagnosticsAdd(9u); discard; }
    if(input.OpticalComponentId!=LayeredTranslucencyFrontOpticalComponent[layer].Load(int3(int2(input.Position.xy),0)))
    { HsTranslucencyDiagnosticsAdd(9u); discard; }
#else
    // Composite/guide PSOs use early depth equality against this same
    // read-only front DSV. Keep the identity match for coincident instances.
    if(any(input.InstanceKey!=LayeredTranslucencyFrontIdentity[layer].Load(int3(int2(input.Position.xy),0))) ||
        input.OpticalComponentId!=LayeredTranslucencyFrontOpticalComponent[layer].Load(int3(int2(input.Position.xy),0))) discard;
#endif
    const HsSurfaceClosure surface=HsTranslucencyTransportSurface(input,true,gradients);
    HS_TRANSLUCENCY_DIAGNOSTICS_ACCEPT(input.Position.xy);
    return surface;
}

LayeredTranslucencyFrontGuideOutput HsTranslucencySurfaceGuides(SceneOutput input,HsSurfaceClosure surface,bool unpeeled_coverage)
{
    LayeredTranslucencyFrontGuideOutput output=(LayeredTranslucencyFrontGuideOutput)0;
    output.Classification=float4(HsEncodeSurfaceNormal(surface.normal),saturate(surface.opacity),surface.roughness);
    output.Transport=float2(surface.solid_transmission_weight>0.0?1.0:0.0,any(surface.emission>0.0)?1.0:0.0);
    const float2 current_uv=input.Position.xy*ScreenSize.zw-SurfaceJitterUv.xy;
    const float4 previous=input.PreviousUnjitteredClipPosition;
    const bool valid=input.HistoryConfidence>0.0 && SurfaceViewOrigin.w>0.5 &&
        input.Position.w>0.0 && previous.w>0.0 &&
        all(isfinite(input.Position)) && all(isfinite(current_uv)) && all(isfinite(previous)) &&
        !unpeeled_coverage;
    if(valid)
    {
        const float2 motion=HsSurfaceClipUv(previous)-current_uv;
        const float previous_depth=previous.z/previous.w;
        if(all(isfinite(motion))&&isfinite(previous_depth))
        {
            output.Motion=motion;
            output.History=float2(previous_depth,input.HistoryConfidence);
        }
    }
    return output;
}

float3 HsOpticalAxes(uint base, uint row)
{
    const uint offset=base+2u*row;
    return asfloat(uint3(MeshMaterialBindings[offset],MeshMaterialBindings[offset+1u].x));
}

float HsComponentOpticalPath(SceneOutput input,float3 transmitted)
{
    if(input.OpticalComponentId==0u) return -1.0;
    const uint page=LoadGeometryDrawRecord(PassValue>>2u).PageSlot;
    const uint2 header=MeshMaterialBindings[1u+page];
    float3 axes=HsOpticalAxes(header.x,input.OpticalComponentId-1u);
    if(header.y!=0u)
    {
        const uint4 clip=MonsterClipMeta[input.Mesh-10u][min(input.AnimationClip,4u)];
        // The cooked boxes span successive pose samples. Interpolate at interval centers.
        const float frame=max(0.0,input.AnimationProgress*float(clip.y-1u)-0.5);
        const uint i=(uint)frame;
        const uint first=clip.x/clip.w;
        axes*=lerp(HsOpticalAxes(header.y,first+i),HsOpticalAxes(header.y,first+min(i+1u,clip.y-1u)),frac(frame));
    }
    const InstanceData instance=HsLoadGpuSceneInstance(input.InstanceKey.x-1u);
    float sine,cosine;
    sincos(instance.Yaw,sine,cosine);
    const float3 normal=normalize(input.WorldNormal);
    const float3 n=float3(cosine*normal.x-sine*normal.z,normal.y,sine*normal.x+cosine*normal.z);
    const float3 r=float3(cosine*transmitted.x-sine*transmitted.z,transmitted.y,sine*transmitted.x+cosine*transmitted.z);
    axes=max(abs(instance.Scale.xyz)*axes,0.00001);
    // Ellipsoid chord anchored at the entry point with geometric normal n.
    const float3 scaled_ray=r/axes;
    return 2.0*abs(dot(n,r))/max(length(axes*n)*dot(scaled_ray,scaled_ray),1e-8);
}

float4 HsLayeredTranslucencyCompositeSurface(SceneOutput input,HsSurfaceClosure surface,
    HsSceneGradients gradients)
{
    const uint layer=LayeredTranslucencyInfo.x;
    const float3 to_eye=CameraTime.xyz-input.WorldPosition;
    const float3 view=normalize(to_eye);
    float3 normal=normalize(surface.normal);
    if(dot(normal,view)<0.0) normal=-normal;
    const float3 transmitted=refract(-view,normal,1.0/surface.ior);
    const int3 pixel=int3(int2(input.Position.xy),0);
    const float path=HsComponentOpticalPath(input,transmitted);
    const float3 background=LayeredTranslucencyBackground.Load(pixel).rgb;
    const float3 color=HsTranslucencyLighting(surface,input.WorldPosition,input.Position.xy,
        view,normal,transmitted,path,input.MaterialBindings.y==HS_MATERIAL_PROGRAM_WATER,true,background,gradients.worldDx,gradients.worldDy);
    return float4(lerp(background,color,saturate(surface.opacity)),1.0);
}

struct LayeredTranslucencyCompositeGuideOutput
{
    float4 Color:SV_Target0;
    float2 Motion:SV_Target1;
    float2 History:SV_Target2;
    float4 Classification:SV_Target3;
    float2 Transport:SV_Target4;
};

// The existing guide product is the final layer0 composite. Reuse its original
// surface before transport lighting or view-facing normal orientation.
[earlydepthstencil]
LayeredTranslucencyCompositeGuideOutput LayeredTranslucencyCompositeFrontPS(SceneOutput input HS_TRANSLUCENCY_DIAGNOSTICS_COVERAGE)
{
    const HsSceneGradients gradients=RasterSceneGradients(input);
#ifdef HS_CAPTURE_TRANSLUCENCY_DIAGNOSTICS
    const HsSurfaceClosure surface=HsLayeredTranslucencySelectedSurface(input,hsHeroCoverage,gradients);
#else
    const HsSurfaceClosure surface=HsLayeredTranslucencySelectedSurface(input,0u,gradients);
#endif
    const LayeredTranslucencyFrontGuideOutput guides=HsTranslucencySurfaceGuides(input,surface,
        OitRevealage.Load(int3(int2(input.Position.xy),0)).g>0.0);
    LayeredTranslucencyCompositeGuideOutput output;
    output.Color=HsLayeredTranslucencyCompositeSurface(input,surface,gradients);
    output.Motion=guides.Motion;
    output.History=guides.History;
    output.Classification=guides.Classification;
    output.Transport=guides.Transport;
    return output;
}

[earlydepthstencil]
float4 LayeredTranslucencyCompositeLayerPS(SceneOutput input HS_TRANSLUCENCY_DIAGNOSTICS_COVERAGE):SV_Target0
{
    const HsSceneGradients gradients=RasterSceneGradients(input);
#ifdef HS_CAPTURE_TRANSLUCENCY_DIAGNOSTICS
    const HsSurfaceClosure surface=HsLayeredTranslucencySelectedSurface(input,hsHeroCoverage,gradients);
#else
    const HsSurfaceClosure surface=HsLayeredTranslucencySelectedSurface(input,0u,gradients);
#endif
    return HsLayeredTranslucencyCompositeSurface(input,surface,gradients);
}
