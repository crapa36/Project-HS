#ifndef HS_MATERIAL_TERRAIN_HLSLI
#define HS_MATERIAL_TERRAIN_HLSLI

#ifndef HS_TERRAIN_PAGE_BAKE
#include "texture_streaming.hlsli"
#include "terrain_page_abi.hlsli"
#endif
#include "meadow_surface.hlsli"
#include "terrain_histogram_abi.hlsli"

#ifndef HS_MATERIAL_POM_STEPS
#define HS_MATERIAL_POM_STEPS 24u
#endif
#ifndef HS_MATERIAL_POM_REFINEMENT_STEPS
#define HS_MATERIAL_POM_REFINEMENT_STEPS 3u
#endif
#ifndef HS_MATERIAL_DETAIL_FADE_RANGE
// Fixed standalone material compatibility policy; native raster uploads its
// authored package range through the packed binary16 frame lane.
#define HS_MATERIAL_DETAIL_FADE_RANGE float2(35.0,55.0)
#endif

// The terrain material owns the stochastic terrain algorithm.  All texture
// resources, gradients and view data are arguments so generated material code
// never reaches through an implicit camera or derivative global.
struct HsMaterialTerrainResult
{
    float3 base_color;
    float3 normal;
    float3 detail;
    float roughness;
    float ao;
    float height;
#ifdef HS_TERRAIN_PAGE_BAKE
    float residual_depth;
    float4 layer_weights;
#endif
};

uint TerrainHash(uint x) { x ^= x >> 16; x *= 0x7feb352d; x ^= x >> 15; x *= 0x846ca68b; return x ^ (x >> 16); }
float TerrainRandom(uint x) { return (TerrainHash(x) & 0xffffff) / 16777216.0; }
uint TerrainCell(float2 p, uint seed) { return TerrainHash(asuint((int)p.x) ^ TerrainHash(asuint((int)p.y)) ^ seed); }
float TerrainNoise(float2 p, uint seed)
{
    float2 i=floor(p), f=frac(p); float2 u=f*f*f*(f*(f*6-15)+10);
    // TerrainCell hashes the row once per corner; both corners of a row share
    // it, so hash each row once (same integer conversions, bit-identical).
    const uint x0=asuint((int)i.x),x1=asuint((int)(i.x+1));
    const uint y0=TerrainHash(asuint((int)i.y))^seed,y1=TerrainHash(asuint((int)(i.y+1)))^seed;
    return lerp(lerp(TerrainRandom(TerrainHash(x0^y0)),TerrainRandom(TerrainHash(x1^y0)),u.x),
      lerp(TerrainRandom(TerrainHash(x0^y1)),TerrainRandom(TerrainHash(x1^y1)),u.x),u.y)*2-1;
}
float2 TerrainRotate(float2 p,uint r) { return r==0?p:r==1?float2(-p.y,p.x):r==2?-p:float2(p.y,-p.x); }
float3 TerrainDecode(float2 rg) { float2 xy=rg*2-1; return float3(xy,sqrt(saturate(1-dot(xy,xy)))); }
float TerrainTileSize(uint layer) { return TerrainSourceMetersPerTile[layer]; }
float TerrainHeightScale(uint layer) { return TerrainSourceHeightScale[layer]; }
// Shared normalization for the baked residual-depth plane and its ray length.
static const float TerrainPageDepthRange = .05;
float2 TerrainDetailFadeRange()
{
    // Native frame Z is two IEEE binary16 distances, not an enum or arithmetic
    // float value. The package validates positivity/order after half rounding.
    return HS_MATERIAL_DETAIL_FADE_RANGE;
}

float2 TerrainParallaxDirection(float3 view,float3 normal)
{
    const float3 v=normalize(view);
    // Follow the interpolated terrain slope so adjacent triangles agree on ray descent.
    const float descent=dot(v,normal)/max(normal.y,.05);
    return v.xz/max(abs(descent),.05);
}

// parallaxPixels: screen length of the full-depth ray, or a huge value when the
// footprint is degenerate (callers then keep their maximum step count).
float3 TerrainParallaxFootprint(float2 dx, float2 dy, float tile, float heightScale,
    float2 direction, float distanceToEye, uint steps, out float parallaxPixels)
{
    parallaxPixels=1e30;
    if (steps == 0u || distanceToEye >= 55.0) return 0;
    // Preserve the component-wise divide/multiply order. Quarter turns only
    // permute/sign-flip components; ray length and the Jacobian norms agree.
    float2 ray=direction*heightScale/tile*(1-smoothstep(35,55,distanceToEye));
    float pomWeight=1;
    const float gradientEnergy=dot(dx,dx)+dot(dy,dy);
    const float gradientArea=abs(dx.x*dy.y-dx.y*dy.x);
    // The inverse-Jacobian norm bounds displacement even across anisotropic footprints.
    if(gradientEnergy>1e-20 && gradientArea>gradientEnergy*1e-6)
    {
        const float pixels=length(ray)*(sqrt(gradientEnergy)/gradientArea);
        if(isfinite(pixels)) { pomWeight=smoothstep(0.25,0.5,pixels); parallaxPixels=pixels; }
    }
    return float3(ray,pomWeight);
}
float3 TerrainParallaxFootprint(float2 dx, float2 dy, float tile, float heightScale,
    float2 direction, float distanceToEye, uint steps)
{
    float parallaxPixels;
    return TerrainParallaxFootprint(dx,dy,tile,heightScale,direction,distanceToEye,steps,parallaxPixels);
}
// Linear search needs about one step per pixel of ray length; the binary
// refinement then resolves far below a pixel. A fixed count spent up to the
// quality maximum even when the whole ray covers a few pixels, as engines with
// view-adaptive POM step counts (UE, Godot) avoid.
uint TerrainParallaxSteps(float parallaxPixels)
{
    const float maximum=float(HS_MATERIAL_POM_STEPS);
    return uint(clamp(ceil(parallaxPixels),min(4.0,maximum),maximum));
}
// Each binary step halves the bracket the linear search left, which spans
// parallaxPixels/steps pixels. Stop once it is a quarter pixel; the fixed
// count kept refining sub-pixel brackets on every cell of every layer.
uint TerrainParallaxRefinement(float parallaxPixels,uint steps)
{
    const float maximum=float(HS_MATERIAL_POM_REFINEMENT_STEPS);
    const float bracket=parallaxPixels/float(max(steps,1u));
    return uint(clamp(ceil(log2(max(bracket*4.0,1.0))),min(1.0,maximum),maximum));
}

struct TerrainCellSample
{
    uint rotation;
    float2 start, uv, dx, dy, ray;
    float depth, previous;
    bool active;
};

