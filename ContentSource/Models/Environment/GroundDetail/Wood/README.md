# Weathered wood atlas source

`wood.blend` contains the `HS_PropWoodAuthor` scene: a 0.6 m plane, the four packed original maps, the material graph, and four packed 464×464 baked tiles. Open the scene to edit the material. This is a material authoring source, not a replacement cart or fence mesh.

The source is [Fine Grained Wood](https://polyhaven.com/a/fine_grained_wood), photographed by Rob Tuytel and published by Poly Haven under [CC0](https://creativecommons.org/publicdomain/zero/1.0/). `source.json` records source hashes and the exact palette transform. Original 2K files are packed in the blend; they are not required as external downloads when opening it.

The linear palette multiplier raises the source's dark wood to a warm, weathered palette while retaining spatial variation. It does not bake scene lighting or AO into the base color. Roughness, AO and the scanned normal retain their separate roles. The output normal is tangent-space OpenGL +Y.

To rebake in Blender, use the plane's existing 0–1 UV map, a 464×464 target, zero bake margin and Cycles. Bake the `WoodLinearPalette` output through Emission to an sRGB base-color target. Bake the source roughness and AO through Emission to separate Non-Color targets. Restore the Principled surface and bake its tangent normal to a Non-Color target. Save the four PNGs at the existing names, then update the hashes in `source.json`.

`tools/art/create_ground_detail_blender.py::atlas()` consumes these tiles for `fence_wood`. It flips normal green for the runtime's V-down UV convention and extends the edge padding into the `fence_wood` cell of `../atlas_regions.json`. The 2048×2048 atlas, other cells, material slots and runtime texture formats are unchanged. The other wood-end cell remains independently authored. A change to this shared cell affects existing cart, crate, barrel and fence surfaces that already use it.

The broken and split-rail fences use array layer 1, whose `meadow_additions_v004` atlas copies this wood cell from layer 0. Refresh that cell in all three layer-1 maps as well; changing layer 0 alone leaves these fences on the previous wood. `tools/art/create_meadow_additions_blender.py::atlas()` already starts from the current ground-detail atlas before applying its other material overrides. The current patch replaces only the wood cell on both layers. Refresh the matching OpenGL-normal/roughness preview maps and repack current GroundDetail v002 and MeadowProps v004 blend/GLB textures after atlas edits.
