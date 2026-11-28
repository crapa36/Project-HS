#ifndef HS_LOCAL_PROBE_GRID_HLSLI
#define HS_LOCAL_PROBE_GRID_HLSLI

struct HsLocalProbeRecord
{
    float4 position_weight;
    float4 influence_min_fade;
    float4 influence_max_bias;
    float4 projection_min_visibility_fade;
    float4 projection_max_capture_distance;
    float4 parameters; // GGX maximum mip, cube index, enabled, active probe count.
    float4 reserved0,reserved1;
};
StructuredBuffer<float4> HsLocalProbeData : register(t2, space23);
StructuredBuffer<HsLocalProbeRecord> HsLocalProbeRecords : register(t4, space23);

float HsLocalProbeIsotropicBasis()
{
    return 0.0897935610625833; // Y00 / pi for cosine-convolved SH.
}
struct HsProbeGridCell
{
    uint3 dims,cell;
    uint metadata;
    float3 fraction,origin,spacing,world_position;
    float border_fade;
    bool inside;
};
HsProbeGridCell HsLocateProbeCell(float3 world)
{
    HsProbeGridCell c=(HsProbeGridCell)0;
    const HsLocalProbeRecord header=HsLocalProbeRecords[0];
    const uint packed=(uint)header.reserved0.w;
    if(!packed) return c;
    c.dims=(packed>>uint3(0,8,16))&255u;
    c.origin=header.reserved0.xyz;
    c.spacing=header.reserved1.xyz;
    c.world_position=world;
    const float3 q=(world-c.origin)/c.spacing;
    // Extend the lowest layer down to the ground below the capture near plane.
    c.inside=all(q>=float3(0,-.5,0)) && all(q<=float3(c.dims-1u));
    c.border_fade=c.inside
        ? saturate(min(min(q.x,q.z),min(float(c.dims.x-1u)-q.x,float(c.dims.z-1u)-q.z))*1.5)*
          saturate((float(c.dims.y-1u)-q.y)*2.0)
        : 0.0;
    const float3 position=clamp(q,0.0,float3(c.dims-1u));
    c.cell=min(uint3(position),c.dims-2u);
    c.fraction=position-float3(c.cell);
    const uint index=c.cell.x+(c.dims.x-1u)*(c.cell.y+(c.dims.y-1u)*c.cell.z);
    c.metadata=7u*c.dims.x*c.dims.y*c.dims.z+index*5u;
    return c;
}
void HsAccumulateProbeShBlock(inout float3 value,float4 row,uint block,float basis[9],float odd_sign)
{
    switch(block)
    {
    case 0: value+=row.xyz*basis[0]; value.x+=row.w*(basis[1]*odd_sign); break;
    case 1: value.yz+=row.xy*(basis[1]*odd_sign); value.xy+=row.zw*(basis[2]*odd_sign); break;
    case 2: value.z+=row.x*(basis[2]*odd_sign); value+=row.yzw*(basis[3]*odd_sign); break;
    case 3: value+=row.xyz*basis[4]; value.x+=row.w*basis[5]; break;
    case 4: value.yz+=row.xy*basis[5]; value.xy+=row.zw*basis[6]; break;
    case 5: value.z+=row.x*basis[6]; value+=row.yzw*basis[7]; break;
    case 6: value+=row.xyz*basis[8]; break;
    }
}
uint HsLocalProbeSubcellMask(uint3 dims,uint3 cell,uint3 sub)
{
    const uint cell_index=cell.x+(dims.x-1u)*(cell.y+(dims.y-1u)*cell.z);
    const uint metadata=7u*dims.x*dims.y*dims.z+cell_index*5u;
    const uint index=sub.x+4u*sub.y+16u*sub.z;
    const uint4 packed=asuint(HsLocalProbeData[metadata+index/16u]);
    return (packed[(index%16u)/4u]>>(8u*(index%4u)))&255u;
}
void HsLocalProbeGridIrradianceComponents(HsProbeGridCell c,float basis[9],float3 normal,
    bool need_back,out float3 front,out float3 back)
{
    // Trilinearly filter per-corner subcell reachability across the 4x4x4 subcells
    // so blocked grid pockets blend smoothly instead of snapping on 3 m subcell edges.
    const uint3 max_sub=(c.dims-1u)*4u-1u;
    const float3 g_coord=clamp((float3(c.cell)+c.fraction)*4.0-0.5,0.0,float3(max_sub));
    const uint3 g0=uint3(floor(g_coord));
    const uint3 g1=min(g0+1u,max_sub);
    const float3 gf=frac(g_coord);

    float corner_vis[8];
    float corner_norm[8];
    [unroll] for(uint i=0;i<8;++i)
    {
        corner_vis[i]=0.0;
        corner_norm[i]=0.0;
    }

    [unroll] for(uint s=0;s<8;++s)
    {
        const uint3 s_bit=(s>>uint3(0,1,2))&1u;
        const uint3 q=uint3(s_bit.x?g1.x:g0.x,s_bit.y?g1.y:g0.y,s_bit.z?g1.z:g0.z);
        const float3 sw=lerp(1.0-gf,gf,float3(s_bit));
        const float s_weight=sw.x*sw.y*sw.z;
        if(s_weight<=0.0) continue;

        const uint q_mask=HsLocalProbeSubcellMask(c.dims,q>>2u,q&3u);
        const int3 q_cell=int3(q>>2u);
        [unroll] for(uint corner=0;corner<8;++corner)
        {
            const int3 bit=int3((corner>>uint3(0,1,2))&1u);
            const int3 rel=int3(c.cell)-q_cell+bit;
            if(all(rel>=0)&&all(rel<=1))
            {
                const uint q_corner=uint(rel.x)+(uint(rel.y)<<1u)+(uint(rel.z)<<2u);
                corner_norm[corner]+=s_weight;
                if(q_mask&(1u<<q_corner)) corner_vis[corner]+=s_weight;
            }
        }
    }

    const bool has_normal=dot(normal,normal)>0.5;
    float3 front_unmasked=0,back_unmasked=0;
    front=0; back=0;
    float total=0;
    [unroll] for(uint corner=0;corner<8;++corner)
    {
        const uint3 bit=(corner>>uint3(0,1,2))&1u;
        const float3 w=lerp(1-c.fraction,c.fraction,float3(bit));
        const float trilinear_weight=w.x*w.y*w.z;
        if(trilinear_weight==0) continue;

        const float vis=corner_norm[corner]>0.0?(corner_vis[corner]/corner_norm[corner]):1.0;
        const uint3 node=c.cell+bit;
        const float3 to_corner=(c.origin+float3(node)*c.spacing)-c.world_position;
        const float dist2=dot(to_corner,to_corner);
        const float dir_dot = (has_normal && dist2>1e-6) ? saturate(dot(to_corner*rsqrt(dist2),normal)*0.5+0.5) : 1.0;
        const float normal_weight=(has_normal && dist2>1e-6) ? (dir_dot*dir_dot+0.05) : 1.0;
        const float weight=trilinear_weight*vis*normal_weight;
        const uint first=7u*(node.x+c.dims.x*(node.y+c.dims.y*node.z));
        float3 front_value=0,back_value=0;
        [unroll] for(uint block=0;block<7;++block)
        {
            const float4 row=HsLocalProbeData[first+block];
            HsAccumulateProbeShBlock(front_value,row,block,basis,1.0);
            if(need_back) HsAccumulateProbeShBlock(back_value,row,block,basis,-1.0);
        }
        front_unmasked+=trilinear_weight*front_value;
        if(need_back) back_unmasked+=trilinear_weight*back_value;
        if(weight>0.0)
        {
            front+=weight*front_value;
            if(need_back) back+=weight*back_value;
            total+=weight;
        }
    }
    if(total>1e-5)
    {
        front=max(front/total,0);
        if(need_back) back=max(back/total,0);
    }
    else
    {
        front=max(front_unmasked,0);
        if(need_back) back=max(back_unmasked,0);
    }
}
float3 HsLocalProbeGridIrradiance(HsProbeGridCell c,float basis[9],float3 normal)
{
    float3 front,back;
    HsLocalProbeGridIrradianceComponents(c,basis,normal,false,front,back);
    return front;
}
float3 HsLocalProbeGridIrradiance(HsProbeGridCell c,float basis[9])
{
    return HsLocalProbeGridIrradiance(c,basis,float3(0,0,0));
}
void HsLocalProbeGridIrradiancePair(HsProbeGridCell c,float basis[9],float3 normal,
    out float3 front,out float3 back)
{
    HsLocalProbeGridIrradianceComponents(c,basis,normal,true,front,back);
}
void HsLocalProbeGridIrradiancePair(HsProbeGridCell c,float basis[9],
    out float3 front,out float3 back)
{
    HsLocalProbeGridIrradianceComponents(c,basis,float3(0,0,0),true,front,back);
}
#endif
