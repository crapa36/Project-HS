# DEV_STATE — AI continuity (2026-11-29)

AI-only. Terse facts; replace stale lines, no history. Module map: `ARCHITECTURE.md`. Open requirements: `Docs/Project_HS_Revision_Directive_c705366_v5.md`, `Docs/Project_HS_Aggressive_Cleanup_Directive_29141eb.md`, `Docs/Project_HS_Code_Audit_07a42e7/` (Docs is local, gitignored). Visual cycle log: `Docs/visual_quality_iteration_ko.md`.

## Environment / verification
- Build/check with prefix `env -u NoDefaultCurrentDirectoryInExePath` (else DirectXTex CompileShaders.cmd fails).
- Fresh tree: configure via `tools/verify.ps1` (sets MSVC env); plain `tools/cmake.ps1 --preset` needs vcvars. After verify runs, restore `tools/cmake.ps1 --preset msvc-debug` (tests OFF).
- Gates: `verify.ps1 -Workflow verify-core` (6 tests); `-Workflow verify -Test <exact name>` (e.g. `rendering.graph-range-validation`, `rendering.multi-queue-graph`, `rendering.owned-view`, `rendering.residency-streaming-gpu`, `runtime.integration`).
- GPU smoke: `Build/msvc-debug/ProjectHS.exe --mute --smoke --smoke-render-lockstep --ticks=600 --gpu-validation` (rc 0).
- Capture: `ProjectHS.exe --mute --smoke --seed=1 --ticks=32 --resolution=1600x900 --preview-camera=yaw,pitch,dist@x,y,z --artifacts=<dir>` → `capture_tick_32.png`. Always `--mute`.
- Content-only edits rebuild through target `ProjectHS` (asset actions are deps).
- Determinism oracle (Tests/simulation_tests.cpp): 2376559905720995998.
- Perf comparisons: check external CPU/GPU load first; skip if a game (e.g. MapleStory) runs.
- Commits: title only, author user only, no trailer.

