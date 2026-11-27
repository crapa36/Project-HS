# Meadow lighting inputs

Edit [local_probes.json](local_probes.json) to change reflection probe positions,
capture bounds, the irradiance grid or offline convergence settings. The game
build cooks a layout-only SPB2 package and bakes it with the static scene.
The game reads the baked package from the selected content at startup.

- Reflection records define the capture position, influence box, projection box
  and finite capture distance. Diffuse grid nodes capture cosine-convolved
  irradiance independently of the reflection probes.
- The bake captures static surfaces and sky in scene-linear Rec709. Diffuse
  passes capture the grid nodes. The first pass supplies the first-hit distances
  used for visibility masks. Later passes reuse those masks and the previous
  pass's irradiance. After convergence the baker captures the reflection probes
  and filters their GGX mips. The final package stores radiance, GGX mips, diffuse
  SH coefficients and grid-cell metadata.
- Changes to the environment, capture materials, light or static placement
  invalidate the bake. The layout producer uses the cooked arena layout and
  material dependencies. The native bake also qualifies the actual instances,
  light and capture shader products. See [package types](../../Source/RenderData/Public/hs/render_data/scene_probe.hpp)
  and [capture input selection](../../Source/RenderData/Public/hs/render_data/scene_probe_revision.hpp).

[default_probe.json](default_probe.json) supplies the sky and global environment
lighting. Its RGBE source derives from the Poly Haven panorama documented in
[the source record](kloofendal_48d_meadow_1k.source.json). The original solar peak
was removed. The authored directional light supplies direct sunlight.
[volumetrics.json](volumetrics.json) controls the atmosphere rendered over the
scene at runtime.
