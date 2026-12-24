#ifndef HS_VFX_EMITTER_ABI_HLSLI
#define HS_VFX_EMITTER_ABI_HLSLI
// The emitter vocabulary, stated once for the CPU authoring code and the shaders.
// Order is identity: seeds mix the indices of motion and material, so append instead of inserting.

// Elements of one layer are drawn in mesh shader groups of this many, whichever emitters they belong to.
#define HS_VFX_BATCH_ELEMENTS 32
#define HS_VFX_DISPATCH_WIDTH 65535

// How the vertex shader places element i of an emitter from its seed and age. No particle state is stored.
#define HS_VFX_MOTIONS(X) \
    X(Burst)       /* motion = speed, cone half angle, drag, gravity */ \
    X(Gather)      /* loops; motion = swirl turns, axial flattening, cycle jitter, fade-in seconds */ \
    X(PathScatter) /* born as the head passes; motion = head speed, side speed, forward speed, full path length */ \
    X(PathRibbon)  /* strip from origin to end; motion = head speed, twist radians per metre, strand phase, cap length */ \
    X(Billboard)   /* motion = aspect along the axis (0: camera facing), reseed rate, scatter speed, spin */ \
    X(AxisPlane)   /* quad perpendicular to the axis; motion = travel speed, unused, unused, spin */ \
    X(Ground)      /* terrain-following grid of count = n * n cells; motion = width / length, then per material */ \
    X(GroundSpray) /* motion = speed, azimuth half angle, drag, lift speed */ \
    X(Rise)        /* loops along the axis from a disc; motion = speed, swirl radians per second, drag, spread speed */ \
    X(Fall)        /* drops from origin to the height of end, tilted along the axis; motion = loop seconds (0: once), release spread seconds */

// Draw order: what lies on the ground, then what occludes, then what glows.
#define HS_VFX_LAYERS(X) X(Scorch) X(GroundMark) X(Smoke) X(Solid) X(Flame) X(Halo) X(Light)

// How the pixel shader shades an element: X(name, layer). Each name has its VfxShade<name> function.
// The motion values y, z, w that a ground material reads stand beside it.
#define HS_VFX_MATERIALS(X) \
    X(Spark, Light) \
    X(Glow, Halo) \
    X(Plasma, Light) \
    X(Vapor, Solid) \
    X(Orb, Light) \
    X(Star, Light) \
    X(Ring, Light) \
    X(Spear, Light) \
    X(Arc, Light) \
    X(Flame, Flame) \
    X(Smoke, Smoke) \
    X(Shard, Solid) \
    X(GroundInflow, GroundMark) \
    X(GroundLane, GroundMark)   /* fade out, filled fraction */ \
    X(GroundRing, GroundMark)   /* sector half angle (0: closed) */ \
    X(GroundScorch, Scorch) \
    X(GroundZone, GroundMark)   /* filled fraction, sector half angle, inner ratio */ \
    X(GroundField, GroundMark)  /* flow speed, strength */ \
    X(GroundSigil, GroundMark)  /* teeth, spin */ \
    X(Column, Halo) \
    X(Glyph, Light)             /* names its symbol in end.x and stays upright */ \
    X(Slash, Light) \
    X(GroundRune, GroundMark)   /* star points, spin, drawn fraction (0: whole) */

#define HS_VFX_SYMBOLS(X) X(Cross) X(Chevron) X(Clock) X(Shield) X(Crown) X(Skull) X(Wings)

// One emitter as uploaded: X(type, name), 128 bytes without padding.
#define HS_VFX_EMITTER_FIELDS(X) \
    X(Float3, origin) X(Float, age) \
    X(Float3, axis) X(Float, lifetime) \
    X(Float3, end) X(Float, radius) \
    X(Float3, hot) X(Float, opacity) \
    X(Float3, cool) X(Float, intensity) \
    X(Float, size_start) X(Float, size_end) X(Float, stretch_seconds) X(Float, turbulence) \
    X(Float4, motion) \
    X(Motion, behavior) X(Material, material) X(Uint, count) X(Uint, seed)

#ifndef __cplusplus
#define HS_VFX_ENTRY(name) VfxMotion##name,
enum VfxMotion : uint { HS_VFX_MOTIONS(HS_VFX_ENTRY) };
#undef HS_VFX_ENTRY
#define HS_VFX_ENTRY(name, layer) VfxMaterial##name,
enum VfxMaterial : uint { HS_VFX_MATERIALS(HS_VFX_ENTRY) };
#undef HS_VFX_ENTRY
#define HS_VFX_ENTRY(name) VfxLayer##name,
enum VfxLayer : uint { HS_VFX_LAYERS(HS_VFX_ENTRY) };
#undef HS_VFX_ENTRY
#define HS_VFX_ENTRY(name) VfxSymbol##name,
enum VfxSymbol : uint { HS_VFX_SYMBOLS(HS_VFX_ENTRY) };
#undef HS_VFX_ENTRY

#define HS_VFX_HLSL_Float float
#define HS_VFX_HLSL_Float3 float3
#define HS_VFX_HLSL_Float4 float4
#define HS_VFX_HLSL_Uint uint
#define HS_VFX_HLSL_Motion uint
#define HS_VFX_HLSL_Material uint
#define HS_VFX_FIELD(type, name) HS_VFX_HLSL_##type name;
struct VfxEmitter
{
    HS_VFX_EMITTER_FIELDS(HS_VFX_FIELD)
};
#undef HS_VFX_FIELD
#endif
#endif
