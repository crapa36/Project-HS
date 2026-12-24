cbuffer ScreenOverlayConstants : register(b0, space34)
{
    float4 OverlayRenderSize;
    float4 OverlayOutputSize;
    uint4 OverlayInfo;
};
struct ScreenCommand
{
    float4 color;
    float4 appearance;
    float4 coverage;
    uint4 identity;
};
StructuredBuffer<ScreenCommand> OverlayCommands : register(t0, space34);
Texture2D<float4> OverlayGradient : register(t1, space34);
RWTexture2D<unorm float> OverlayReactiveOutput : register(u0, space34);
SamplerState OverlayLinearClamp : register(s0, space34);

float OverlayNoise(float2 p)
{
    const float2 cell=floor(p),f=p-cell,s=f*f*(3.0-2.0*f);
    const float4 h=frac(sin(float4(dot(cell,float2(127.1,311.7)),dot(cell+float2(1,0),float2(127.1,311.7)),
        dot(cell+float2(0,1),float2(127.1,311.7)),dot(cell+1.0,float2(127.1,311.7))))*43758.5453);
    return lerp(lerp(h.x,h.y,s.x),lerp(h.z,h.w,s.x),s.y);
}
float4 EvaluateOverlay(ScreenCommand command,float2 uv)
{
    const float2 p=uv*2.0-1.0;
    // Torn inward like soaked cloth instead of a clean oval.
    const float torn=OverlayNoise(p*3.1+7.0)*0.6+OverlayNoise(p*8.3)*0.28+OverlayNoise(p*21.0)*0.12;
    const float reach=length(p*float2(0.92,1.0))-command.coverage.x+(torn-0.5)*0.3;
    const float edge=pow(saturate(reach/(1.35-command.coverage.x)),command.coverage.y);
    float shape=edge*(0.55+0.45*torn);
    if(command.identity.x==1u)
    {
        const float d=length(command.coverage.zw);
        shape*=d>0.0&&length(p)>0.0?pow(saturate(dot(normalize(p),command.coverage.zw/d)),3.0)*2.0:0.0;
    }
    const float4 gradient=OverlayGradient.SampleLevel(OverlayLinearClamp,
        float2(saturate(command.appearance.z),(command.identity.y+0.5)/OverlayInfo.z),0);
    const float alpha=saturate(shape*command.appearance.x*command.appearance.w*gradient.a*asfloat(OverlayInfo.y));
    return float4(command.color.rgb*gradient.rgb*command.appearance.y*alpha,alpha);
}
[numthreads(8,8,1)]
void ScreenOverlayMaskCS(uint3 dispatch:SV_DispatchThreadID)
{
    if(any(dispatch.xy>=uint2(OverlayRenderSize.xy)))return;
    const float2 uv=(dispatch.xy+0.5)*OverlayRenderSize.zw;
    float transmittance=1.0;
    for(uint i=0;i<OverlayInfo.x;++i)transmittance*=1.0-EvaluateOverlay(OverlayCommands[i],uv).a;
    OverlayReactiveOutput[dispatch.xy]=saturate(1.0-transmittance);
}
struct ScreenVertex { float4 position:SV_Position; float2 uv:TEXCOORD0; nointerpolation uint command:TEXCOORD1; };
ScreenVertex ScreenOverlayVS(uint vertex:SV_VertexID,uint instance:SV_InstanceID)
{
    ScreenVertex result;
    result.uv=float2((vertex<<1)&2,vertex&2);
    result.position=float4(result.uv*float2(2,-2)+float2(-1,1),0,1);
    result.command=instance;
    return result;
}
float4 ScreenOverlayPS(ScreenVertex input):SV_Target0
{ return EvaluateOverlay(OverlayCommands[input.command],input.uv); }
