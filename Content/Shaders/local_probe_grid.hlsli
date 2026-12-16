#ifndef HS_LOCAL_PROBE_GRID_HLSLI
#define HS_LOCAL_PROBE_GRID_HLSLI

#include "local_probe_abi.hlsli"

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
void HsLocalProbeGridSubcellVisibility(HsProbeGridCell c,out float corner_vis[8],
    out float3 norm_lo,out float3 norm_hi)
{
    // Trilinearly filter per-corner subcell reachability across the 4x4x4 subcells
    // so blocked grid pockets blend smoothly instead of snapping on 3 m subcell edges.
    const uint3 max_sub=(c.dims-1u)*4u-1u;
    const float3 g_coord=clamp((float3(c.cell)+c.fraction)*4.0-0.5,0.0,float3(max_sub));
    const uint3 g0=uint3(floor(g_coord));
    const uint3 g1=min(g0+1u,max_sub);
    const float3 gf=frac(g_coord);

    const int3 d0=int3(g0>>2u)-int3(c.cell),d1=int3(g1>>2u)-int3(c.cell);
    norm_lo=(1.0-gf)*float3(d0<=0)+gf*float3(d1<=0);
    norm_hi=(1.0-gf)*float3(d0>=0)+gf*float3(d1>=0);
    const int cell_stride_y=int(c.dims.x-1u),cell_stride_z=cell_stride_y*int(c.dims.y-1u);
    const int3 address0=d0*int3(5,5*cell_stride_y,5*cell_stride_z)+int3(0,0,int(g0.z&3u));
    const int3 address1=d1*int3(5,5*cell_stride_y,5*cell_stride_z)+int3(0,0,int(g1.z&3u));
    const int3 shift0=d0*int3(1,2,4),shift1=d1*int3(1,2,4);
    const uint3 keep0=select(d0<0,uint3(0x55u,0x33u,0x0fu),select(d0>0,uint3(0xaau,0xccu,0xf0u),0xffu));
    const uint3 keep1=select(d1<0,uint3(0x55u,0x33u,0x0fu),select(d1>0,uint3(0xaau,0xccu,0xf0u),0xffu));
    [unroll] for(uint i=0;i<8;++i) corner_vis[i]=0.0;

    [unroll] for(uint s=0;s<8;++s)
    {
        const uint3 s_bit=(s>>uint3(0,1,2))&1u;
        const float3 sw=lerp(1.0-gf,gf,float3(s_bit));
        const float s_weight=sw.x*sw.y*sw.z;
        if(s_weight<=0.0) continue;

        const int3 address=select(s_bit!=0u,address1,address0);
        const uint4 packed=asuint(HsLocalProbeData[int(c.metadata)+address.x+address.y+address.z]);
        const uint word=packed[(s_bit.y?g1.y:g0.y)&3u];
        uint mask=(word>>(8u*((s_bit.x?g1.x:g0.x)&3u)))&255u;
        const int3 shift=select(s_bit!=0u,shift1,shift0);
        const uint3 keep=select(s_bit!=0u,keep1,keep0);
        const int net_shift=shift.x+shift.y+shift.z;
        mask=(net_shift>=0?mask<<uint(net_shift):mask>>uint(-net_shift))&keep.x&keep.y&keep.z;
        [unroll] for(uint corner=0;corner<8;++corner)
            corner_vis[corner]+=(mask>>corner)&1u?s_weight:0.0;
    }
}
float3 HsLocalProbeGridIsotropicIrradiance(HsProbeGridCell c)
{
    float corner_vis[8];
    float3 norm_lo,norm_hi;
    HsLocalProbeGridSubcellVisibility(c,corner_vis,norm_lo,norm_hi);
    const float iso=HsLocalProbeIsotropicBasis();
    float3 front_unmasked=0,front=0;
    float total=0;
    [unroll] for(uint corner=0;corner<8;++corner)
    {
        const uint3 bit=(corner>>uint3(0,1,2))&1u;
        const float3 w=lerp(1-c.fraction,c.fraction,float3(bit));
        const float trilinear_weight=w.x*w.y*w.z;
        if(trilinear_weight==0) continue;

        const float3 nw=lerp(norm_lo,norm_hi,float3(bit));
        const float corner_norm=nw.x*nw.y*nw.z;
        const float vis=corner_norm>0.0?(corner_vis[corner]/corner_norm):1.0;
        const float weight=trilinear_weight*vis;
        const uint3 node=c.cell+bit;
        const uint first=7u*(node.x+c.dims.x*(node.y+c.dims.y*node.z));
        const float3 front_value=HsLocalProbeData[first].xyz*iso;
        front_unmasked+=trilinear_weight*front_value;
        if(weight>0.0)
        {
            front+=weight*front_value;
            total+=weight;
        }
    }
    return max(total>1e-5 ? front/total : front_unmasked,0);
}
void HsLocalProbeGridIrradianceComponents(HsProbeGridCell c,float basis[9],float3 normal,
    bool need_back,out float3 front,out float3 back)
{
    float corner_vis[8];
    float3 norm_lo,norm_hi;
    HsLocalProbeGridSubcellVisibility(c,corner_vis,norm_lo,norm_hi);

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

        const float3 nw=lerp(norm_lo,norm_hi,float3(bit));
        const float corner_norm=nw.x*nw.y*nw.z;
        const float vis=corner_norm>0.0?(corner_vis[corner]/corner_norm):1.0;
        const uint3 node=c.cell+bit;
        const float3 to_corner=(c.origin+float3(node)*c.spacing)-c.world_position;
        const float dist2=dot(to_corner,to_corner);
        const float dir_dot = (has_normal && dist2>1e-6) ? saturate(dot(to_corner*rsqrt(dist2),normal)*0.5+0.5) : 1.0;
        const float normal_weight=(has_normal && dist2>1e-6) ? (dir_dot*dir_dot+0.05) : 1.0;
        const float weight=trilinear_weight*vis*normal_weight;
        const uint first=7u*(node.x+c.dims.x*(node.y+c.dims.y*node.z));
        float3 front_value=0,back_value=0,odd_value=0;
        [unroll] for(uint block=0;block<7;++block)
        {
            const float4 row=HsLocalProbeData[first+block];
            HsAccumulateProbeShBlock(front_value,row,block,basis,1.0);
            // Only band 1 (blocks 0..2) flips under -n: back = front - 2*odd.
            if(need_back && block==0u) odd_value.x+=row.w*basis[1];
            else if(need_back && block<3u) HsAccumulateProbeShBlock(odd_value,row,block,basis,1.0);
        }
        if(need_back) back_value=front_value-2.0*odd_value;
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
