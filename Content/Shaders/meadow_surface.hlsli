#ifndef HS_MEADOW_SURFACE
#define HS_MEADOW_SURFACE
static const uint MeadowSurfaceSeed=41703u;
static const float4 TerrainSourceMetersPerTile=float4(1.3,2,2,3);
static const float4 TerrainSourceHeightScale=float4(0.05,0.016,0.022,0.031);
static const uint TerrainSourceTextureEdge=4096u;
static const float MeadowLandscapeHalfExtent=76.0;
static const uint MeadowColdHearthCount=2u;
static const float3 MeadowColdHearths[MeadowColdHearthCount]={float3(-6.85,3.25,0.79),float3(-23.8,-20.2,0.79)};
static const float4 MeadowWornGrounds[8]={
 {-6.85, 3.25, 0.5, 0.57},
 {-9, 4.6, 0.72, 0.83},
 {-23.8, -20.2, 0.44, 0.55},
 {-21.9, -18.65, 0.78, 0.82},
 {21.7, -20.5, 0.54, 0.7},
 {-29.7, 23.6, 0.51, 0.62},
 {11, -42.7, 0.65, 0.72},
 {34.85, -11.05, 0.6, 0.58},
};
float MeadowWornGroundCoverage(float2 p,float edge){
 float across=p.x-sin(p.y*.085)*6.5;
 float distance=abs(across)-1.35;
 if(across>0){
  float trail=abs(p.y-(.5*p.x+1.05*sin(.13*p.x)));
  distance=min(distance,.90*trail+.34);
 }
 float limit=max(2.3,1.92-edge+.27),limit_sq=limit*limit,nearest_sq=limit_sq;
 [unroll]for(uint i=0;i<8;++i){float2 d=(p-MeadowWornGrounds[i].xy)*MeadowWornGrounds[i].zw;float d2=dot(d,d);if(d2<nearest_sq)nearest_sq=d2;}
 if(nearest_sq<limit_sq)distance=min(distance,sqrt(nearest_sq)+.16*sin(2.95*p.x+1.27*p.y)+.11*sin(3.2*p.y-.9*p.x));
 return 1-smoothstep(.95,1.92,distance+edge);
}
float MeadowCartWear(float2 p){
 if(any(abs(p)>12))return 0.0;
 const float wave=sin(p.y*.085),center=wave*6.5;
 const float half_axle=.82*sqrt(1+.5525*.5525*(1-wave*wave));
 const float a=abs(abs(p.x-center)-half_axle);
 return saturate(1-a/.35);
}
float MeadowWalkWear(float2 p){if(any(abs(p)>12))return 0;return .5*smoothstep(-7,-5,p.y)*(1-smoothstep(-1,1,p.y))*saturate(1-abs(p.x-(sin(p.y*.085)*6.5-1.85))/.7);}
#endif