struct TerrainCellBasis
{
    uint rotation;
    float2 start;
};

TerrainCellBasis TerrainPrepareCellBasis(float2 baseUv,uint seed)
{
    TerrainCellBasis basis;
    basis.rotation=TerrainHash(seed)&3;
    const float2 offset=float2(TerrainRandom(seed+1),TerrainRandom(seed+2));
    basis.start=TerrainRotate(baseUv,basis.rotation)+offset;
    return basis;
}

TerrainCellSample TerrainPrepareCell(TerrainCellBasis basis,float2 baseDx,float2 baseDy,float3 parallax)
{
    TerrainCellSample cell;
    cell.rotation=basis.rotation;
    cell.start=basis.start;
    cell.uv=cell.start;
    cell.dx=TerrainRotate(baseDx,cell.rotation);
    cell.dy=TerrainRotate(baseDy,cell.rotation);
    cell.ray=TerrainRotate(parallax.xy,cell.rotation);
    cell.depth=0;cell.previous=0;cell.active=true;
    return cell;
}

void TerrainStochasticCoordinates(float2 world,uint layer,float2 warp,
    out float2 a,out float2 b,out float2 c,out float3 weights)
{
    const float tile=TerrainTileSize(layer);
    const float2 p=(world+warp*1.3)/(tile*0.9);
    const float2 skew=float2(p.x-0.5773502691896258*p.y,1.1547005383792515*p.y);
    const float2 i=floor(skew),f=frac(skew);
    // Sharpened weights can reveal the underlying cell pattern.
    a=i;b=i+float2(1,0);c=i+float2(0,1);
    weights=float3(1-f.x-f.y,f.x,f.y);
    if(f.x+f.y>=1) {a=i+1;b=i+float2(0,1);c=i+float2(1,0);weights=float3(f.x+f.y-1,1-f.x,1-f.y);}
}

void TerrainStochasticBasis(float2 world,uint layer,uint seed,float2 warp,
    out TerrainCellBasis x,out TerrainCellBasis y,out TerrainCellBasis z,out float3 weights)
{
    const float tile=TerrainTileSize(layer);
    const float2 uv=world/tile;
    float2 a,b,c;
    TerrainStochasticCoordinates(world,layer,warp,a,b,c,weights);
    x=TerrainPrepareCellBasis(uv,TerrainCell(a,seed));
    y=TerrainPrepareCellBasis(uv,TerrainCell(b,seed));
    z=TerrainPrepareCellBasis(uv,TerrainCell(c,seed));
}

void TerrainParallaxCells(Texture2DArray<float4> height, SamplerState environment_wrap,
    uint layer, float pomWeight, float clamp_mip, uint steps, uint refinement,
    inout TerrainCellSample x,inout TerrainCellSample y,inout TerrainCellSample z)
{
    // TerrainSample records whole-texture MinMip with these same wrapped gradients at the final UV.
    [branch] if(pomWeight<=0) return;
    const float step_depth=1.0/float(steps);
    [loop] for(uint j=0;j<steps;++j)
    {
        float hx=0,hy=0,hz=0;
        [branch] if(x.active) hx=height.SampleGrad(environment_wrap,float3(x.uv,layer),x.dx,x.dy,int2(0,0),clamp_mip).r;
        [branch] if(y.active) hy=height.SampleGrad(environment_wrap,float3(y.uv,layer),y.dx,y.dy,int2(0,0),clamp_mip).r;
        [branch] if(z.active) hz=height.SampleGrad(environment_wrap,float3(z.uv,layer),z.dx,z.dy,int2(0,0),clamp_mip).r;
        if(x.active) { if(x.depth>=1-hx) x.active=false; else { x.previous=x.depth;x.depth+=step_depth;x.uv=x.start-x.ray*x.depth; } }
        if(y.active) { if(y.depth>=1-hy) y.active=false; else { y.previous=y.depth;y.depth+=step_depth;y.uv=y.start-y.ray*y.depth; } }
        if(z.active) { if(z.depth>=1-hz) z.active=false; else { z.previous=z.depth;z.depth+=step_depth;z.uv=z.start-z.ray*z.depth; } }
        if(!x.active && !y.active && !z.active) break;
    }
    [loop] for(uint k=0;k<refinement;++k)
    {
        float mx=(x.previous+x.depth)*0.5,my=(y.previous+y.depth)*0.5,mz=(z.previous+z.depth)*0.5;
        float2 tx=x.start-x.ray*mx,ty=y.start-y.ray*my,tz=z.start-z.ray*mz;
        float hx=height.SampleGrad(environment_wrap,float3(tx,layer),x.dx,x.dy,int2(0,0),clamp_mip).r;
        float hy=height.SampleGrad(environment_wrap,float3(ty,layer),y.dx,y.dy,int2(0,0),clamp_mip).r;
        float hz=height.SampleGrad(environment_wrap,float3(tz,layer),z.dx,z.dy,int2(0,0),clamp_mip).r;
        if(mx>=1-hx) x.depth=mx;else x.previous=mx;
        if(my>=1-hy) y.depth=my;else y.previous=my;
        if(mz>=1-hz) z.depth=mz;else z.previous=mz;
    }
    x.uv=x.start-x.ray*((x.previous+x.depth)*0.5*pomWeight);
    y.uv=y.start-y.ray*((y.previous+y.depth)*0.5*pomWeight);
    z.uv=z.start-z.ray*((z.previous+z.depth)*0.5*pomWeight);
}

HsMaterialTerrainResult TerrainSample(
    Texture2DArray<float4> gaussian, Texture2DArray<float4> surface,
    Texture2DArray<float4> normal, Texture2DArray<float4> detail,
    Texture2DArray<float4> height, SamplerState environment_wrap,
    TerrainCellSample cell, uint layer, bool detail_enabled, float detail_weight,
    uint gaussian_slot, uint surface_slot, uint normal_slot, uint detail_slot, uint height_slot,
    HsTextureGradState gaussian_state, HsTextureGradState surface_state,
    HsTextureGradState normal_state, HsTextureGradState detail_state,
    HsTextureGradState height_state)
{
    uint rotation=cell.rotation;float2 uv=cell.uv,dx=cell.dx,dy=cell.dy;
    HsMaterialTerrainResult m=(HsMaterialTerrainResult)0;
    m.base_color=HsTextureSampleGradPrepared(gaussian,gaussian_slot,environment_wrap,float3(uv,layer),dx,dy,gaussian_state).rgb;
    float2 ra=HsTextureSampleGradPrepared(surface,surface_slot,environment_wrap,float3(uv,layer),dx,dy,surface_state).rg; m.roughness=ra.x;m.ao=ra.y;
    float3 n=TerrainDecode(HsTextureSampleGradPrepared(normal,normal_slot,environment_wrap,float3(uv,layer),dx,dy,normal_state).rg);
    float3 d=float3(0,0,1);
    if(detail_enabled)
    {
        d=TerrainDecode(HsTextureSampleGradPrepared(detail,detail_slot,environment_wrap,float3(uv,layer),dx,dy,detail_state).rg);
        // Only the slope d.xy/d.z is consumed (TerrainLayer), which a positive
        // normalize scale leaves unchanged; z>=1-detail_weight keeps it bounded.
        d=lerp(float3(0,0,1),d,detail_weight);
    }
    n.xy=TerrainRotate(n.xy,(4-rotation)&3);d.xy=TerrainRotate(d.xy,(4-rotation)&3);m.normal=n;m.detail=d;
    m.height=HsTextureSampleGradPrepared(height,height_slot,environment_wrap,float3(uv,layer),dx,dy,height_state).r;return m;
}

