#include "project_hs.hlsl"
#include "geometry.hlsli"
#include "triangle_sample.hlsli"

cbuffer LayeredTranslucencyConstants : HS_TRANSLUCENCY_CBV_BINDING
{
    uint4 LayeredTranslucencyInfo;
};
#ifdef HS_TRANSLUCENCY_COMPUTE
Texture2DArray<uint2> MlabNodesSrv : HS_TRANSLUCENCY_SRV_REGISTER(HS_TRANSLUCENCY_SRV_MLAB_NODES);
RWTexture2D<uint> MlabCountUav : HS_TRANSLUCENCY_UAV_REGISTER(HS_TRANSLUCENCY_UAV_MLAB_COUNT);
RWTexture2D<float> MlabGuideDepthUav : HS_TRANSLUCENCY_UAV_REGISTER(HS_TRANSLUCENCY_UAV_GUIDE_DEPTH);
RWTexture2D<float2> MlabGuideMotionUav : HS_TRANSLUCENCY_UAV_REGISTER(HS_TRANSLUCENCY_UAV_GUIDE_MOTION);
RWTexture2D<float2> MlabGuideHistoryUav : HS_TRANSLUCENCY_UAV_REGISTER(HS_TRANSLUCENCY_UAV_GUIDE_HISTORY);
RWTexture2D<float4> MlabGuideClassUav : HS_TRANSLUCENCY_UAV_REGISTER(HS_TRANSLUCENCY_UAV_GUIDE_CLASSIFICATION);
RWTexture2D<uint2> MlabGuideMetadataUav : HS_TRANSLUCENCY_UAV_REGISTER(HS_TRANSLUCENCY_UAV_GUIDE_METADATA);
RWTexture2D<float2> MlabGuideTransportUav : HS_TRANSLUCENCY_UAV_REGISTER(HS_TRANSLUCENCY_UAV_GUIDE_TRANSPORT);
RWTexture2D<float4> MlabResolvedHdrUav : HS_TRANSLUCENCY_UAV_REGISTER(HS_TRANSLUCENCY_UAV_RESOLVED_HDR);
#else
RasterizerOrderedTexture2D<uint> MlabCountUav : HS_TRANSLUCENCY_UAV_REGISTER(HS_TRANSLUCENCY_UAV_MLAB_COUNT);
RasterizerOrderedTexture2DArray<uint2> MlabNodesUav : HS_TRANSLUCENCY_UAV_REGISTER(HS_TRANSLUCENCY_UAV_MLAB_NODES);
#endif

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

static const float3 HsWaterAbsorptionPerM=float3(14.0,24.0,48.0);
static const float3 HsWaterScatteringPerM=float3(3.0,2.5,2.0);
static const float HsWaterPhaseG=.3;

