#ifndef HS_GRASS_PLANT_ABI_HLSLI
#define HS_GRASS_PLANT_ABI_HLSLI

// The mesh cooker encodes and the vertex shaders decode, so both directions live here.
inline float GrassPlantStored(float metres) { return round(metres * 200.0f) + 1024.0f; }
inline float GrassPlantMetres(float stored) { return (stored - 1024.0f) / 200.0f; }

#define HS_LOD_MORPH_REACH 2.0f
inline float LodMorphStored(float metres) { return (metres / HS_LOD_MORPH_REACH + 1.0f) / 6.0f; }
inline float LodMorphMetres(float stored) { return (stored * 6.0f - 1.0f) * HS_LOD_MORPH_REACH; }

#endif