float3 TerrainGrassPalette(float3 color)
{
    // Linear mean of both foliage_grass_atlas_[0,1]_basecolor.png atlases, alpha >= 0.5.
    const float3 foliageAlbedo=float3(0.099848532,0.159184398,0.020007386);
    // Preserve the sparse-grass scan's exposed soil and dry remnants.
    const float3 groundAlbedo=float3(0.165660347,0.151494940,0.047493307);
    const float3 canopyGain=float3(0.52,0.96,1.25);
    const float vegetation=smoothstep(0.0,0.25,(color.g-color.r)/max(max(color.r,color.g),1e-4));
    return color*lerp(float3(1,1,1),foliageAlbedo/groundAlbedo*canopyGain,vegetation);
}

float3 DecodeTerrainHistogram(Texture2DArray<float4> histogram, SamplerState linear_clamp,
                              float3 gaussian,uint layer,float lod)
{
    const float mip=clamp(lod,0,HS_TERRAIN_HISTOGRAM_MIPS-1);
    const float3 rows=(mip+float3(.5,HS_TERRAIN_HISTOGRAM_MIPS+.5,2*HS_TERRAIN_HISTOGRAM_MIPS+.5))/HS_TERRAIN_HISTOGRAM_HEIGHT;
    const float3 g=clamp(gaussian,.5/HS_TERRAIN_HISTOGRAM_WIDTH,1-.5/HS_TERRAIN_HISTOGRAM_WIDTH);
    return saturate(
        histogram.SampleLevel(linear_clamp,float3(g.x,rows.x,layer),0).rgb+
        histogram.SampleLevel(linear_clamp,float3(g.y,rows.y,layer),0).rgb+
        histogram.SampleLevel(linear_clamp,float3(g.z,rows.z,layer),0).rgb);
}

HsMaterialTerrainResult TerrainLayer(
    Texture2DArray<float4> gaussian, Texture2DArray<float4> surface,
    Texture2DArray<float4> normal, Texture2DArray<float4> detail,
    Texture2DArray<float4> height, Texture2DArray<float4> histogram,
    SamplerState environment_wrap, SamplerState linear_clamp,
    float2 dx,float2 dy,uint layer,TerrainCellBasis basisX,TerrainCellBasis basisY,TerrainCellBasis basisZ,
    float3 w,float lod,
    float2 direction,float distanceToEye,bool detail_enabled,float detail_weight,
    uint gaussian_slot,uint surface_slot,uint normal_slot,uint detail_slot,uint height_slot,uint histogram_slot,
    HsTextureGradState gaussian_state,HsTextureGradState surface_state,
    HsTextureGradState normal_state,HsTextureGradState detail_state,
    HsTextureGradState height_state)
{
#ifdef HS_TERRAIN_PAGE_BAKE
    const float3 parallax=0;
    const uint pom_steps=1u,pom_refinement=HS_MATERIAL_POM_REFINEMENT_STEPS;
#else
    float parallax_pixels;
    const float3 parallax=TerrainParallaxFootprint(dx,dy,TerrainTileSize(layer),TerrainHeightScale(layer),direction,distanceToEye,HS_MATERIAL_POM_STEPS,parallax_pixels);
    const uint pom_steps=TerrainParallaxSteps(parallax_pixels);
    const uint pom_refinement=TerrainParallaxRefinement(parallax_pixels,pom_steps);
#endif

    // Only the compact mapping basis survives the layer loop; POM state is layer-local.
    TerrainCellSample cellX=TerrainPrepareCell(basisX,dx,dy,parallax);
    TerrainCellSample cellY=TerrainPrepareCell(basisY,dx,dy,parallax);
    TerrainCellSample cellZ=TerrainPrepareCell(basisZ,dx,dy,parallax);
    TerrainParallaxCells(height,environment_wrap,layer,parallax.z,height_state.clamp_mip,pom_steps,pom_refinement,cellX,cellY,cellZ);
    HsMaterialTerrainResult x=TerrainSample(gaussian,surface,normal,detail,height,environment_wrap,cellX,layer,detail_enabled,detail_weight,gaussian_slot,surface_slot,normal_slot,detail_slot,height_slot,gaussian_state,surface_state,normal_state,detail_state,height_state);
#if defined(HS_SAMPLER_FEEDBACK) && HS_SAMPLER_FEEDBACK
    // Streaming consumes the whole-texture minimum. The three cells wrap the
    // same square layer with quarter-turned gradients, so X reports its LOD.
    gaussian_state.feedback_enabled=0;
    surface_state.feedback_enabled=0;
    normal_state.feedback_enabled=0;
    detail_state.feedback_enabled=0;
    height_state.feedback_enabled=0;
#endif
    HsMaterialTerrainResult y=TerrainSample(gaussian,surface,normal,detail,height,environment_wrap,cellY,layer,detail_enabled,detail_weight,gaussian_slot,surface_slot,normal_slot,detail_slot,height_slot,gaussian_state,surface_state,normal_state,detail_state,height_state);
    HsMaterialTerrainResult z=TerrainSample(gaussian,surface,normal,detail,height,environment_wrap,cellZ,layer,detail_enabled,detail_weight,gaussian_slot,surface_slot,normal_slot,detail_slot,height_slot,gaussian_state,surface_state,normal_state,detail_state,height_state);
    // The final row holds decoded Gaussian means, distinct from RGB contributions.
    float3 mean=histogram.SampleLevel(linear_clamp,float3(
        (clamp(lod,0,HS_TERRAIN_HISTOGRAM_MIPS-1)+1.5)/HS_TERRAIN_HISTOGRAM_WIDTH,
        (HS_TERRAIN_HISTOGRAM_MEAN_ROW+.5)/HS_TERRAIN_HISTOGRAM_HEIGHT,layer),0).rgb;
    float3 gaussian_value=mean+(x.base_color*w.x+y.base_color*w.y+z.base_color*w.z-mean)*rsqrt(dot(w,w));
    x.base_color=DecodeTerrainHistogram(histogram,linear_clamp,gaussian_value,layer,lod);
    float3 hw=w*exp2((float3(x.height,y.height,z.height)-0.5)*4.0);
    hw/=max(dot(hw,float3(1,1,1)),1e-5);
    const float2 n_slope=(x.normal.xy/max(x.normal.z,1e-3))*hw.x+(y.normal.xy/max(y.normal.z,1e-3))*hw.y+(z.normal.xy/max(z.normal.z,1e-3))*hw.z;
    // EnvTerrain, the only consumer, re-derives the slope xy/z; returning the
    // z=1 slope form skips a normalize that the division would undo.
    x.normal=float3(n_slope,1.0);
    const float2 d_slope=(x.detail.xy/max(x.detail.z,1e-3))*hw.x+(y.detail.xy/max(y.detail.z,1e-3))*hw.y+(z.detail.xy/max(z.detail.z,1e-3))*hw.z;
    x.detail=float3(d_slope,1.0);
    x.roughness=x.roughness*hw.x+y.roughness*hw.y+z.roughness*hw.z;
    x.ao=x.ao*hw.x+y.ao*hw.y+z.ao*hw.z;
    x.height=x.height*hw.x+y.height*hw.y+z.height*hw.z;
    return x;
}