float3 HsWaterInScatter(float3 world,float3 transmitted,float path,float sun_visibility)
{
    const float3 extinction=HsWaterAbsorptionPerM+HsWaterScatteringPerM;
    const float view_down=max(-transmitted.y,1e-3);
    float3 toward_sun,sun;
    float3 result=0.0;
    if(HsPrimaryDirectional(toward_sun,sun) && toward_sun.y>0.0)
    {
        const float3 sun_travel=refract(-toward_sun,float3(0,1,0),1.0/1.333);
        const float entry=1.0-HsBsdfSchlickFresnel(HsBsdfCoatF0.xxx,toward_sun.y).x;
        const float g=HsWaterPhaseG,c=dot(sun_travel,-transmitted);
        const float phase=(1.0-g*g)/(4.0*HsBsdfPi*pow(1.0+g*g-2.0*g*c,1.5));
        const float3 k=extinction*(1.0+view_down/max(-sun_travel.y,1e-3));
        result=sun*(sun_visibility*entry*phase)*(1.0-exp(-k*path))/k;
    }
    const float3 k_sky=extinction*(1.0+2.0*view_down);
    result+=HsSceneProbeIrradiance(world,float3(0,1,0))*(.5*HsBsdfInvPi)*(1.0-exp(-k_sky*path))/k_sky;
    // Higher orders repeat the single-scattering albedo.
    return HsWaterScatteringPerM*result*extinction/HsWaterAbsorptionPerM;
}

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
    const float sun_visibility=ShadowVisibility(world,world_dx,world_dy);
    EnvironmentLightingComponents(solid<1.0,surface,world,HsLightAllMask,
        sun_visibility,base_fresnel_override,prepared,diffuse,specular,ambient_specular,ambient_diffuse);
    if(solid==0.0) return HsFogSurface(diffuse+specular+surface.emission,world,pixel);
    const float nv=prepared.no_v;
    const float fresnel=total_internal ? 1.0 :
        HsBsdfSchlickFresnel(prepared.solid_f0.xxx,nv).x;
    if(total_internal)
    {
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
        const float3 exit_world=world+transmitted*optical_path;
        float2 uv;
        float exit_depth;
        if(HsRefractedUv(source_uv,exit_world,into_water,uv,exit_depth))
        {
            const int2 sample_pixel=int2(uv*ScreenSize.xy);
            if(any(sample_pixel!=source_pixel))
            {
                const int3 sample_location=int3(sample_pixel,0);
                const float opaque_depth=SurfaceDepth.Load(sample_location);
                const float2 raster_uv=HsSurfaceRasterUv(sample_pixel);
                float3 hit=0.0;
                bool accepted=layer_transport && opaque_depth==0.0 && exit_depth>=0.0;
                if(opaque_depth>0.0)
                {
                    hit=HsReconstructSurfaceRelative(raster_uv,opaque_depth)+SurfaceViewOrigin.xyz;
                    if(into_water) accepted=hit.y<=world.y;
                    else accepted=opaque_depth<=exit_depth && dot(hit-exit_world,transmitted)>=0.0;
                }
                if(accepted)
                {
                    background_pixel=sample_pixel;
                    background_uv=raster_uv;
                    background_depth=opaque_depth;
                    background_view_depth=HsFogViewDepth(hit);
                    if(into_water)
                        optical_path=opaque_depth>0.0 ? min(full_path,max(0.0,world.y-hit.y)*path_per_m) : full_path;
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
    const float exit=solid*(1.0-fresnel)*coat_transmission;
    const float3 transmission_weight=saturate(surface.base_color)*HsBsdfSolidBeerLambert(surface,optical_path)*exit;
    float3 raw_surface=diffuse*(1.0-solid)+specular+surface.emission;
    if(into_water) raw_surface+=HsWaterInScatter(world,transmitted,optical_path,sun_visibility)*exit;
    if(!fog_enabled) return raw_surface+transmission_weight*background;
    const HsVolumetricTransport prefix=HsFogPrefix(world,pixel);
    if(layer_transport)
    {
        float3 through=layer_background-prefix.radiance;
        if(any(background_pixel!=source_pixel))
        {
            const HsVolumetricTransport sampled=HsSampleVolumetricTransport(background_uv,HsFogViewDepth(world));
            if(sampled.transmittance>=0.001)
                through=max(background-sampled.radiance,0.0)*(prefix.transmittance/sampled.transmittance);
        }
        return prefix.radiance+prefix.transmittance*raw_surface+
            transmission_weight*through;
    }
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
    const float coverage=smoothstep(0.0,0.5*TerrainSourceHeightScale.x,thickness);
    const float ripple_tiles_per_metre=1.65;
    const float2 uv=world_xz*ripple_tiles_per_metre;
    const float2 dx=gradients.worldDx.xz*ripple_tiles_per_metre, dy=gradients.worldDy.xz*ripple_tiles_per_metre;
    const float2 ripple=MeadowWaterNormal.SampleGrad(EnvironmentWrap,
        float3(uv + CameraTime.w * float2(-.037,.012),0), dx, dy)*2-1;
    const float2 cross_uv=float2(-uv.y,uv.x)*1.57 + CameraTime.w*float2(-.022,-.015);
    const float2 cross_wave=MeadowWaterNormal.SampleGrad(EnvironmentWrap,float3(cross_uv,0),
        float2(-dx.y,dx.x)*1.57,float2(-dy.y,dy.x)*1.57)*2-1;
    const float ripple_strength=coverage*lerp(.14,1.0,smoothstep(.032,.130,thickness));
    const float2 slope=(ripple*.55 + float2(cross_wave.y,-cross_wave.x)*.30)*ripple_strength+HsRippleTilt(world_xz)*(.60*coverage);
    const float3 normal=normalize(float3(slope.x,1,slope.y));
    const float roughness=lerp(.24,.11,coverage);
    HsSurfaceClosure water=HsMaterialMakeSurfaceClosure(1.0.xxx,normal,roughness,0,1,coverage);
    water.solid_transmission_weight=1; water.ior=1.333;
    water.absorption_per_m=HsWaterAbsorptionPerM+HsWaterScatteringPerM;
    water.thickness_m=max(0.0,thickness);
    water.normal_is_world=true;return water;
}

// Jelly interior seen along the refracted ray through a unit body: a dense core and trapped bubbles.
void HsSlimeInterior(inout HsSurfaceClosure surface, float3 world, uint seed)
{
    const float3 view=normalize(CameraTime.xyz-world);
    const float3 normal=normalize(surface.normal);
    const float facing=saturate(dot(normal,view));
    const float3 ray=refract(-view,normal,1.0/surface.ior);
    const float3 to_core=float3(0.0,-0.22,0.0)-normal;
    const float core=1.0-smoothstep(0.18,0.62,length(to_core-ray*dot(to_core,ray)));
    float bubbles=0.0;
    [unroll] for(uint layer=0u;layer<2u;++layer)
    {
        const float3 q=(normal+ray*(0.35+0.45*layer))*(3.1+1.3*layer)+float(seed&63u);
        const float3 cell=floor(q);
        const float4 h=frac(sin(dot(cell,float3(127.1,311.7,74.7))+layer*19.0)*float4(43758.5453,22578.1459,19642.3490,36412.9321));
        const float radius=lerp(0.08,0.26,h.w*h.w);
        const float d=length(q-cell-lerp(0.28,0.72,h.xyz))/radius;
        bubbles+=(1.0-smoothstep(0.82,1.0,d))*lerp(0.30,1.0,smoothstep(0.45,0.90,d))*step(0.45,h.x);
    }
    const float rim=1.0-facing;
    surface.base_color*=lerp(1.0,float3(0.22,0.34,0.46),core*facing);
    surface.base_color=saturate(surface.base_color*(1.0+1.1*rim*rim));
    surface.base_color=lerp(surface.base_color,saturate(surface.base_color*1.8+0.22),0.85*saturate(bubbles)*smoothstep(0.15,0.5,facing));
}

bool HsTranslucencyTryTransportSurface(SceneOutput input, bool front, HsSceneGradients gradients, out HsSurfaceClosure surface)
{
    HS_TRANSLUCENCY_DIAGNOSTICS_COUNT(18u);
    if(input.MaterialBindings.y == HS_MATERIAL_PROGRAM_WATER)
    {
        HS_TRANSLUCENCY_DIAGNOSTICS_COUNT(14u);
        surface=HsWaterSurfaceClosure(input.Uv.x,input.WorldPosition.xz,gradients);
        return true;
    }
    const uint ordinal=input.MaterialBindings.y;
    if(!HsCharacterTranslucentOrdinalValid(ordinal))
    {
        HS_TRANSLUCENCY_DIAGNOSTICS_COUNT(11u);
        surface=(HsSurfaceClosure)0;
        return false;
    }
    const HsMaterialContext ctx=HsCharacterMaterialContext(input,front,gradients,ordinal,
        HsCharacterSurfaceContextDemand(ordinal) | HsContextShadingNormal | HsContextTangent);
    HS_TRANSLUCENCY_DIAGNOSTICS_COUNT(13u);
    surface=HsCharacterClosureToWorld(HsCharacterEvaluateSurface(ctx,ordinal),ctx);
    if(surface.opacity<0.001)
    {
#ifdef HS_CAPTURE_TRANSLUCENCY_DIAGNOSTICS
        HsTranslucencyDiagnosticsAdd(12u);
#endif
        return false;
    }
    if(input.Mesh>=HS_MESH_MONSTER_MELEE && input.Mesh<=HS_MESH_MONSTER_SUICIDE) HsSlimeInterior(surface,input.WorldPosition,input.InstanceKey.x);
    return true;
}

HsSurfaceClosure HsTranslucencyTransportSurface(SceneOutput input, bool front, HsSceneGradients gradients)
{
    HsSurfaceClosure surface;
    if(!HsTranslucencyTryTransportSurface(input,front,gradients,surface)) discard;
    return surface;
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
    output.Accumulation = float4(color * alpha * HsOitWeight(alpha, saturate(length(input.WorldPosition - CameraTime.xyz) / 180.0)),
        alpha * HsOitWeight(alpha, saturate(length(input.WorldPosition - CameraTime.xyz) / 180.0)));
    output.Revealage = alpha.xxxx;
    return output;
}

struct LayeredTranslucencyFrontGuideOutput
{
    float2 Motion;
    float2 History;
    float4 Classification;
    float2 Transport;
};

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

float HsComponentOpticalPath(SceneOutput input,uint page_slot,float3 transmitted)
{
    if(input.OpticalComponentId==0u) return -1.0;
    const uint2 header=MeshMaterialBindings[1u+page_slot];
    float3 axes=HsOpticalAxes(header.x,input.OpticalComponentId-1u);
    if(header.y!=0u)
    {
        const uint4 clip=MonsterClipMeta[input.Mesh-HS_MESH_MONSTER_MELEE][min(input.AnimationClip,4u)];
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
    const float3 scaled_ray=r/axes;
    return 2.0*abs(dot(n,r))/max(length(axes*n)*dot(scaled_ray,scaled_ray),1e-8);
}

struct TranslucencyWaterOutput
{
    float4 Color : SV_Target0;
    float Depth : SV_Target1;
    float2 Motion : SV_Target2;
    float2 History : SV_Target3;
    float4 Classification : SV_Target4;
    uint2 Metadata : SV_Target5;
    float2 Transport : SV_Target6;
};

[earlydepthstencil]
TranslucencyWaterOutput TranslucencyWaterPS(SceneOutput input HS_TRANSLUCENCY_DIAGNOSTICS_COVERAGE)
{
    const HsSceneGradients gradients=RasterSceneGradients(input);
    HS_TRANSLUCENCY_DIAGNOSTICS_ENTRY(input.Position.xy);
    if(input.InstanceKey.x==0u || input.MaterialBindings.y!=HS_MATERIAL_PROGRAM_WATER)
    {
        HS_TRANSLUCENCY_DIAGNOSTICS_COUNT(4u);
        discard;
    }
    const HsSurfaceClosure surface=HsWaterSurfaceClosure(input.Uv.x,input.WorldPosition.xz,gradients);
    HS_TRANSLUCENCY_DIAGNOSTICS_ACCEPT(input.Position.xy);
    const float3 view=normalize(CameraTime.xyz-input.WorldPosition);
    float3 normal=normalize(surface.normal);
    if(dot(normal,view)<0.0) normal=-normal;
    const float3 transmitted=refract(-view,normal,1.0/surface.ior);
    const int3 pixel=int3(int2(input.Position.xy),0);
    const float3 background=LayeredTranslucencyBackground.Load(pixel).rgb;
    const float3 color=HsTranslucencyLighting(surface,input.WorldPosition,input.Position.xy,
        view,normal,transmitted,-1.0,true,true,background,gradients.worldDx,gradients.worldDy);
    const LayeredTranslucencyFrontGuideOutput guides=HsTranslucencySurfaceGuides(input,surface,false);
    TranslucencyWaterOutput output;
    output.Color=float4(lerp(background,color,saturate(surface.opacity)),1.0);
    output.Depth=input.Position.z;
    output.Motion=guides.Motion;
    output.History=guides.History;
    output.Classification=guides.Classification;
    output.Metadata=input.InstanceKey;
    output.Transport=guides.Transport;
    return output;
}


// Node: x = geometry record low 4 bits << 28 | instance * triangles + draw primitive;
// y = rebased depth bits << 8 | geometry record high 8 bits. Larger y is nearer under reversed Z.
// The count keeps stored layers in its low nibble and the saturated number of dropped
// farther layers in its high nibble.
static const uint HsMlabLocalBits=28u;
static const uint HsMlabLocalMask=(1u<<HsMlabLocalBits)-1u;
// Device depths below 2^-16 tie; above it the key keeps 20 mantissa bits.
static const uint HsMlabDepthFloor=0x37800000u;
static const uint HsMlabDepthMax=0xffffffu;
static const uint HsMlabStoredMask=15u;
static const uint HsMlabDroppedShift=4u;
static const uint HsMlabDroppedMax=15u;

#ifdef HS_TRANSLUCENCY_COMPUTE
static const float HsMlabOpaqueThroughput=1.0/1024.0;

bool HsMlabReconstructLayer(uint2 node,int2 pixel,out SceneOutput input,out HsSceneGradients gradients,out uint page_slot)
{
    input=(SceneOutput)0;
    gradients=(HsSceneGradients)0;
    const GeometryDrawRecord geometry=LoadGeometryDrawRecord(((node.y&255u)<<4u)|(node.x>>HsMlabLocalBits));
    page_slot=geometry.PageSlot;
    const uint triangles=geometry.IndexCount/3u;
    const uint local=node.x&HsMlabLocalMask;
    HsSceneVertexContext context=HsSceneRefVertexContext(geometry.VisibleBase+local/triangles);
    context.geometry=geometry;
    context.geometryValid=true;
    const uint descriptors=1u+geometry.PageSlot*4u;
    const uint3 indices=GeometryBuffers[NonUniformResourceIndex(descriptors+1u)].Load3(
        HsCanonicalPrimitive(geometry,local%triangles)*12u);
    const SceneOutput c0=EvaluateSceneVertex(LoadGeometryVertex(descriptors,indices.x),context,indices.x);
    const SceneOutput c1=EvaluateSceneVertex(LoadGeometryVertex(descriptors,indices.y),context,indices.y);
    const SceneOutput c2=EvaluateSceneVertex(LoadGeometryVertex(descriptors,indices.z),context,indices.z);
    const float2 extent=ScreenSize.xy;
    const float2 ndc=float2((pixel.x+0.5)*(2.0/extent.x)-1.0,1.0-(pixel.y+0.5)*(2.0/extent.y));
    const HsTriangleSample sample=HsSampleTriangle(c0.Position,c1.Position,c2.Position,ndc,extent);
    if(!sample.valid) return false;
    const float3 b=sample.barycentric;
    input=c0;
    input.Position=float4(float2(pixel)+0.5,
        dot(b,float3(c0.Position.z,c1.Position.z,c2.Position.z))/sample.clipW,rcp(sample.clipW));
    input.WorldNormal=HsInterpolate3(c0.WorldNormal,c1.WorldNormal,c2.WorldNormal,b);
    input.WorldPosition=HsInterpolate3(c0.WorldPosition,c1.WorldPosition,c2.WorldPosition,b);
    input.Color=c0.Color*b.x+c1.Color*b.y+c2.Color*b.z;
    input.Uv=HsInterpolate2(c0.Uv,c1.Uv,c2.Uv,b);
    input.WorldTangent=c0.WorldTangent*b.x+c1.WorldTangent*b.y+c2.WorldTangent*b.z;
    input.EnvironmentStableWorld=HsInterpolate3(c0.EnvironmentStableWorld,c1.EnvironmentStableWorld,c2.EnvironmentStableWorld,b);
    input.PreviousUnjitteredClipPosition=c0.PreviousUnjitteredClipPosition*b.x+
        c1.PreviousUnjitteredClipPosition*b.y+c2.PreviousUnjitteredClipPosition*b.z;
    gradients.uvDx=HsGradient2(c0.Uv,c1.Uv,c2.Uv,sample.dx);
    gradients.uvDy=HsGradient2(c0.Uv,c1.Uv,c2.Uv,sample.dy);
    gradients.worldDx=HsGradient3(c0.WorldPosition,c1.WorldPosition,c2.WorldPosition,sample.dx);
    gradients.worldDy=HsGradient3(c0.WorldPosition,c1.WorldPosition,c2.WorldPosition,sample.dy);
    gradients.stableDx=HsGradient3(c0.EnvironmentStableWorld,c1.EnvironmentStableWorld,c2.EnvironmentStableWorld,sample.dx);
    gradients.stableDy=HsGradient3(c0.EnvironmentStableWorld,c1.EnvironmentStableWorld,c2.EnvironmentStableWorld,sample.dy);
    return true;
}

// E is premultiplied emitted radiance and T the per-channel transmittance of one layer.
// refracted is the share of T that leaves through the refracted path; delta is that path's
// background offset in pixels, zero when the refracted exit is occluded or off screen.
void HsMlabShadeLayer(SceneOutput input,HsSceneGradients gradients,HsSurfaceClosure surface,uint page_slot,
    out float3 E,out float3 T,out float refracted,out float2 delta)
{
    refracted=0.0;
    delta=0.0;
    const float3 view=normalize(CameraTime.xyz-input.WorldPosition);
    float3 normal=normalize(surface.normal);
    if(dot(normal,view)<0.0) normal=-normal;
    const float3 transmitted=refract(-view,normal,1.0/surface.ior);
    surface.normal=normal;
    const float solid=saturate(surface.solid_transmission_weight);
    const bool total_internal=solid>0.0 && dot(transmitted,transmitted)==0.0;
    const HsBsdfDirectView prepared=HsBsdfPrepareDirectView(surface,view,normal);
    float3 diffuse,specular,ambient_specular,ambient_diffuse;
    EnvironmentLightingComponents(solid<1.0,surface,input.WorldPosition,HsLightAllMask,
        ShadowVisibility(input.WorldPosition,gradients.worldDx,gradients.worldDy),
        total_internal ? 1.0 : -1.0,prepared,diffuse,specular,ambient_specular,ambient_diffuse);
    const float alpha=saturate(surface.opacity);
    T=(1.0-alpha).xxx;
    if(solid==0.0)
    {
        E=alpha*HsFogSurface(diffuse+specular+surface.emission,input.WorldPosition,input.Position.xy);
        return;
    }
    if(total_internal)
    {
        E=alpha*HsFogSurface(diffuse*(1.0-solid)+specular+surface.emission,input.WorldPosition,input.Position.xy);
        return;
    }
    const float component_path=HsComponentOpticalPath(input,page_slot,transmitted);
    const float optical_path=component_path>=0.0 ? component_path :
        surface.thickness_m*rcp(max(abs(dot(transmitted,normal)),1e-4));
    const float fresnel=HsBsdfSchlickFresnel(prepared.solid_f0.xxx,prepared.no_v).x;
    const float coat=saturate(surface.coat_weight);
    const float exit=solid*(1.0-fresnel)*prepared.coat_entry*
        (1.0-coat*HsBsdfCoatFresnel(abs(dot(transmitted,normal))));
    const float3 tw=saturate(surface.base_color)*HsBsdfSolidBeerLambert(surface,optical_path)*exit;
    const float3 raw_surface=diffuse*(1.0-solid)+specular+surface.emission;
    if(HsFogEnabled())
    {
        const HsVolumetricTransport prefix=HsFogPrefix(input.WorldPosition,input.Position.xy);
        E=alpha*(prefix.radiance*max(1.0-tw,0.0)+prefix.transmittance*raw_surface);
    }
    else E=alpha*raw_surface;
    T=saturate((1.0-alpha)+alpha*tw);
    const float3 luma=float3(0.2126,0.7152,0.0722);
    refracted=saturate(dot(alpha*tw,luma)/max(dot(T,luma),1e-4));
    if(MaterialQualityOptions.w<=0.0) return;
    const int2 source_pixel=int2(input.Position.xy);
    const float3 exit_world=input.WorldPosition+transmitted*optical_path;
    float2 uv;
    float exit_depth;
    if(!HsRefractedUv(HsSurfaceRasterUv(source_pixel),exit_world,false,uv,exit_depth)) return;
    const int2 sample_pixel=int2(uv*ScreenSize.xy);
    if(all(sample_pixel==source_pixel)) return;
    const float opaque_depth=SurfaceDepth.Load(int3(sample_pixel,0));
    bool accepted=opaque_depth==0.0 && exit_depth>=0.0;
    if(opaque_depth>0.0)
    {
        const float3 hit=HsReconstructSurfaceRelative(HsSurfaceRasterUv(sample_pixel),opaque_depth)+SurfaceViewOrigin.xyz;
        accepted=opaque_depth<=exit_depth && dot(hit-exit_world,transmitted)>=0.0;
    }
    if(accepted) delta=float2(sample_pixel-source_pixel);
}

[numthreads(8,8,1)]
void TranslucencyMlabResolveCS(uint3 dispatch : SV_DispatchThreadID)
{
    if(any(dispatch.xy>=uint2(ScreenSize.xy))) return;
    const int2 pixel=int2(dispatch.xy);
    const uint stored=MlabCountUav[pixel];
    const float3 background=LayeredTranslucencyBackground.Load(int3(pixel,0)).rgb;
    if(stored==0u)
    {
        MlabResolvedHdrUav[pixel]=float4(background,1.0);
        return;
    }
    MlabCountUav[pixel]=0u;
    const uint count=stored&HsMlabStoredMask;
    const uint dropped=stored>>HsMlabDroppedShift;
    float3 radiance=0.0;
    float3 throughput=1.0;
    float3 farthest_E=0.0;
    float3 farthest_T=1.0;
    // Each layer refracts its share independently; offsets add along a fully refracted path.
    float2 refraction_offset=0.0;
    float unrefracted=1.0;
    bool nearest=true;
    bool opaque=false;
    [loop] for(uint layer=0u;layer<count;++layer)
    {
        SceneOutput input;
        HsSceneGradients gradients;
        uint page_slot;
        if(!HsMlabReconstructLayer(MlabNodesSrv.Load(int4(pixel,layer,0)),pixel,input,gradients,page_slot)) continue;
        HsSurfaceClosure surface;
        if(!HsTranslucencyTryTransportSurface(input,true,gradients,surface)) continue;
        if(nearest && input.Position.z>MlabGuideDepthUav[pixel])
        {
            const LayeredTranslucencyFrontGuideOutput guides=HsTranslucencySurfaceGuides(input,surface,false);
            MlabGuideDepthUav[pixel]=input.Position.z;
            MlabGuideMotionUav[pixel]=guides.Motion;
            MlabGuideHistoryUav[pixel]=dropped!=0u ? float2(guides.History.x,0.0) : guides.History;
            MlabGuideClassUav[pixel]=guides.Classification;
            MlabGuideMetadataUav[pixel]=input.InstanceKey;
            MlabGuideTransportUav[pixel]=guides.Transport;
        }
        float3 E,T;
        float refracted;
        float2 delta;
        HsMlabShadeLayer(input,gradients,surface,page_slot,E,T,refracted,delta);
        nearest=false;
        refraction_offset+=refracted*delta;
        unrefracted*=1.0-refracted;
        radiance+=throughput*E;
        throughput*=T;
        farthest_E=E;
        farthest_T=T;
        opaque=max(throughput.r,max(throughput.g,throughput.b))<HsMlabOpaqueThroughput;
        if(opaque) break;
    }
    // Dropped layers lie behind every stored one; the farthest stored layer stands in for each.
    if(!opaque) [loop] for(uint tail=0u;tail<dropped;++tail)
    {
        radiance+=throughput*farthest_E;
        throughput*=farthest_T;
    }
    // lerp(bg[p], bg[p + offset / blend], blend) keeps the expected offset of all layers.
    const float refraction_blend=1.0-unrefracted;
    float3 behind=background;
    if(refraction_blend>0.0)
    {
        const int2 refraction_delta=int2(round(refraction_offset/refraction_blend));
        if(any(refraction_delta!=0))
            behind=lerp(background,LayeredTranslucencyBackground.Load(
                int3(clamp(pixel+refraction_delta,int2(0,0),int2(ScreenSize.xy)-1),0)).rgb,refraction_blend);
    }
    MlabResolvedHdrUav[pixel]=float4(radiance+throughput*behind,1.0);
}
#else
struct MlabRasterVertex
{
    float4 Position : SV_Position;
    nointerpolation uint InstanceBase : TEXCOORD0;
    nointerpolation uint Ordinal : TEXCOORD1;
};

MlabRasterVertex TranslucencyMlabRasterVS(SceneInput input,uint instance_id : SV_InstanceID,uint vertex_id : SV_VertexID)
{
    const SceneOutput scene=SceneCurrentVS(input,instance_id,vertex_id);
    MlabRasterVertex output;
    output.Position=scene.Position;
    output.InstanceBase=instance_id*(LoadGeometryDrawRecord(PassValue>>2u).IndexCount/3u);
    output.Ordinal=scene.MaterialBindings.y;
    return output;
}

[earlydepthstencil]
void TranslucencyMlabRasterPS(MlabRasterVertex input,uint primitive : SV_PrimitiveID HS_TRANSLUCENCY_DIAGNOSTICS_COVERAGE)
{
    HS_TRANSLUCENCY_DIAGNOSTICS_ENTRY(input.Position.xy);
    if(!HsCharacterTranslucentOrdinalValid(input.Ordinal))
    {
        HS_TRANSLUCENCY_DIAGNOSTICS_COUNT(11u);
        return;
    }
    HS_TRANSLUCENCY_DIAGNOSTICS_ACCEPT(input.Position.xy);
    const uint2 pixel=uint2(input.Position.xy);
    const uint record=PassValue>>2u;
    const uint depth=min((max(asuint(input.Position.z),HsMlabDepthFloor)-HsMlabDepthFloor)>>3u,HsMlabDepthMax);
    uint2 carry=uint2(((record&15u)<<HsMlabLocalBits)|(input.InstanceBase+primitive),(depth<<8u)|(record>>4u));
    const uint stored=MlabCountUav[pixel];
    const uint count=stored&HsMlabStoredMask;
    [loop] for(uint layer=0u;layer<count;++layer)
    {
        const uint2 current=MlabNodesUav[uint3(pixel,layer)];
        if(carry.y>current.y)
        {
            MlabNodesUav[uint3(pixel,layer)]=carry;
            carry=current;
        }
    }
    if(count<LayeredTranslucencyInfo.y)
    {
        MlabNodesUav[uint3(pixel,count)]=carry;
        MlabCountUav[pixel]=stored+1u;
    }
    else if((stored>>HsMlabDroppedShift)<HsMlabDroppedMax) MlabCountUav[pixel]=stored+(1u<<HsMlabDroppedShift);
}
#endif
