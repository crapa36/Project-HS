# Rut bank relief author study

`rut_relief.blend` is the saved Blender MCP study for the reference-5 bank change. It contains the `HS_RutQualityStudy` scene, the exact runtime-source crops before and after generation, the provisional candidate meshes and embedded candidate expressions. It is a Blender library snapshot: when opening it directly, select `HS_RutQualityStudy` from the scene selector. The opening empty scene is not the author scene.

- `GEO-RutBefore` / `GEO-WaterBefore`: original runtime-source geometry.
- `GEO-RutCooked` / `GEO-WaterCooked`: accepted regenerated runtime-source geometry. The pair is offset +7m on Blender X for comparison only.
- `GEO-RutCandidate`: rejected pulse candidate, hidden; it made a zipper-like row of bumps.
- `GEO-RutCandidateNoise`: provisional subdivided study, hidden; the cooked pair is the accepted mesh evidence.

The crop covers engine X [-6.4,-0.1] and Z [-10.1,-3.9] metres. Its Blender coordinates are `(engine.x+3.2, -engine.z-7, engine.y+1)`. These display translations do not change game placement. Native normals are transformed consistently.

The authoritative whole-terrain inputs remain `ContentSource/Models/Environment/meadow_surface.json` and `tools/art/meadow/generate_surface.py`. The generator's `bank_noise`/`ridge` functions use roughly 15cm smooth cells modulated at roughly 36cm, within the original radial support. It emits the matching C++ and HLSL contact expressions, three ground LODs, and water clipped to the actual ground mesh. The embedded prototype expressions are authoring evidence; use the current generator for production output.

After an accepted shape edit, run the existing generator with the project's Python environment (NumPy/Pillow), then build the Debug game. Preserve basin centers, dimensions, depth and fill values. Derived water levels and boundaries must be regenerated with the same height field. Do not edit the generated runtime headers or cooked packages independently.

The accepted source has 101098 / 97426 / 95694 ground triangles and 3370 water triangles per water LOD. Comparison captures, the preserved pre-change sources, and the generation contract are under `Build/msvc-debug/Artifacts/visual-quality-cycle/ref05`. The latest native comparison is documented in `Docs/visual_quality_iteration_ko.md`.

This file is the intact saved MCP study, copied into the author-source directory after Blender crashed while writing a reduced scene library. Geometry was authored and inspected through Blender MCP; the recovery copy makes no geometry changes.