float TerrainMeadowBlend(float2 world)
{
    return smoothstep(0.0,1.5,12.0-max(abs(world.x),abs(world.y)));
}

// Fixed metre-scale environmental marks for terrain materials.
// Wet grains darken and exposed clods retain the authored high-frequency detail.
void TerrainGroundTraces(inout HsMaterialTerrainResult m,float3 world,float meadow,float path,float grassCoverage,uint mesh,uint seed,float wetness,float dryness,float track)
{
    if(meadow>0)
    {
        // Low grains hold moisture after the tops of the clods dry.
        const float exposed=smoothstep(.30,.72,m.height);
        const float wet=saturate(wetness*lerp(1.35,.35,exposed))*meadow;
        const float3 porous=m.base_color*m.base_color*0.85+m.base_color*0.10;
        m.base_color=lerp(m.base_color,porous,wet*0.82);
        m.base_color*=1-track*lerp(.27,.14,exposed);
        m.ao*=1-.08*track;
        // The authored basin rim has wetness 0.6; its damp bank must respond
        // before the surface lies under water. Raised grains retain dry breakup.
        // Films sit in grain-scale cavities, breaking into glints instead of a band.
        const float cavity=1.0-smoothstep(.36,.46,m.height);
        const float film=smoothstep(.20,.75,wetness)*cavity*meadow;
        m.roughness=lerp(m.roughness,min(m.roughness,.42),film);
        m.roughness=lerp(m.roughness,max(m.roughness,.88),dryness*.7*meadow);
        if(meadow>=1) return;
    }
    if(mesh==20u||path<=0.015) return;
    float soil=path*(1.0-grassCoverage)*(1.0-meadow);
    float across=world.x-sin(world.z*0.085)*6.5;
    float fine=TerrainNoise(world.xz/1.3,seed+4013);
    float broad=TerrainNoise(world.xz/4.3,seed+4051);

    // One jittered low spot in only some 22 m path sections, kept clear of section seams.
    float section=floor((world.z+73.0)/22.0),sectionZ=world.z+73.0-section*22.0;
    uint key=TerrainCell(float2(0,section),seed+4093);
    float2 basinCentre=float2((TerrainRandom(key+1)-0.5)*2.8,3.0+16.0*TerrainRandom(key+2));
    float2 basinRadius=float2(0.35+0.65*TerrainRandom(key+3),0.65+1.8*TerrainRandom(key+4));
    float2 basinQ=(float2(across,sectionZ)-basinCentre)/basinRadius;
    float basin=dot(basinQ,basinQ)+fine*0.22+broad*0.12;
    float lowSpot=TerrainRandom(key+5)>0.48?soil:0.0;
    float wet=lowSpot*(1.0-smoothstep(0.25,1.0,basin));
    float dryRim=lowSpot*smoothstep(0.25,0.6,basin)*(1.0-smoothstep(0.8,1.3,basin));

    // Paired 12-28 cm ruts, 1.64 m apart; gaps and wandering edges break the continuous rails.
    float rutSection=floor((world.z+19.0)/14.0),rutZ=world.z+19.0-rutSection*14.0;
    uint rutKey=TerrainCell(float2(1,rutSection),seed+4127);
    float rutStart=1.0+2.0*TerrainRandom(rutKey+1),rutEnd=rutStart+4.0+4.0*TerrainRandom(rutKey+2);
    float rutWindow=smoothstep(rutStart,rutStart+0.3,rutZ)*(1.0-smoothstep(rutEnd-0.4,rutEnd,rutZ));
    float rutOffset=abs(across)-0.82-fine*0.045;
    float ruts=(1.0-smoothstep(0.06,0.14,abs(rutOffset)))*rutWindow*soil;
    ruts*=TerrainRandom(rutKey+3)>0.35?saturate(0.65+broad*0.5):0.0;

    // Short, occasional alternating shoe rows; per-step jitter avoids stamped identical pairs.
    float footStart=3.0+9.0*TerrainRandom(key+7),footLength=2.2+1.7*TerrainRandom(key+8);
    float walkZ=sectionZ-footStart,stepIndex=floor(walkZ/0.62),stepZ=walkZ-stepIndex*0.62;
    uint footKey=TerrainCell(float2(stepIndex,section),seed+4153);
    float footAcross=(TerrainRandom(key+9)-0.5)*0.8+((int(stepIndex)&1)==0?-0.12:0.12);
    footAcross+=(TerrainRandom(footKey+1)-0.5)*0.07;
    float2 shoe=float2((across-footAcross)/(0.055+0.012*TerrainRandom(footKey+2)),
                      (stepZ-0.31)/(0.125+0.02*TerrainRandom(footKey+3)));
    float shoeWindow=smoothstep(0.0,0.2,walkZ)*(1.0-smoothstep(footLength-0.2,footLength,walkZ));
    float footprints=(1.0-smoothstep(0.65,1.0,dot(shoe,shoe)))*shoeWindow*soil;
    footprints*=TerrainRandom(key+10)>0.72?1.0:0.0;

    float edge=smoothstep(0.03,0.16,path)*(1.0-smoothstep(0.45,0.8,path));
    float moss=edge*smoothstep(0.12,0.55,broad+fine*0.25)*(1.0-meadow);
    float pressed=max(ruts,footprints);
    const float drySurface=saturate(soil-max(max(wet,dryRim),pressed));
    m.base_color*=lerp(1.0,float3(1.34,1.24,1.10),drySurface);
    m.base_color*=lerp(float3(1,1,1),float3(0.60,0.52,0.42),wet);
    m.base_color*=lerp(float3(1,1,1),float3(0.88,0.82,0.72),dryRim);
    m.base_color*=lerp(float3(1,1,1),float3(0.72,0.67,0.58),pressed);
    m.base_color*=lerp(float3(1,1,1),float3(0.58,0.92,0.38),moss);
    m.roughness=lerp(m.roughness,0.45,wet); // Damp mud, not a mirror: no water body here.
    m.roughness=saturate(m.roughness+dryRim*0.08);
    m.roughness=lerp(m.roughness,max(m.roughness,0.92),moss);
    m.ao*=1.0-pressed*0.08-moss*0.05;
    float2 slope=-clamp(basinQ,-1.0,1.0)*float2(0.025,0.018)*wet;
    slope.x-=sign(across)*sign(rutOffset)*ruts*0.025;
    slope-=clamp(shoe,-1.0,1.0)*float2(0.025,0.018)*footprints;
    m.normal=normalize(float3(m.normal.xy+slope,m.normal.z));
}

