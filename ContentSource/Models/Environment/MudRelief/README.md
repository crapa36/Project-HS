# Mud relief source

`mud_relief.blend` contains the author mesh, selected-to-active receiver and packed original Brown Mud height/base-normal inputs. Poly Haven Brown Mud is CC0: https://polyhaven.com/a/brown_mud. The existing graded albedo remains linked to the project texture. This asset does not add scene props or change their placement.

The 1.3 m tile uses the original 4096² height. Additional relief is `0.06 * (periodic Gaussian(height, sigma=64 pixels) - mean)`. The author mesh contains 313,600 quads, including a repeated border. The original 16 mm height and added relief occupy -24.108 to 20.483 mm; the exported 16-bit height encodes this using a 50 mm range around 0.5.

The packed macro normal was baked in Blender with tangent-space +X/+Y/+Z, a 60 mm cage, and a 120 mm ray distance. Add its surface gradient to the original base-normal gradient and normalize. Decode the original RG normal with positive `sqrt(1-dot(xy,xy))`; its stored blue channel is not the runtime Z component. Keep the separate fine-detail normal unchanged. The final textures retain 4096² resolution and the existing runtime layer/channel count.

Runtime outputs are `ContentSource/Textures/Environment/textures/terrain_ground_dirt_normal.png` and `terrain_ground_dirt_height.png`. The corresponding material descriptor uses `height_scale_m: 0.05`. After editing these source maps, run `tools/art/meadow/generate_surface.py` to synchronize the contact field, water levels, mesh LODs and generated shader constants, then build the Debug game.

The Blender scene custom properties record the scale and recipe. The author file is self-contained for the source height, normals and bake result; it uses no files in Build. Game comparison and evidence are recorded in `Docs/visual_quality_iteration_ko.md`.