## Contracts / key values
- 60 Hz gameplay; `FixedStepClock` drops ticks beyond 4-tick catch-up.
- Feature binding ABI: each renderer feature owns `Content/Shaders/*_abi.hlsli` (AO, UI, SSR, volumetrics, decal, local shadow, SDK presentation, subsurface, adaptive shading, lighting probe, local probe, HDR post, reconstruction guides, virtual shadow, layered translucency, HLOD). Native includes with `HS_*_NATIVE`; registered in CMake STATIC_INPUTS and RenderMaterialShader hash inputs. VSM metadata raw reads use `HS_VSM_OFFSET_*` (static_assert vs offsetof).
- Render graph: builder `compatible` validates access range and access/resource kind; `render_graph::Compile` validates declaration shape, queue, versions, ranges, ordering only.
- Runtime: `display_tick` computed once in `render_thread.cpp`, passed to VFX adapters.
- Lighting: sun `kEnvironmentSunIlluminanceLux` = 6000, color (1,.88,.70), dir (-0.40,-0.59,-0.70136) in `environment_layout.hpp`; probes/static shadows rebake from it. Sky probe `default_probe.json` radiance_scale 2.495.
- Atmosphere (`ContentSource/Lighting/volumetrics.json`): arena.atmosphere extinction 0.0006/m, scattering (0.00027,0.00039,0.00054); north_haze 0.015/m (out of main views). Aerial sigma 0.0014; `aerial_start_m = max(18, camera_distance)` drives froxel fog fade 0.8–1.0×.
- Foliage: leaf normals bent 65% toward crown ellipsoid at cook (`environment_mesh_cooker.cpp` CanopyGrid::BendNormal). Grass and leaves share greenness thin transmission (0.30) in DeferredPS.
- Water: FFT ripple normal (`tools/art/meadow/water_ripple_normal.py`); roughness .11, tint (.82,.78,.70), absorption (10,16,28)/m, specular capped 0.6× background luma. `HsApplyWetSurface` shared by DeferredPS/SSR.
- Camera max zoom 100% (28 m) in `characters.json`.
- Gameplay: move commands go straight and slide (`MoveDisc2D`), no player NavigationGrid; forced moves ignore obstacles then `ProjectOutsideObstacles`; no attack uses obstacle LOS; `CancelPendingBasicAttack()` on pre-release locomotion; projectiles carry `launch_position` (not in checksum), presentation clamps flight to ±0.4 m of launch ground; delayed third arrow does not advance `basic_sequence`.
- VSM/local shadows: wind ground cover (Grass, GroundDetail wind variants; `wind_capable`) casts into paged levels 0–1 only, never the coarse level or fixed root (`VirtualShadowFineLevelsOnly`, GPU caster flag 128; CPU demand/root counts mirror it). Within `cascade_extents[0]/2` of the clipmap center (enter at 0.75×, 1 m move threshold) it is `wind` (dynamic, sways); farther it joins the static layer. Shadow VS draws static-layer (record layer 0) grass and canopy in the rest pose (`restPose`).
- Monster LOD: directional shadow consumers (CSM/VSM windows and fallbacks) permit `kMonsterLodShadowFilterTexels` (2) texels per error pixel, so VSM L0 (≈0.8 cm texel) no longer forces camera LOD0. Local light shadows unchanged.
- Local shadows: immutable wind ground cover is always static (rest pose, cached faces); VSM near/far `wind` toggles do not dirty local faces.
- Terrain POM: linear-search steps = clamp(ceil(parallax pixels), 4, quality max) per layer (`TerrainParallaxSteps`), on both source and page paths; binary refinement stops once the bracket (pixels/steps) reaches 1/4 px, clamped to [1, quality refinement max] (`TerrainParallaxRefinement`).
- Terrain sampler feedback: only the active layer with the largest tile (finest gradient) writes feedback; Consume keeps a whole-texture minimum.
- Render graph: pass barriers go out through `BarrierBatch`, one `Barrier`/`ResourceBarrier` call per boundary. A pass's epilogue merges with the next pass's prologue on the same list (flushed early for external finish, timestamp resolve, list end). A repeated resource flushes first; texture UAV global barriers merge; alias activations flush and stay separate.
- Culling HZB: `DepthPyramidReduceCS` writes up to 4 levels per dispatch (groupshared 8x8 fold; out-of-range threads hold clamped values), and the first dispatch also copies level 0 from depth (no init pass), so a build is ceil(levels/4) dispatches instead of one dispatch and UAV barrier per level.
- Dev A/B: `--single-queue` (play capture `-SingleQueue`) folds graph Compute passes onto Direct at `AddPass` (`RenderGraphBuilder::SetFoldComputeQueue`), to measure the async compute hop cost. Development builds only. Temporary: remove after the A/B decides the queue layout (AGENTS: no permanent before/after tools).
- Visibility G-buffer clear: `ClearVisibilityCS` clears only visibility/face/counts. `ClassifyScatterCS` zeroes surface planes for unclassified in-bounds pixels; `HsSurfaceResolveImpl` zeroes them on every rejection return (`HsClearSurfacePixel`). Every pixel is written exactly once per frame by scatter or resolve.
- Material classification: `ClassifyCountCS` stores each in-bounds pixel's variant (sentinel `0xffffffff` if unclassified) in the R32_UINT metadata plane; `ClassifyScatterCS` reads it back instead of reclassifying (no record/geometry/vertex loads). Metadata is rewritten by scatter or resolve before any reader.
- Volumetric media: without hero volumes `VolumetricLightingCS` evaluates `VmEvaluateMedium` in place and density dispatches one z group (slice-0 column depth only); with heroes, density/hero still write medium/phase volumes for lighting to load.
- Static visibility (`static_visibility.hlsl`): 256-lane groups, ordered compaction via per-wave ballots into 8-word masks (waves assumed contiguous in SV_GroupIndex). LOD-family path evaluates LOD state only for frustum/HLOD-visible instances; a state older than the previous frame (`LodClock.x - temporal.y > 1`) snaps to the desired cut and keeps history only if it re-enters on its settled cut. Shadow views (1-3) pick the LOD bucket directly (distance-independent error), no LodStates traffic or crossfade.
- Small per-frame uploads (scene Upload without geometry streams, ClusterPageUpload without page streams, VSM SnapshotUpload, LocalShadow.UploadCommands) run on Direct; Copy queue is for streamed geometry/texture data. Streamed texture tiles map with one `UpdateTileMappings` per heap backing plus one NULL-range call for unmaps. Cluster page table copies only when a frame slot's last submitted snapshot differs (`page_table_current`).
- Serial-chain compute passes record on Direct: VisibilityClear (25), DepthPyramid (18), VisibilityRetest (19), ClusterCurrentDepthRetest (53), VirtualShadow.Publish (154). Async Compute stays for particles, skin cache, visibility, cluster cut, VSM feedback/cull chain, FinalDepthPyramid, HLOD, overlap AO.
- In-pass multi-resource UAV hazards use `RenderPassContext::UavBarriers({...})` (one batched call); pass-final UAV barriers are left to graph exit transitions.
- Content fixed at startup; no runtime reload. Simulation/presentation cooked data stay separate.