HsMaterialTerrainResult EnvTerrain(
    Texture2DArray<float4> gaussian, Texture2DArray<float4> surface,
    Texture2DArray<float4> normal, Texture2DArray<float4> detail,
    Texture2DArray<float4> height, Texture2DArray<float4> histogram,
    SamplerState environment_wrap, SamplerState linear_clamp,
    float3 world,float3 worldDx,float3 worldDy,uint mesh,uint seed,
    float2 direction,float distanceToEye,
    uint gaussian_slot,uint surface_slot,uint normal_slot,uint detail_slot,uint height_slot,uint histogram_slot,
    float2 authoredControls,float2 meadowLocal,float meadowWorldScale)
{
    if(mesh==22u) seed=MeadowSurfaceSeed;
    const float2 warp=float2(TerrainNoise(world.xz/7,seed+413),TerrainNoise(world.xz/7,seed+827));
    const float meso=TerrainNoise(world.xz/.85,seed+571);
    const float reliefCoverage=smoothstep(.002,.018,abs(authoredControls.y-.5));
    const float meadow=mesh==22u ? max(TerrainMeadowBlend(meadowLocal),
        max(saturate(authoredControls.x),reliefCoverage)) : 0;
    float wetness=0,wheelWear=0;
    const float2 roadLocal=mesh==22u ? meadowLocal : world.xz;
    const float road=MeadowWornGroundCoverage(roadLocal,0);
    const float shoulder=4*road*(1-road);
    const float edge=meso*.52+warp.x*.19+warp.y*.12;
    float path=smoothstep(.12,.88,road+edge*shoulder);
    [branch] if(meadow>0)
    {
        wetness=saturate(authoredControls.x);
        wheelWear=MeadowCartWear(meadowLocal);
        path=max(path,max(wheelWear,MeadowWalkWear(meadowLocal))*meadow);
    }
    const float dryness=road*(1-saturate(wetness*1.4))*.775;
    float4 w=float4(1,0,0,0);
    float cut=0;
    [branch] if(mesh!=20u)
    {
        const float patch=TerrainNoise((world.xz+warp*2)/16,seed+9);
        const float bare=.48*smoothstep(.35,.80,patch+meso*.045);
        const float soilDry=saturate(.5+.5*TerrainNoise(world.xz/22,seed+31));
        const float stones=.25*smoothstep(.55,.85,TerrainNoise(world.xz/9,seed+71));
        w=float4(bare*(1-stones)*(1-soilDry),1-bare,bare*(1-stones)*soilDry,bare*stones);
        const float dust=dryness*smoothstep(-.45,.65,meso*.75+warp.x*.25);
        w=lerp(w,float4(1-dust,0,dust,0),path);
        if(meadow>0)
        {
            // Existing mesh relief in metres. Expose packed earth in cuts and gravel on displaced banks.
            const float relief=authoredControls.y-.5;
            cut=meadow*smoothstep(.002,.035,-relief);
            w=lerp(w,float4(1,0,0,0),cut);
            const float uncut=1-cut;
            const float deposited=smoothstep(.003,.021,relief);
            const float clumps=smoothstep(-.31,.43,meso+.32*warp.x);
            const float loose_gravel=max(lerp(.18,.62,clumps)*deposited,.75*clumps*path*uncut);
            w=lerp(w,float4(0,0,0,1),meadow*loose_gravel*(1.0-.76*wetness));
        }
    }
    float total=0,grassWeight=0;
    const float macro=TerrainNoise(world.xz/18,seed+173);
    HsMaterialTerrainResult m=(HsMaterialTerrainResult)0;
    const HsTextureGradState gaussian_state=HsTexturePrepareGrad(gaussian_slot);
    const HsTextureGradState surface_state=HsTexturePrepareGrad(surface_slot);
    const HsTextureGradState normal_state=HsTexturePrepareGrad(normal_slot);
    const HsTextureGradState height_state=HsTexturePrepareGrad(height_slot);
    const float2 detail_fade=TerrainDetailFadeRange();
#ifdef HS_TERRAIN_PAGE_BAKE
    const bool detail_enabled=false;
#else
    const bool detail_enabled=distanceToEye<detail_fade.y;
#endif
    const float detail_weight=1-smoothstep(detail_fade.x,detail_fade.y,distanceToEye);
    HsTextureGradState detail_state=(HsTextureGradState)0;
    if(detail_enabled) detail_state=HsTexturePrepareGrad(detail_slot);
    TerrainCellBasis basisX=(TerrainCellBasis)0,basisY=(TerrainCellBasis)0,basisZ=(TerrainCellBasis)0;
    float3 cell_weights=0;
    float2 layer_dx=0,layer_dy=0;
    float prepared_tile=0,layer_lod=0;
#if defined(HS_SAMPLER_FEEDBACK) && HS_SAMPLER_FEEDBACK
    // Streaming consumes one whole-texture minimum across every slice, and each
    // layer's gradient is worldD/tile. The active layer with the largest tile
    // has the finest footprint, so only it reports; other layers repeat coarser
    // demand into the same feedback maps.
    float feedback_tile=0;
    [unroll] for(uint candidate=0;candidate<4;++candidate)
        if(w[candidate]>0.005) feedback_tile=max(feedback_tile,TerrainTileSize(candidate));
#endif
    [loop] for(uint layer=0;layer<4;++layer)
    {
        if(w[layer]<=0.005) continue;
        const float tile=TerrainTileSize(layer);
        if(tile!=prepared_tile)
        {
            TerrainStochasticBasis(world.xz,layer,seed,warp,basisX,basisY,basisZ,cell_weights);
            layer_dx=worldDx.xz/tile;layer_dy=worldDy.xz/tile;
            layer_lod=0.5*log2(max(max(dot(layer_dx,layer_dx),dot(layer_dy,layer_dy))*
                float(TerrainSourceTextureEdge)*float(TerrainSourceTextureEdge),1e-8));
#ifndef HS_TERRAIN_PAGE_BAKE
            // Histogram reconstruction needs logical MinMip, not the physical SampleGrad clamp.
            layer_lod=max(layer_lod,float(HsTextureMipMetadata[gaussian_slot].y));
#endif
            prepared_tile=tile;
        }
        HsTextureGradState layer_gaussian=gaussian_state,layer_surface=surface_state,layer_normal=normal_state,
            layer_detail=detail_state,layer_height=height_state;
#if defined(HS_SAMPLER_FEEDBACK) && HS_SAMPLER_FEEDBACK
        if(tile<feedback_tile)
        {
            layer_gaussian.feedback_enabled=0;layer_surface.feedback_enabled=0;layer_normal.feedback_enabled=0;
            layer_detail.feedback_enabled=0;layer_height.feedback_enabled=0;
        }
#endif
        HsMaterialTerrainResult n=TerrainLayer(gaussian,surface,normal,detail,height,histogram,environment_wrap,linear_clamp,layer_dx,layer_dy,layer,basisX,basisY,basisZ,cell_weights,layer_lod,direction,distanceToEye,detail_enabled,detail_weight,gaussian_slot,surface_slot,normal_slot,detail_slot,height_slot,histogram_slot,layer_gaussian,layer_surface,layer_normal,layer_detail,layer_height);
        const float h_phys=lerp(n.height,n.height*(TerrainHeightScale(layer)/TerrainPageDepthRange),0.35);
        float weight=w[layer]*exp2((h_phys-0.5)*(6.0+11.0*shoulder));
        n.roughness=saturate(n.roughness+macro*0.04);
        if(layer==1u)
        {
            n.base_color=TerrainGrassPalette(n.base_color);
            n.roughness=lerp(n.roughness,1.0,0.8);
            grassWeight=weight;
        }
        else if(layer==2u) n.base_color*=float3(.97,.84,.60);
        else if(layer==3u) n.base_color*=float3(.64,.57,.48);
        else n.base_color*=float3(.64,.49,.34);
        m.base_color+=n.base_color*weight;
        // TerrainLayer returns slope-form vectors (z=1).
        m.normal.xy+=n.normal.xy*weight;
        m.detail.xy+=n.detail.xy*weight;
        m.roughness+=n.roughness*weight;m.ao+=n.ao*weight;total+=weight;
        m.height+=n.height*weight;
#ifdef HS_TERRAIN_PAGE_BAKE
        m.residual_depth+=(1-n.height)*TerrainHeightScale(layer)*weight;
        m.layer_weights[layer]=weight;
#endif
    }
    const float inv_total=rcp(max(total,1e-5));
    m.base_color*=inv_total;m.roughness*=inv_total;m.ao*=inv_total;
    m.height*=inv_total;
#ifdef HS_TERRAIN_PAGE_BAKE
    m.residual_depth*=inv_total;
    m.layer_weights*=inv_total;
#endif
    const float grassCoverage=grassWeight*inv_total;
    m.base_color*=lerp(.88,.72,grassCoverage)*(1+macro*.08+meso*.04);
    // Turf interiors read as undergrowth under the blades (ground matched to
    // blade albedo); shoulders with partial grass weight keep exposed soil.
    m.base_color=lerp(m.base_color,float3(0.080,0.127,0.016)*(1+meso*.15),0.30*smoothstep(0.55,0.95,grassCoverage));
    m.normal=normalize(float3(m.normal.xy*inv_total,1.0));
    m.detail=normalize(float3(m.detail.xy*inv_total,1.0));
    const float track=max(cut,.18*smoothstep(.4,.9,wheelWear)*meadow);
    TerrainGroundTraces(m,world,meadow,path,grassCoverage,mesh,seed,wetness,dryness,track);
    [branch] if(mesh==22u)
    {
        float distance_squared=1.55;
        [unroll] for (uint i=0;i<MeadowColdHearthCount;++i)
        {
            const float3 patch=MeadowColdHearths[i];
            // Hearth props render at twice their authored size; the ash ring follows them.
            const float2 delta=(meadowLocal-patch.xy)*(meadowWorldScale/(2.0*patch.z));
            distance_squared=min(distance_squared,dot(delta,delta));
        }
        [branch] if(distance_squared<1.55)
        {
            const float char_pattern=TerrainNoise(world.xz/.108,seed+4881);
            const float footprint=sqrt(max(dot(worldDx.xz,worldDx.xz),dot(worldDy.xz,worldDy.xz)));
            const float detail_weight=1-smoothstep(.011,.039,footprint);
            const float grit=TerrainNoise(world.xz/.023,seed+4883)*detail_weight;
            // Bake the dark crust and fine charcoal grains into the same soil pages.
            const float scorch=1-smoothstep(.55,1.24,distance_squared+.15*char_pattern);
            const float crust=smoothstep(-.44,.62,char_pattern+.39*grit);
            const float3 burned_soil=float3(.012,.009,.007)*(1+.52*crust+.33*grit)+m.base_color*.087;
            m.base_color=lerp(m.base_color,burned_soil,scorch);
            m.roughness=lerp(m.roughness,.97,scorch);
        }
    }
    return m;
}

