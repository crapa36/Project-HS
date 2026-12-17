#define HS_TERRAIN_PAGE_BAKE

struct HsTextureGradState { float clamp_mip; bool feedback_enabled; };
HsTextureGradState HsTexturePrepareGrad(uint binding) { return (HsTextureGradState)0; }
float4 HsTextureSampleGradPrepared(Texture2DArray<float4> tex,uint slot,SamplerState samp,
    float3 uv,float2 dx,float2 dy,HsTextureGradState state) { return tex.SampleGrad(samp,uv,dx,dy); }
#include "material_terrain.hlsli"
#include "display_transform.hlsli"
#include "terrain_bake_abi.hlsli"

Texture2DArray<float4> Sources[6] : register(t0);
Texture2DArray<float4> Previous : register(t6);
StructuredBuffer<uint> MeadowControls : register(t7);
SamplerState Wrap : register(s0);
SamplerState Clamp : register(s1);
RWTexture2DArray<float4> Target : register(u0);
cbuffer Page : register(b0) {
#define S(name) HsTerrainSection name;
#define F2(name) float2 name;
#define U1(name) uint name;
    HS_TERRAIN_BAKE_CONSTANT_FIELDS(S, F2, U1)
#undef S
#undef F2
#undef U1
};

[numthreads(8,8,1)]
void BakeCS(uint3 id : SV_DispatchThreadID)
{
    if(any(id.xy>=Edge)) return;
    // Continue this receiver's material outside its geometric boundary, as
    // helper lanes do. Do not mix a neighbouring draw's mesh or seed.
    const float apron=float(Edge)/16.0;
    const float interior=float(Edge)-2*apron;
    float2 local=((id.xy+.5-apron)/interior-.5)*Section.span;
    float2 c=Section.rotation;
    float2 xAxis=float2(c.x,-c.y), zAxis=c.yx;
    float2 world=Section.center+local.x*xAxis+local.y*zAxis;
    const float2 parentDelta=world-ParentCenter;
    const bool hasMeadowSpace=Section.mesh==HS_MESH_MEADOW_SURFACE && all(ParentSpan!=0);
    const float2 meadowLocal=hasMeadowSpace
        ? float2(dot(parentDelta,xAxis),dot(parentDelta,zAxis))*(2*MeadowLandscapeHalfExtent)/ParentSpan : world;
    const float meadowWorldScale=hasMeadowSpace ? ParentSpan.x/(2*MeadowLandscapeHalfExtent) : 1.0;
    float2 dx=xAxis*Section.span.x/interior, dy=zAxis*Section.span.y/interior;
    float2 controls=float2(0,.5);
    if(Section.mesh==HS_MESH_MEADOW_SURFACE && all(abs(meadowLocal)<12)) {
        uint packed=MeadowControls[id.y*Edge+id.x];
        controls=float2(f16tof32(packed&65535u),f16tof32(packed>>16));
    }
    HsMaterialTerrainResult m=EnvTerrain(Sources[0],Sources[1],Sources[2],Sources[3],Sources[4],Sources[5],
        Wrap,Clamp,float3(world.x,0,world.y),float3(dx.x,0,dx.y),float3(dy.x,0,dy.y),
        Section.mesh,Section.seed,float2(0,0),0,0,1,2,3,4,5,controls,meadowLocal,meadowWorldScale);
    Target[uint3(id.xy,0)]=float4(HsSrgbEncode(m.base_color),m.roughness);
    Target[uint3(id.xy,1)]=float4(m.normal.xy*.5+.5,m.ao,saturate(m.residual_depth/TerrainPageDepthRange));
    Target[uint3(id.xy,2)]=m.layer_weights;
}
[numthreads(8,8,1)]
void MipCS(uint3 id : SV_DispatchThreadID)
{
    if(any(id.xy>=Edge)) return;
    float4 value=0;
    float3 normal=0;
    const uint plane=id.z;
    [unroll] for(uint y=0;y<2;++y) [unroll] for(uint x=0;x<2;++x) {
        const uint2 texel=id.xy*2+uint2(x,y);
        float4 s=Previous.Load(int4(texel,plane,0));
        if(plane==0) {
            s.rgb=HsSrgbDecode(s.rgb);
            const float2 n=Previous.Load(int4(texel,1,0)).rg*2-1;
            normal+=float3(n,sqrt(saturate(1-dot(n,n))));
        }
        else if(plane==1) {
            const float2 n=s.rg*2-1;
            normal+=float3(n,sqrt(saturate(1-dot(n,n))));
        }
        value+=s*.25;
    }
    if(plane==0) {
        const float n_len=clamp(length(normal*.25),0.01,1.0);
        const float variance=(1.0-n_len)/n_len;
        value.a=sqrt(saturate(value.a*value.a+variance*0.45));
        value.rgb=HsSrgbEncode(value.rgb);
    }
    else if(plane==1) value.rg=normalize(normal).xy*.5+.5;
    Target[id]=value;
}
