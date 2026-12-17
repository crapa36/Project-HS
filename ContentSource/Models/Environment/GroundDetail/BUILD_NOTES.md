# Ground detail v001

Authored in Blender 5.2.2 LTS for Project HS. No downloaded assets or paid generation.

## Deliverables and runtime contract

- Seven archetypes, each with LOD0/LOD1/LOD2 at metre-scale ground pivots: flower_daisy, flower_buttercup, flower_violet, clover_patch, ground_leaves, twig_cluster, fence_short.
- Each archetype is one native source holding its three LODs, `ContentSource/Models/Environment/Meshes/<name>.hsmesh`.
- Native coordinates use the proper rotation (x,z,-y). Runtime UV V is flipped before tangent calculation; the resulting bitangent sign is retained.
- All triangles use material_index 0, renderer material ordinal 15, texture layer 0. One opaque ground_detail material uses three texture products.
- Petals, clover and dried leaves have thin closed shells with front/back/edge geometry. There are no rectangular alpha cards.
- Runtime atlas: 2048x2048 with 24-pixel edge dilation in each cell; `atlas_regions.json` is the only source of the cell layout. Basecolor is sRGB RGBA8, surface is linear RGBA8 with roughness R / AO G, normal is linear RGB8.
- Blender/FBX/GLB use a separate normal image with green flipped relative to the runtime V-down basis. Roughness export is the exact surface R channel. The canonical runtime surface map retains AO G.
- The original project bark source is reused only inside the new twig/lichen texture cells; its hash is recorded in atlas_regions.json. Other atlas cells are authored deterministically.

The shared `fence_wood` atlas cell was subsequently replaced with a Blender bake of Poly Haven's CC0 Fine Grained Wood. Its packed authoring source, separate maps and reproduction instructions are in `Wood/`. The original v001 authoring statement above describes the initial asset set; current wood provenance is recorded separately in `Wood/source.json`.

## Topology budget

| Archetype | LOD0 tris | LOD1 tris | LOD2 tris |
|---|---:|---:|---:|
| flower_daisy | 11144 | 4260 | 1050 |
| flower_buttercup | 7168 | 2880 | 738 |
| flower_violet | 7308 | 3360 | 936 |
| clover_patch | 5112 | 2160 | 672 |
| ground_leaves | 2040 | 748 | 264 |
| twig_cluster | 1510 | 520 | 162 |
| fence_short | 1248 | 336 | 128 |

Flower patches contain seven flowers at LOD0; these counts are per patch, not per flower. Fence bounds are 1.8m long and 0.75m high at every LOD.

## Reproduction

    python tools/art/rebuild_props.py --blender <blender.exe> --scan-cache <ph_cache_dir> ground-detail [--revision v002]

This runs `create_ground_detail_blender.py` stages `geometry`, `finish` (authors the atlas, assigns materials, writes the native JSON/material/manifest additions, exports FBX/GLB, saves the packed .blend and renders previews), `verify` (FBX/GLB round trips) and `register`, then every mesh and atlas post-process in order. Review `Build/art/GroundDetail/<revision>/preview/` afterwards. A fresh Scene remains preserved; only the task's new scene and collections are exported.