struct HsTerrainSection
{
    float2 center, span;
    float2 rotation;
    uint mesh, seed;
};

#ifndef HS_TERRAIN_PAGE_BAKE
struct HsTerrainPlaneMip
{
#define HS_TERRAIN_U1(name) uint name;
    HS_TERRAIN_GPU_PLANE_MIP_FIELDS(HS_TERRAIN_U1)
#undef HS_TERRAIN_U1
};
// Fetch the three fields of the shared plane record in one buffer load.
StructuredBuffer<uint3> HsTerrainPlaneMips : register(HS_TERRAIN_JOIN(t,HS_TERRAIN_MIP_SRV),HS_TERRAIN_JOIN(space,HS_TERRAIN_PAGE_SPACE));
Texture2D<float4> HsTerrainPlanes[HS_TERRAIN_PAGE_PLANE_CAPACITY] : register(HS_TERRAIN_JOIN(t,HS_TERRAIN_PLANE_SRV),HS_TERRAIN_JOIN(space,HS_TERRAIN_PAGE_SPACE));
#if !defined(HS_LOCAL_PROBE_CAPTURE) && !defined(HS_TERRAIN_PAGE_BAKE)
RWBuffer<uint> HsTerrainMipRequests : register(HS_TERRAIN_JOIN(u,HS_TERRAIN_REQUEST_UAV),HS_TERRAIN_JOIN(space,HS_TERRAIN_PAGE_SPACE));
#endif