## Open technical issues
- A12/A13: choose ordered vs shape-refraction translucency path (needs same-input optical + cost comparison), then delete the loser.
- A15: Visibility vs Compact frontend. Depth/material match; remaining diffs: ground_detail base color (19/14 px), bark mip at 35% zoom (Compact 2 vs Visibility 3). Keep both until resolved.
- A16: residency — Low terrain alone exceeds 128 MiB cap; optional terrain detail must stream.
- T-01/T-02: terrain page/source route decision by measured quality.
- L-01: probe interpolation cannot separate thin walls; needs conservative geometry/material coverage before changing connection stencil.
- Focus-transition hitch: ~45–70 ms interval 3 frames after foreground; cause unknown (compare focus history + pass + Present intervals, Debug 1080p Ultra, 200 enemies).
- SDK: Main resize still recreates SDK presentation; HDR/SDK failure boundary unverified (needs hardware).
- A23/D21: product build-matrix reduction needs product decision.
- Audit leftovers: SkillDefinition aliases still cooked; write-only hashed PlayerState fields (needs oracle change); dynamic casters validated twice (local + VSM); SSR closure differs from DeferredPS; lowbias32/IGN copied ~8 passes; `ProductAssetId` duplicates Core FNV-1a (must stay identical).
- Visual cycle 2 batch applied (refs 01–08): water specular cap on direct sun only; wet darkening lerp(1.35,.35,exposed), film in cavities (height<.36–.46) roughness .42; dry road tint (1.34,1.24,1.10); bank gravel .18–.62; foliage transmission (0.78,1.00,0.46); grass blade AO to .45 at root; turf tint .30; shadow LOD rock 0 / others 1; SDR tonemap 40% luminance-ACES blend; birch base UV remapped to dark band. Open: birch/trunk root geometry (Blender), rock_mossy white faces, bank clod relief, leaf card repetition, motion stability.

## Next steps
- Next visual pass: start cycle 3 with parallel subagent comparisons per reference.
- Perf work only when external load is clear.
- Props: stump_roots(8), fallen_log(17), log_fresh(24), log_rotten(25) placed at 2× in `place_detail`; level.json collision doubled (stumps r .56; logs two end discs at 2× offset r .48 + center disc). 183/192 obstacles.
- Birch: cone trunks came from cluster hierarchy simplification collapsing thin stems; birch_field (like haystack) skips the hierarchy and uses authored LODs. Branch UVs use the bark cell brown band.
- Player move: click = straight if SegmentClear2D else `player_navigation` flow waypoint (rebuilt per target cell, player radius clearance); held right button (`PlayerState::move_steering`) steers straight at cursor with slide, switches to the flow waypoint when slide progress < 50% of step.
- Perf pass-structure candidates (unmeasured): fold BloomPS into ToneMapPS when no HDR post runs between; share one depth read for culling HZB and SSR closest-depth hierarchy. Decide async compute layout from the `--single-queue` A/B, then delete the flag.
- Fallen logs (17/24/25) repeat the bark cell 3× in-cell in EnvironmentMaterialContext. Spent fire (22) placed 2× (collision .9, ash ring radius ×2 in material_terrain), sacks (16) 1.5×.
- Birch look (variant 27): stems split into a V at cook source (components offset ±(0.12+0.075·y) m in environment_meshes.json; level.json radius .5). DeferredPS post block draws procedural lenticel dashes on bark (world height rows 7 cm, fade by world footprint) over chalk paper; leaves get per-cell shade/yellowing and rim darkening. Visibility resolve forces HsResolveWorld|WorldGradients for variant 27.
