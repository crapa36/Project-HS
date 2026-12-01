# DEV_STATE — AI continuity (2026-12-01)

AI-only. Remaining work and facts future work must respect; no completed-work history. Module map: `ARCHITECTURE.md`. Open requirements: `Docs/Project_HS_Revision_Directive_c705366_v5.md`, `Docs/Project_HS_Aggressive_Cleanup_Directive_29141eb.md`, `Docs/Project_HS_Code_Audit_07a42e7/` (Docs is local, gitignored). Visual cycle log: `Docs/visual_quality_iteration_ko.md`.

## Environment / verification
- Build/check with prefix `env -u NoDefaultCurrentDirectoryInExePath` (else DirectXTex CompileShaders.cmd fails).
- Fresh tree: configure via `tools/verify.ps1` (sets MSVC env); plain `tools/cmake.ps1 --preset` needs vcvars. After verify runs, restore `tools/cmake.ps1 --preset msvc-debug` (tests OFF).
- Gates: `verify.ps1 -Workflow verify-core` (6 tests); `-Workflow verify -Test <exact name>`. `rendering.cluster-retest`/`owned-view` take ~6–7 min alone and can hit the 600 s timeout under parallel ctest or external GPU load; rerun alone before calling it a failure.
- GPU smoke: `Build/msvc-debug/ProjectHS.exe --mute --smoke --smoke-render-lockstep --ticks=600 --gpu-validation` (rc 0).
- Capture: `ProjectHS.exe --mute --smoke --seed=1 --ticks=32 --resolution=1600x900 --preview-camera=yaw,pitch,dist@x,y,z --artifacts=<dir>` → `capture_tick_32.png`. Always `--mute`.
- Content-only edits rebuild through target `ProjectHS` (asset actions are deps).
- Determinism oracle (Tests/simulation_tests.cpp): 2376559905720995998.
- Perf: check external CPU/GPU load first; hold comparisons while a game (MapleStory, GF2_Exilium) runs. `--smoke` is Medium only. Ultra pass timings: `bin/hs_experiment.exe --spec=<json>` (offscreen_render; overrides graphics_preset ultra, capture_gpu_timings, smoke_render_lockstep, validation false, 1920x1080; build/content hash from a spec-less run's result.json); interleave A/B from snapshot copies; `--single-queue` separates real pass cost from async-overlap attribution.
- Commits: title only, author user only, no trailer.

## Contracts / key values
- 60 Hz gameplay; `FixedStepClock` drops ticks beyond 4-tick catch-up. Content fixed at startup; simulation/presentation cooked data stay separate.
- Feature binding ABI: each renderer feature owns `Content/Shaders/*_abi.hlsli`; native includes with `HS_*_NATIVE`; registered in CMake STATIC_INPUTS and RenderMaterialShader hash inputs. VSM metadata raw reads use `HS_VSM_OFFSET_*` (static_assert vs offsetof).
- Render graph: builder `compatible` validates access range and access/resource kind; `render_graph::Compile` validates shape, queue, versions, ranges, ordering only. `BarrierBatch` submits one call per boundary and merges a pass epilogue with the next prologue; a repeated resource flushes first, alias activations flush and stay separate. In-pass multi-resource UAV hazards use `RenderPassContext::UavBarriers({...})`; pass-final UAV barriers are left to graph exit transitions.
- Queues: serial-chain compute (VisibilityClear, DepthPyramid, VisibilityRetest, ClusterCurrentDepthRetest, VirtualShadow.Publish) and small per-frame uploads (scene/cluster page table/VSM snapshot/local shadow commands) record on Direct; Copy is for streamed geometry/texture data only.
- Runtime: `display_tick` computed once in `render_thread.cpp`, passed to VFX adapters.
- Lighting: sun 6000 lux, color (1,.88,.70), dir (-0.40,-0.59,-0.70136) in `environment_layout.hpp`; probes/static shadows rebake from it. Sky probe radiance_scale 2.495. Atmosphere in `ContentSource/Lighting/volumetrics.json`; `aerial_start_m = max(18, camera_distance)`.
- Camera max zoom 100% (28 m) in `characters.json`.
- Shadow PS (`ShadowPS`/`EnvironmentShadowPS`) must not call `EnvironmentLodClip`: the camera-distance LOD dither flickers shadow maps as the camera moves.
- `HsDeformGrass` takes `root_yaw` (instance xz, yaw): per-clump phase/rate and facing-to-wind response; all 4 callers (current+previous, raster+visibility) pass the same instance values.
- `place_detail` scales stumps/logs (8,17,24,25) 1.35x, hearth (22) 2x, sacks (16) 1.5x; level.json prop discs mirror these sizes/positions and must change together.
- Large props (stumps, logs, crates, barrels, sacks, baskets, haystacks, mossy rocks) come from the `site_props` table in environment_layout.cpp, composed per clearing in meadow_surface.json worn_ground (camps at hearths, logging, hay, supplies) plus deadfalls/lone props; level.json prop discs mirror it (logs: 3 discs along the axis). Regenerate both together, never one side.
- Bark texture array has 4 slices (0-2 tree species bark, 3 prop planks from `textures/mesh_plank_*`; count must match baked_materials.json, environment_texture_cooker.cpp, RenderTexturePackage kSpecs, renderer_environment.cpp). The G-buffer post block in project_hs.hlsl replaces the atlas `twig_bark` cell on stumps/logs (8,17,24,25) with slice 0 and the `fence_wood` cell on any GroundDetail prop with slice 3. Environment normal PNGs must be 8-bit RGB (cooker checks IHDR).
- Rock materials (`rock_*`) use a front-cull shadow PSO (back faces cast) to stop convex self-shadow acne; `environment_pipeline` must pick shadow PSOs from `environment_material_shadow_pipelines[material]` (opaque entries alias the shared opaque PSO).
- Path wet low spots (`TerrainGroundTraces`, no water body) stay roughness >= .45; lower reads as a grey sky mirror.
- Gameplay move: click goes straight if `SegmentClear2D`, else `player_navigation` flow waypoint (rebuilt per target cell); held right button (`move_steering`) steers at cursor with slide and falls back to the waypoint when slide progress < 50% of step. Forced moves ignore obstacles then `ProjectOutsideObstacles`. Arena tests go through `navigation.arena` (`ArenaCollisionCache`, occupancy grid only skips provably unreachable obstacles). Projectiles carry `launch_position` (not in checksum).
- VSM/local shadows: wind ground cover (`wind_capable`) casts into paged levels 0–1 only (GPU caster flag 128; CPU demand/root counts must mirror it). Near the clipmap center (`cascade_extents[0]/2`, enter 0.75×, 1 m move threshold) it is dynamic and sways; farther it joins the static layer drawn in rest pose. Local shadows keep wind ground cover static.
- VSM `CullPageCaster` must take per-lane `InterlockedAdd` slots: wave-contiguous slots reorder bank draw records and cost DynamicBank ~25%.
- Monster LOD: directional shadow consumers permit `kMonsterLodShadowFilterTexels` (2) texels per error pixel.
- Visibility G-buffer: VisibilityClear clears only visibility/face/counts; every surface pixel is written exactly once by `ClassifyScatterCS` (unclassified) or resolve (incl. rejection via `HsClearSurfacePixel`). `ClassifyCountCS` parks the variant in the R32_UINT metadata plane for scatter.
- Volumetric media: without hero volumes `VolumetricLightingCS` evaluates the medium in place; hero volumes still use the medium/phase volumes.
- Static visibility: 256-lane groups with per-wave ballot compaction (waves contiguous in SV_GroupIndex); LOD state only for visible instances, states older than one frame snap; shadow views pick the bucket directly.
- SSR closest-depth hierarchy: `ScreenReflectionDepthReduceCS` level 0 copies depth and folds levels 1-2 (no init pass); dispatches at levels 0,3,6,…. Pipelines: 0 reduce, 1 trace, 2 temporal, 3 spatial.
- VSM dynamic tile cache: `Residents.state` bit 2 (`ResidentDynamicOccupied`) marks dynamic-caster texels; CullCS reseeds a page's dynamic tile only on static redraw, dynamic draws this frame, or occupied last frame.
- Material sampler feedback: scene PS and surface resolve report one pixel per 4x4 block per frame (metadata `.w` = 1 + Bayer phase, 16 frames); masked visibility/shadow PS report every pixel; demand recency = frame_count + 16. Streamed geometry pages upload in their own Copy pass (GeometryStreamUpload).
- Visibility retest runs only the current-HZB test; static HZB test clamps edge-crossing bounds to the screen (newly revealed parts restored by the retest).
- DeferredPS: per-pixel prepared BSDF/IBL/sheen frames and single-basis SH were measured slower (+5% Lighting.Deferred) and reverted; keep inline evaluation unless re-measured.
- TAA keeps separate 3x3 neighborhood loads (reusing Catmull-Rom taps was slower).

## Open technical issues
- `simulation.combat` fails: "rock blocks player arrow behind it" (arrow passes a rock). Present before PR #6–#9; likely from the player-move/obstacle changes. Needs a fix.
- A12/A13: choose ordered vs shape-refraction translucency path (needs same-input optical + cost comparison), then delete the loser.
- A15: Visibility vs Compact frontend. Remaining diffs: ground_detail base color (19/14 px), bark mip at 35% zoom. Keep both until resolved.
- A16: residency — Low terrain alone exceeds 128 MiB cap; optional terrain detail must stream.
- T-01/T-02: terrain page/source route decision by measured quality.
- L-01: probe interpolation cannot separate thin walls; needs conservative geometry/material coverage before changing connection stencil.
- Focus-transition hitch: ~45–70 ms interval 3 frames after foreground; cause unknown.
- 500 diagnostic enemies: VirtualShadow.DynamicBank ~60 ms/frame at Ultra (per-enemy shadow raster cost).
- SDK: Main resize still recreates SDK presentation; HDR/SDK failure boundary unverified (needs hardware).
- A23/D21: product build-matrix reduction needs product decision.
- Audit leftovers: SkillDefinition aliases still cooked; write-only hashed PlayerState fields (needs oracle change); dynamic casters validated twice (local + VSM); SSR closure differs from DeferredPS; lowbias32/IGN copied ~8 passes; `ProductAssetId` duplicates Core FNV-1a (must stay identical).
- Visual open items: rock_mossy white faces, bank clod relief, leaf card repetition, grass wind and prop layout unverified in motion/gameplay.

## Next steps
- Texture AAA plan: plank slice 3 still uses the smooth fine_grained_wood scan; swap in a weathered plank CC0 scan (Poly Haven weathered_planks/wood_planks_grey 2K) via tools/art/tools/art/props/make_plank_textures.py. Next: rebake big rocks at 4K with real detail normals (rock_*_detail.png are flat), replace moss/jute/violet atlas cells, rebake grass/leaf cards from photo sources.
- Visual cycle 3 with parallel subagent comparisons per reference.
- Decide async compute layout from `--single-queue` A/B, then delete the flag (`RenderGraphBuilder::SetFoldComputeQueue`, play capture `-SingleQueue`).
- Perf hotspot (Debug present_performance, ultra 1080p, 200 diagnostic enemies, RTX 4080): GPU-bound ~39 ms/frame; `VirtualShadow.DynamicBank` ~21 ms (56% of pass sum, p10–p90 19–23 ms), translucency peel/composite ~5.4 ms total. DynamicBank contents (per-page static→dynamic seed, skinned monsters, wind ground cover levels 0–1) not yet split; split by A/B (enemy 0 vs 200, wind cover off) before optimizing.
- Perf candidates (unmeasured): fold BloomPS into ToneMapPS when no HDR post runs between; share one depth read for culling HZB and SSR closest-depth hierarchy.