float4 TerrainPageSample(SamplerState page_sampler,uint plane,float2 uv,float2 gx,float2 gy,float clamp_mip)
{
    return HsTerrainPlanes[NonUniformResourceIndex(plane)].SampleGrad(
        page_sampler,uv,gx,gy,int2(0,0),clamp_mip);
}

float2 TerrainSectionLocal(float2 v,float2 rotation)
{
    return float2(dot(v,float2(rotation.x,-rotation.y)),dot(v,rotation.yx));
}

float2 TerrainPageParallax(SamplerState page_sampler,float2 uv,float2 gx,float2 gy,
    float2 ray,float weight,uint plane,float clamp_mip,uint steps,uint refinement_steps)
{
    [branch] if(steps>0 && weight>0 && any(ray!=0))
    {
        float depth=0,previous=0;
        [loop] for(uint step=0;step<=steps;++step)
        {
            // This is a filtered height sample, not a conservative skip bound.
            const float surface=TerrainPageSample(page_sampler,plane,uv-ray*depth,gx,gy,clamp_mip).a;
            if(depth>=surface) break;
            previous=depth;
            depth=min(1.0,depth+1.0/steps);
        }
        [loop] for(uint refinement=0;refinement<refinement_steps;++refinement)
        {
            const float middle=(previous+depth)*.5;
            const float surface=TerrainPageSample(page_sampler,plane,uv-ray*middle,gx,gy,clamp_mip).a;
            if(middle>=surface) depth=middle; else previous=middle;
        }
        uv-=ray*((previous+depth)*.5*weight);
    }
    return uv;
}

#if defined(HS_SAMPLER_FEEDBACK) && HS_SAMPLER_FEEDBACK
HsTextureGradState TerrainSiblingCellState(HsTextureGradState state)
{
    state.feedback_enabled=0;
    return state;
}
#else
#define TerrainSiblingCellState(state) state
#endif

float3 TerrainPageDetailCell(Texture2DArray<float4> detail,SamplerState samp,
    uint detail_slot,HsTextureGradState detail_state,uint layer,TerrainCellSample cell,float weight)
{
    float3 n=TerrainDecode(HsTextureSampleGradPrepared(detail,detail_slot,samp,float3(cell.uv,layer),cell.dx,cell.dy,detail_state).rg);
    // The caller consumes only the slope xy/z, invariant under normalize.
    n=lerp(float3(0,0,1),n,weight);
    n.xy=TerrainRotate(n.xy,(4-cell.rotation)&3);
    return n;
}

float3 TerrainPageDetail(Texture2DArray<float4> detail,SamplerState environment_wrap,
    uint detail_slot,uint seed,float2 world,float2 dx,float2 dy,float4 weights,float weight)
{
    if(weight<=0) return float3(0,0,1);
    const HsTextureGradState state=HsTexturePrepareGrad(detail_slot);
    const float2 warp=float2(TerrainNoise(world/7,seed+413),TerrainNoise(world/7,seed+827));
    float3 combined=0;
    TerrainCellBasis basisX=(TerrainCellBasis)0,basisY=(TerrainCellBasis)0,basisZ=(TerrainCellBasis)0;
    float2 layer_dx=0,layer_dy=0;
    float3 cell_weights=0;
    float prepared_tile=0;
    [unroll] for(uint layer=0;layer<4;++layer)
    {
        if(weights[layer]<=0) continue;
        const float tile=TerrainTileSize(layer);
        if(tile!=prepared_tile)
        {
            TerrainStochasticBasis(world,layer,seed,warp,basisX,basisY,basisZ,cell_weights);
            layer_dx=dx/tile;layer_dy=dy/tile;
            prepared_tile=tile;
        }
        const TerrainCellSample x=TerrainPrepareCell(basisX,layer_dx,layer_dy,0);
        const TerrainCellSample y=TerrainPrepareCell(basisY,layer_dx,layer_dy,0);
        const TerrainCellSample z=TerrainPrepareCell(basisZ,layer_dx,layer_dy,0);
        const float3 nx=TerrainPageDetailCell(detail,environment_wrap,detail_slot,state,layer,x,weight);
        const float3 ny=TerrainPageDetailCell(detail,environment_wrap,detail_slot,TerrainSiblingCellState(state),layer,y,weight);
        const float3 nz=TerrainPageDetailCell(detail,environment_wrap,detail_slot,TerrainSiblingCellState(state),layer,z,weight);
        const float2 cell_slope=(nx.xy/max(nx.z,1e-3))*cell_weights.x+(ny.xy/max(ny.z,1e-3))*cell_weights.y+(nz.xy/max(nz.z,1e-3))*cell_weights.z;
        combined.xy+=cell_slope*weights[layer];
    }
    return normalize(float3(combined.xy,1.0));
}
#undef TerrainSiblingCellState

