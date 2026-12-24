# SlimeFamily source assets

`author_slime_family.py` rebuilds every mesh, clip and texture of the family, plus `SlimeFamily.blend`:

```powershell
blender -b --factory-startup -P author_slime_family.py
```

Add `-- --preview <png>` to render a studio sheet. Edit the script, not the exported files. `SPECIES` holds the per-species colors, body profile, eyes and mouth.

The three enemies share one 9-bone rig. The gel projectile uses a single root.

## Mesh density

Vertices follow curvature. `curve_knots` drops points on straight runs and keeps the ones on bends, within `BODY_TOLERANCE` and `PROP_TOLERANCE`. `BODY_TURNS` sets how many vertices go around the body at each radius. Body and leaf normals come from the smooth shape, so tighten these values only if the outline looks angular at the game camera.

## Texture atlas

- `u 0-0.5`, `v 0.25-1`: jelly body. BaseColor alpha below 0.98 selects the translucent pass.
- `u 0-0.5`, `v 0-0.25`: leaf, stem, petals and flower centre.
- `u 0.5-1`: face in four rows: neutral, blink, attack, dead. `HsSlimeFaceRowOffset` in `Content/Shaders/project_scene_geometry.hlsli` picks the row, so keep both in step.

Normal alpha stores roughness. The runtime flips the sampled tangent normal Y channel.

## Cooker rules

- Frame 0 of each clip must be the neutral pose, because the cooker takes the bind pose from the exported frame.
- Put lunges on `body_center`. The cooker strips horizontal motion from the root bone.
- Alpha byte 173 is an exact anchor for the BC7 cooker, so soft edges must avoid it.