HsMaterialTerrainResult HsMaterialTerrainPage(
    Texture2DArray<float4> gaussian,Texture2DArray<float4> surface,
    Texture2DArray<float4> normal,Texture2DArray<float4> detail,
    Texture2DArray<float4> height,Texture2DArray<float4> histogram,
    SamplerState environment_wrap,SamplerState linear_clamp,
    float3 world,float3 dx,float3 dy,uint mesh,uint section_index,float3 view,float distance_to_eye,
    uint gaussian_slot,uint surface_slot,uint normal_slot,uint detail_slot,uint height_slot,uint histogram_slot,
    float2 authored_controls,float3 interpolated_normal)
{
    // Every terrain draw owns an admitted record; source-only records have no page.
    const HsTerrainPageSection section=HsTerrainSections[section_index];
#ifdef HS_LOCAL_PROBE_CAPTURE
    // The offline probe baker binds source-only sections; it has no resident page table.
    const bool has_page=false;
#else
    const bool has_page=section.pageSlice!=0xffffffffu;
#endif
    const bool hasMeadowSpace=mesh==22u && all(section.span!=0);
    const float2 meadowLocal=hasMeadowSpace
        ? TerrainSectionLocal(world.xz-section.center,section.rotation)*(2*MeadowLandscapeHalfExtent)/section.span : world.xz;
    const float meadowWorldScale=hasMeadowSpace ? section.span.x/(2*MeadowLandscapeHalfExtent) : 1.0;
    const float2 fade=TerrainDetailFadeRange();
    const float detail_weight=1-smoothstep(fade.x,fade.y,distance_to_eye);
    const float2 direction=TerrainParallaxDirection(view,interpolated_normal);
    float2 uv=0,gx=0,gy=0,ray=0;
    float pom_weight=0;
    uint pom_steps=HS_MATERIAL_POM_STEPS,pom_refinement=HS_MATERIAL_POM_REFINEMENT_STEPS;
    float3 clamp_mips=0;
    float2 tile_span=section.span;
    uint slice=section.pageSlice;
    bool supported=false;
    [branch] if(has_page)
    {
        const float2 extent=float(section.pageEdge);
        const float2 apron=extent/16.0,interior=extent-2*apron;
        const float2 section_uv=TerrainSectionLocal(world.xz-section.center,section.rotation)/section.span+.5;
        const float2 counts=float2(section.tileCount);
        const uint2 tile=(uint2)clamp(floor(section_uv*counts),0,counts-1);
        const float2 local=section_uv*counts-float2(tile);
        tile_span=section.span/counts;
        slice+=(tile.y*section.tileCount.x+tile.x)*3u;
        const HsTerrainPlaneMip color_mip=(HsTerrainPlaneMip)HsTerrainPlaneMips[slice];
        const HsTerrainPlaneMip base_mip=(HsTerrainPlaneMip)HsTerrainPlaneMips[slice+1u];
        const HsTerrainPlaneMip weight_mip=(HsTerrainPlaneMip)HsTerrainPlaneMips[slice+2u];
        const uint resident=max(max(color_mip.residentMinMip,base_mip.residentMinMip),detail_weight>0 ? weight_mip.residentMinMip : 0u);
        clamp_mips=float(resident)-float3(color_mip.firstMip,base_mip.firstMip,weight_mip.firstMip);
        uv=(apron+local*interior)/extent;
        gx=TerrainSectionLocal(dx.xz,section.rotation)/tile_span*interior/extent;
        gy=TerrainSectionLocal(dy.xz,section.rotation)/tile_span*interior/extent;
        const float2 tx=gx*extent,ty=gy*extent;
        const float xx=dot(tx,tx),xy=dot(tx,ty),yy=dot(ty,ty);
        const float major=sqrt(.5*(xx+yy+length(float2(xx-yy,2*xy))));
        const float minor=abs(tx.x*ty.y-tx.y*ty.x)/max(major,1e-12);
        const float footprint_mip=floor(log2(max(minor*.5,1.0)));
        const uint requested_mip=min(uint(footprint_mip),HS_TERRAIN_REQUEST_MIP_BITS-1u);
#if !defined(HS_LOCAL_PROBE_CAPTURE) && !defined(HS_TERRAIN_PAGE_BAKE)
        uint requested_bits=1u<<requested_mip;
        if(detail_weight>0) requested_bits|=requested_bits<<HS_TERRAIN_REQUEST_MIP_BITS;
        const uint request_index=slice/3u;
        if((HsTerrainMipRequests[request_index]&requested_bits)!=requested_bits)
            InterlockedOr(HsTerrainMipRequests[request_index],requested_bits);
#endif
        const float2 edge=min(uv,1-uv)*extent;
        const float parallax_tile=TerrainTileSize(3);
        float parallax_pixels;
        const float3 parallax=TerrainParallaxFootprint(dx.xz/parallax_tile,dy.xz/parallax_tile,parallax_tile,TerrainPageDepthRange,
            direction,distance_to_eye,HS_MATERIAL_POM_STEPS,parallax_pixels);
        pom_steps=TerrainParallaxSteps(parallax_pixels);
        pom_refinement=TerrainParallaxRefinement(parallax_pixels,pom_steps);
        ray=TerrainSectionLocal(parallax.xy*parallax_tile,section.rotation)/tile_span*interior/extent;
        pom_weight=parallax.z;
        // Include the residual ray and trilinear/anisotropic prefilter support.
        const float2 support=3*max(major,exp2(float(resident)))+abs(ray)*extent;
        // Section indices name the admitted draw; apron contains its own
        // material continuation beyond the receiver rectangle.
        // Texture quality selects stored mips without changing the source route.
        const float wanted_mip=max(float(color_mip.qualityMipPlusOne)-1.0,footprint_mip);
        supported=color_mip.qualityMipPlusOne!=0 && base_mip.qualityMipPlusOne!=0 && (detail_weight<=0 || weight_mip.qualityMipPlusOne!=0) &&
            float(resident)<=wanted_mip && minor>=2.0*(extent.x/4096.0) && all(edge>=support);
    }
    [branch] if(!supported)
        return EnvTerrain(gaussian,surface,normal,detail,height,histogram,environment_wrap,linear_clamp,
            world,dx,dy,mesh,section.seed,direction,distance_to_eye,
            gaussian_slot,surface_slot,normal_slot,detail_slot,height_slot,histogram_slot,authored_controls,meadowLocal,meadowWorldScale);
    const float2 start_uv=uv;
    uv=TerrainPageParallax(environment_wrap,uv,gx,gy,ray,pom_weight,slice+1u,clamp_mips.y,pom_steps,pom_refinement);
    const float4 color=TerrainPageSample(environment_wrap,slice,uv,gx,gy,clamp_mips.x);
    const float4 base=TerrainPageSample(environment_wrap,slice+1u,uv,gx,gy,clamp_mips.y);
    HsMaterialTerrainResult page=(HsMaterialTerrainResult)0;
    page.base_color=color.rgb;
    page.roughness=color.a;
    page.ao=base.b;
    page.normal=normalize(TerrainDecode(base.rg));
    page.detail=float3(0,0,1);
    [branch] if(detail_weight>0)
    {
        float4 weights=max(TerrainPageSample(environment_wrap,slice+2u,uv,gx,gy,clamp_mips.z),0);
        weights/=max(dot(weights,float4(1,1,1,1)),1e-5);
        const float2 local_offset=(uv-start_uv)*tile_span*(16.0/14.0);
        const float2 world_offset=local_offset.x*float2(section.rotation.x,-section.rotation.y)+local_offset.y*section.rotation.yx;
        page.detail=TerrainPageDetail(detail,environment_wrap,detail_slot,mesh==22u?MeadowSurfaceSeed:section.seed,world.xz+world_offset,
            dx.xz,dy.xz,weights,detail_weight);
    }
    return page;
}
#endif
#endif
