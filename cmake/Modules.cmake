add_library(
    hs_core STATIC
    Source/Core/Private/cooked_format.cpp
    Source/Core/Private/fixed_step_clock.cpp
    Source/Core/Private/graphics_settings.cpp
    Source/Core/Private/sha256.cpp
    Source/Core/Private/shipped_content_owner.cpp
    Source/Core/Private/process_info.cpp
)
target_include_directories(hs_core PUBLIC Source/Core/Public)
if(WIN32)
    target_link_libraries(hs_core PRIVATE psapi bcrypt)
endif()
target_compile_definitions(hs_core PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
hs_configure_target(hs_core)

add_library(hs_render_data_values STATIC Source/RenderData/Private/render_snapshot.cpp)
target_include_directories(hs_render_data_values PUBLIC Source/RenderData/Public)
target_link_libraries(hs_render_data_values PUBLIC hs_core)
hs_configure_target(hs_render_data_values)

add_library(
    hs_jobs STATIC
    Source/Jobs/Private/task_system.cpp
)
target_include_directories(hs_jobs PUBLIC Source/Jobs/Public)
target_link_libraries(hs_jobs PUBLIC hs_core PRIVATE Taskflow::Taskflow)
target_compile_definitions(hs_jobs PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX
    $<$<NOT:$<CONFIG:Release>>:HS_DEVELOPMENT_TOOLS=1>)
hs_configure_target(hs_jobs)

add_library(hs_game_domain INTERFACE)
target_include_directories(hs_game_domain INTERFACE Source/GameDomain/Public)
target_link_libraries(hs_game_domain INTERFACE hs_core)
target_compile_features(hs_game_domain INTERFACE cxx_std_23)

add_library(hs_environment_layout STATIC
    Source/Presentation/Private/environment_layout.cpp
    Source/Presentation/Private/meadow_surface.cpp)
target_include_directories(hs_environment_layout PUBLIC Source/Presentation/Public)
target_link_libraries(hs_environment_layout PUBLIC hs_core $<COMPILE_ONLY:hs_game_domain> hs_render_data_values)
hs_configure_target(hs_environment_layout)

add_library(
    hs_presentation STATIC
    Source/Presentation/Private/presentation_event_projector.cpp
    Source/Presentation/Private/environment_projector.cpp
    Source/Presentation/Private/snapshot_projector.cpp
    Source/Presentation/Private/ui_interaction.cpp
    Source/Presentation/Private/ui_projector.cpp
    Source/Presentation/Private/snapshot_exchange.cpp
)
target_include_directories(hs_presentation PUBLIC Source/Presentation/Public)
target_link_libraries(hs_presentation PUBLIC hs_core hs_game_domain hs_environment_layout hs_render_data_values)
hs_configure_target(hs_presentation)

add_library(hs_presentation_io STATIC EXCLUDE_FROM_ALL Source/Presentation/Private/presentation_catalog.cpp)
target_include_directories(hs_presentation_io PUBLIC Source/Presentation/Public)
target_link_libraries(hs_presentation_io PUBLIC hs_core hs_game_domain hs_render_data_values)
hs_configure_target(hs_presentation_io)

add_library(
    hs_game_rules STATIC
    Source/GameRules/Private/simulation_rules.cpp
)
target_include_directories(hs_game_rules PUBLIC Source/GameRules/Public)
target_link_libraries(hs_game_rules PUBLIC hs_core hs_game_domain)
hs_configure_target(hs_game_rules)
add_library(hs_game_rules_io STATIC EXCLUDE_FROM_ALL Source/GameRules/Private/simulation_rules_io.cpp)
target_link_libraries(hs_game_rules_io PUBLIC hs_game_rules)
hs_configure_target(hs_game_rules_io)

add_library(
    hs_gameplay STATIC
    Source/Gameplay/Private/game_simulation.cpp
    Source/Gameplay/Private/simulation_combat.cpp
    Source/Gameplay/Private/simulation_combat_cast.cpp
    Source/Gameplay/Private/simulation_combat_movement.cpp
    Source/Gameplay/Private/simulation_combat_collision.cpp
    Source/Gameplay/Private/simulation_combat_areas.cpp
    Source/Gameplay/Private/simulation_combat_skills.cpp
    Source/Gameplay/Private/simulation_combat_damage.cpp
    Source/Gameplay/Private/simulation_combat_rules.cpp
    Source/Gameplay/Private/simulation_progression.cpp
    Source/Gameplay/Private/simulation_spawn.cpp
    Source/Gameplay/Private/simulation_enemy_ai.cpp
    Source/Gameplay/Private/simulation_checksum.cpp
    Source/Gameplay/Private/simulation_tick.cpp
)
target_include_directories(hs_gameplay PUBLIC Source/Gameplay/Public)
target_link_libraries(hs_gameplay PUBLIC hs_core hs_game_domain hs_game_rules)
target_compile_definitions(hs_gameplay PRIVATE $<$<NOT:$<CONFIG:Release>>:HS_DEVELOPMENT_TOOLS=1>)
if(MSVC)
    target_compile_options(hs_gameplay PRIVATE /fp:strict)
elseif(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(hs_gameplay PRIVATE -fno-fast-math -ffp-contract=off -frounding-math)
endif()
hs_configure_target(hs_gameplay)

if(HS_BUILD_RUNTIME OR HS_BUILD_CONTENT_TOOLS)
add_library(hs_generation_lock STATIC EXCLUDE_FROM_ALL
    Source/AssetManifest/Private/generation_lock.cpp)
target_include_directories(hs_generation_lock PUBLIC Source/AssetManifest/Public)
hs_configure_target(hs_generation_lock)

add_library(hs_asset_manifest STATIC EXCLUDE_FROM_ALL
    Source/AssetManifest/Private/selected_generation.cpp)
target_include_directories(hs_asset_manifest PUBLIC Source/AssetManifest/Public)
target_link_libraries(hs_asset_manifest PUBLIC hs_core hs_generation_lock PRIVATE nlohmann_json::nlohmann_json)
hs_configure_target(hs_asset_manifest)
endif()

add_library(hs_runtime_contracts INTERFACE)
target_include_directories(hs_runtime_contracts INTERFACE Source/Runtime/Public Source/RendererD3D12/Public)
target_link_libraries(hs_runtime_contracts INTERFACE hs_core hs_game_domain hs_render_data_values)

if(HS_BUILD_RUNTIME OR HS_BUILD_CONTENT_TOOLS)
add_library(hs_audio_image_io STATIC EXCLUDE_FROM_ALL Source/Runtime/Private/audio_image_io.cpp)
target_link_libraries(hs_audio_image_io PUBLIC hs_runtime_contracts)
hs_configure_target(hs_audio_image_io)
endif()

if(HS_BUILD_RUNTIME OR HS_BUILD_CONTENT_TOOLS)
add_library(hs_vfx_image_io STATIC EXCLUDE_FROM_ALL Source/Runtime/Private/vfx_image_io.cpp)
target_link_libraries(hs_vfx_image_io PUBLIC hs_runtime_contracts)
hs_configure_target(hs_vfx_image_io)
endif()

if(HS_BUILD_RUNTIME OR HS_BUILD_CONTENT_TOOLS)
add_library(hs_meshoptimizer_codec STATIC ThirdParty/meshoptimizer/src/vertexcodec.cpp)
target_include_directories(hs_meshoptimizer_codec PUBLIC ThirdParty/meshoptimizer/src)
hs_configure_target(hs_meshoptimizer_codec)
if(MSVC)
    set_property(TARGET hs_meshoptimizer_codec PROPERTY MSVC_RUNTIME_CHECKS "")
    target_compile_options(hs_meshoptimizer_codec PRIVATE "$<$<CONFIG:Debug>:/O2;/Ob2>")
endif()
add_library(hs_render_data_package STATIC Source/RenderData/Private/render_asset_format.cpp)
target_include_directories(hs_render_data_package PUBLIC Source/RenderData/Public)
target_link_libraries(hs_render_data_package PUBLIC hs_core)
hs_configure_target(hs_render_data_package)
add_library(hs_render_data_material STATIC
    Source/RenderData/Private/material_schema.cpp
    Source/RenderData/Private/material_sidecar.cpp)
target_link_libraries(hs_render_data_material PUBLIC hs_render_data_package)
hs_configure_target(hs_render_data_material)
add_library(hs_render_data_texture STATIC
    Source/RenderData/Private/texture_package.cpp
    Source/RenderData/Private/volume_texture_package.cpp)
target_link_libraries(hs_render_data_texture PUBLIC hs_render_data_package)
hs_configure_target(hs_render_data_texture)
add_library(hs_render_data STATIC
    Source/RenderData/Private/material_descriptor.cpp
    Source/RenderData/Private/render_revision.cpp
    Source/RenderData/Private/geometry_hierarchy.cpp
    Source/RenderData/Private/scene_hlod.cpp
    Source/RenderData/Private/scene_probe.cpp
    Source/RenderData/Private/static_shadow.cpp
    Source/RenderData/Private/volumetric_medium.cpp
    Source/RenderData/Private/quality_profiles.cpp
    Source/RenderData/Private/character_animation_extension.cpp
    Source/RenderData/Private/character_package.cpp
    Source/RenderData/Private/geometry_package.cpp
    Source/RenderData/Private/lighting_probe.cpp)
target_include_directories(hs_render_data PUBLIC Source/RenderData/Public)
target_link_libraries(hs_render_data PUBLIC hs_core hs_render_data_values
    hs_render_data_package hs_render_data_material hs_render_data_texture)
target_link_libraries(hs_render_data PRIVATE hs_meshoptimizer_codec)
hs_configure_target(hs_render_data)
add_library(hs_renderer_catalog_io STATIC EXCLUDE_FROM_ALL
    Source/RenderData/Private/renderer_catalog.cpp
    Source/RenderData/Private/character_descriptor.cpp)
target_link_libraries(hs_renderer_catalog_io PUBLIC hs_render_data)
hs_configure_target(hs_renderer_catalog_io)
add_library(hs_terrain_surface STATIC Source/RenderData/Private/terrain_surface.cpp)
target_link_libraries(hs_terrain_surface PUBLIC hs_render_data)
hs_configure_target(hs_terrain_surface)
add_library(hs_probe_grid_bake STATIC EXCLUDE_FROM_ALL Source/RenderData/Private/scene_probe_grid_bake.cpp)
target_link_libraries(hs_probe_grid_bake PUBLIC hs_render_data)
hs_configure_target(hs_probe_grid_bake)
endif()

if(HS_BUILD_CONTENT_TOOLS)
add_library(hs_material_compiler STATIC Source/RenderData/Private/material_ir.cpp)
target_link_libraries(hs_material_compiler PUBLIC hs_render_data_material)
hs_configure_target(hs_material_compiler)

endif()

if(HS_BUILD_CONTENT_TOOLS)
add_library(hs_asset_pipeline STATIC Source/Apps/AssetPipeline/action.cpp)
target_link_libraries(hs_asset_pipeline PRIVATE hs_core hs_generation_lock nlohmann_json::nlohmann_json)
hs_configure_target(hs_asset_pipeline)

add_executable(hs_audio_content
    Source/Apps/AudioContent/main.cpp
    Source/Apps/Content/release_audio_codegen.cpp)

target_include_directories(hs_audio_content PRIVATE Source/Apps/Content)
target_link_libraries(hs_audio_content PRIVATE hs_runtime_contracts)
target_link_libraries(hs_audio_content PRIVATE hs_asset_pipeline)
target_link_libraries(hs_audio_content PRIVATE hs_core nlohmann_json::nlohmann_json)
if(WIN32)
    target_link_libraries(hs_audio_content PRIVATE bcrypt)
endif()
target_compile_definitions(hs_audio_content PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
hs_configure_target(hs_audio_content)
endif()

if(HS_BUILD_CONTENT_TOOLS)
add_executable(hs_generation Source/Apps/AssetGeneration/main.cpp)
target_link_libraries(hs_generation PRIVATE hs_core hs_generation_lock nlohmann_json::nlohmann_json)
target_compile_definitions(hs_generation PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
hs_configure_target(hs_generation)
if(MSVC)
    target_sources(hs_generation PRIVATE "Source/Apps/Common/long_paths.manifest")
endif()
endif()

if(HS_BUILD_RUNTIME)
add_library(
    hs_renderer_d3d12_common STATIC
    Source/RendererD3D12/Private/render_graph.cpp
    Source/RendererD3D12/Private/render_graph_validation.cpp
    Source/RendererD3D12/Private/persistent_gpu_scene.cpp
    Source/RendererD3D12/Private/residency_manager.cpp
    Source/RendererD3D12/Private/streaming_manager.cpp
    Source/RendererD3D12/Private/skin_cache.cpp
    Source/RendererD3D12/Private/renderer_diagnostics.cpp
    Source/RendererD3D12/Private/renderer_device.cpp
    Source/RendererD3D12/Private/renderer_pipeline.cpp
    Source/RendererD3D12/Private/renderer_pipeline_cache.cpp
    Source/RendererD3D12/Private/renderer_resources.cpp
    Source/RendererD3D12/Private/renderer_volume_texture.cpp
    Source/RendererD3D12/Private/renderer_resident_assets.cpp
    Source/RendererD3D12/Private/renderer_environment.cpp
    Source/RendererD3D12/Private/renderer_bsdf.cpp
    Source/RendererD3D12/Private/renderer_material_sidecar.cpp
    Source/RendererD3D12/Private/renderer_view_resources.cpp
    Source/RendererD3D12/Private/view_state.cpp
    Source/RendererD3D12/Private/reconstruction_plan.cpp
    Source/RendererD3D12/Private/renderer_reconstruction.cpp
    Source/RendererD3D12/Private/renderer_reconstruction_provider.cpp
    Source/RendererD3D12/Private/renderer_reconstruction_guides.cpp
    Source/RendererD3D12/Private/renderer_display.cpp
    Source/RendererD3D12/Private/renderer_display_options.cpp
    Source/RendererD3D12/Private/renderer_display_outputs.cpp
    Source/RendererD3D12/Private/renderer_cluster_catalog.cpp
    Source/RendererD3D12/Private/renderer_cluster_pipeline.cpp
    Source/RendererD3D12/Private/renderer_cluster_resources.cpp
    Source/RendererD3D12/Private/renderer_cluster_streaming.cpp
    Source/RendererD3D12/Private/renderer_asset_io.cpp
    Source/RendererD3D12/Private/renderer_texture_streaming.cpp
    Source/RendererD3D12/Private/renderer_ambient_occlusion.cpp
    Source/RendererD3D12/Private/renderer_adaptive_shading.cpp
    Source/RendererD3D12/Private/renderer_screen_overlay.cpp
    Source/RendererD3D12/Private/renderer_lighting.cpp
    Source/RendererD3D12/Private/renderer_subsurface.cpp
    Source/RendererD3D12/Private/renderer_reflections.cpp
    Source/RendererD3D12/Private/renderer_transparency_targets.cpp
    Source/RendererD3D12/Private/renderer_translucency_diagnostics.cpp
    Source/RendererD3D12/Private/renderer_probe.cpp
    Source/RendererD3D12/Private/renderer_hdr_post.cpp
    Source/RendererD3D12/Private/renderer_entity_surface.cpp
    Source/RendererD3D12/Private/renderer_settings.cpp
    Source/RendererD3D12/Private/renderer_named_animation.cpp
    Source/RendererD3D12/Private/renderer_virtual_shadow.cpp
    Source/RendererD3D12/Private/renderer_local_shadow_resources.cpp
    Source/RendererD3D12/Private/renderer_hlod.cpp
    Source/RendererD3D12/Private/renderer_hlod_runtime.cpp
    Source/RendererD3D12/Private/renderer_volumetrics.cpp
    Source/RendererD3D12/Private/renderer_feature_resolve.cpp
    Source/RendererD3D12/Private/renderer_light_list.cpp
    Source/RendererD3D12/Private/renderer_character_material.cpp
    Source/RendererD3D12/Private/renderer_environment_mesh.cpp
    Source/RendererD3D12/Private/renderer_geometry_upload.cpp
    Source/RendererD3D12/Private/renderer_geometry.cpp
    Source/RendererD3D12/Private/renderer_procedural_geometry.cpp
    Source/RendererD3D12/Private/renderer_visibility_resources.cpp
    Source/RendererD3D12/Private/renderer_ui.cpp
)
target_include_directories(hs_renderer_d3d12_common PUBLIC Source/RendererD3D12/Public)
target_include_directories(
    hs_renderer_d3d12_common
    BEFORE PRIVATE "${agility_SOURCE_DIR}/build/native/include"
)
target_link_libraries(
    hs_renderer_d3d12_common
    PUBLIC hs_core hs_render_data hs_render_data_values hs_terrain_surface
    PRIVATE hs_renderer_catalog_io hs_jobs D3D12MemoryAllocator $<$<NOT:$<CONFIG:Release>>:WinPixEventRuntime> $<$<NOT:$<CONFIG:Release>>:DirectXTex> d3d12 dxgi dxguid windowscodecs gdi32
)
target_compile_definitions(hs_renderer_d3d12_common PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
target_compile_definitions(
    hs_renderer_d3d12_common PUBLIC $<$<NOT:$<CONFIG:Release>>:HS_DEVELOPMENT_TOOLS=1>
)
target_compile_definitions(hs_renderer_d3d12_common PRIVATE $<$<NOT:$<CONFIG:Release>>:USE_PIX_RETAIL=1>)
hs_configure_target(hs_renderer_d3d12_common)

set(hs_renderer_composition
    Source/RendererD3D12/Private/renderer.cpp
    Source/RendererD3D12/Private/renderer_local_probe.cpp
    Source/RendererD3D12/Private/renderer_local_probe_runtime.cpp)
add_library(hs_renderer_d3d12 STATIC ${hs_renderer_composition}
    Source/RendererD3D12/Private/renderer_views.cpp
    Source/RendererD3D12/Private/renderer_local_shadow.cpp
    Source/RendererD3D12/Private/renderer_frame.cpp
    Source/RendererD3D12/Private/renderer_frame_graph.cpp
    Source/RendererD3D12/Private/renderer_frame_visibility.cpp
    Source/RendererD3D12/Private/renderer_frame_scene.cpp
    Source/RendererD3D12/Private/renderer_frame_shadows.cpp
    Source/RendererD3D12/Private/renderer_frame_lighting.cpp
    Source/RendererD3D12/Private/renderer_frame_post.cpp
    Source/RendererD3D12/Private/renderer_frame_draw.cpp
    Source/RendererD3D12/Private/renderer_frame_scene_gpu.cpp
    Source/RendererD3D12/Private/renderer_frame_streaming.cpp
    Source/RendererD3D12/Private/renderer_frame_submit.cpp
    Source/RendererD3D12/Private/renderer_frame_translucency.cpp
    Source/RendererD3D12/Private/renderer_frame_view.cpp
    Source/RendererD3D12/Private/renderer_streaming_demand.cpp
    Source/RendererD3D12/Private/renderer_archer_palette.cpp
    Source/RendererD3D12/Private/renderer_vfx_upload.cpp
    Source/RendererD3D12/Private/renderer_view_bindings.cpp
    Source/RendererD3D12/Private/renderer_texture_feedback.cpp
    Source/RendererD3D12/Private/render_features.cpp
    Source/RendererD3D12/Private/renderer_post_subgraphs.cpp
    Source/RendererD3D12/Private/renderer_cluster_graph.cpp
    Source/RendererD3D12/Private/renderer_visibility.cpp
    Source/RendererD3D12/Private/renderer_lod.cpp
    Source/RendererD3D12/Private/renderer_transparency.cpp
    Source/RendererD3D12/Private/renderer_terrain_pages.cpp)
if(NOT HS_SINGLE_CONFIG_RELEASE)
    target_sources(
        hs_renderer_d3d12 PRIVATE
        Source/RendererD3D12/Private/renderer_capture.cpp
        "${imgui_SOURCE_DIR}/imgui.cpp"
        "${imgui_SOURCE_DIR}/imgui_draw.cpp"
        "${imgui_SOURCE_DIR}/imgui_tables.cpp"
        "${imgui_SOURCE_DIR}/imgui_widgets.cpp"
        "${imgui_SOURCE_DIR}/backends/imgui_impl_win32.cpp"
        "${imgui_SOURCE_DIR}/backends/imgui_impl_dx12.cpp"
    )
    target_include_directories(
        hs_renderer_d3d12 PRIVATE "${imgui_SOURCE_DIR}" "${imgui_SOURCE_DIR}/backends"
    )
endif()
add_library(hs_probe_baker STATIC EXCLUDE_FROM_ALL ${hs_renderer_composition}
    Source/RendererD3D12/Private/renderer_terrain_bake.cpp)
target_compile_definitions(hs_probe_baker PUBLIC HS_OFFLINE_PROBE_BAKER=1)
target_link_libraries(hs_probe_baker PRIVATE hs_probe_grid_bake)
foreach(adapter IN ITEMS hs_renderer_d3d12 hs_probe_baker)
    target_link_libraries(${adapter} PUBLIC hs_renderer_d3d12_common)
    target_include_directories(${adapter} BEFORE PRIVATE "$<TARGET_PROPERTY:hs_renderer_d3d12_common,INCLUDE_DIRECTORIES>")
    target_compile_definitions(${adapter} PRIVATE "$<TARGET_PROPERTY:hs_renderer_d3d12_common,COMPILE_DEFINITIONS>")
    hs_configure_target(${adapter})
endforeach()
if(MSVC)
    set_property(SOURCE
        Source/RendererD3D12/Private/renderer_frame.cpp
        Source/RendererD3D12/Private/renderer_frame_graph.cpp
        Source/RendererD3D12/Private/renderer_frame_visibility.cpp
        Source/RendererD3D12/Private/renderer_frame_scene.cpp
        Source/RendererD3D12/Private/renderer_frame_shadows.cpp
        Source/RendererD3D12/Private/renderer_frame_lighting.cpp
        Source/RendererD3D12/Private/renderer_frame_post.cpp
        Source/RendererD3D12/Private/renderer_frame_draw.cpp
        Source/RendererD3D12/Private/renderer_frame_scene_gpu.cpp
        Source/RendererD3D12/Private/renderer_frame_streaming.cpp
        Source/RendererD3D12/Private/renderer_frame_submit.cpp
        Source/RendererD3D12/Private/renderer_frame_translucency.cpp
        Source/RendererD3D12/Private/renderer_frame_view.cpp
        Source/RendererD3D12/Private/render_graph.cpp
        Source/RendererD3D12/Private/render_graph_validation.cpp
        APPEND PROPERTY COMPILE_OPTIONS "$<$<CONFIG:Debug>:/Ob2>")
endif()

add_library(hs_shipping_image_io STATIC EXCLUDE_FROM_ALL
    Source/Runtime/Private/shipping_content.cpp)
target_link_libraries(hs_shipping_image_io PUBLIC hs_runtime_contracts)
hs_configure_target(hs_shipping_image_io)

add_library(
    hs_runtime STATIC
    Source/Runtime/Private/application.cpp
    Source/Runtime/Private/simulation_thread.cpp
    Source/Runtime/Private/render_thread.cpp
    Source/Runtime/Private/renderer_settings_projection.cpp
    Source/Runtime/Private/prepared_content.cpp
    Source/Runtime/Private/audio_engine.cpp
    Source/Runtime/Private/save_store.cpp
    Source/Runtime/Private/prepared_pair_facts.cpp
    Source/Runtime/Private/vfx_combat_arrows.cpp
    Source/Runtime/Private/vfx_combat_charged.cpp
    Source/Runtime/Private/vfx_combat_effects.cpp
    Source/Runtime/Private/vfx_combat_moments.cpp
    Source/Runtime/Private/vfx_cue_table.cpp
    Source/Runtime/Private/vfx_stage.cpp
    Source/Runtime/Private/vfx_combat_fields.cpp
    Source/Runtime/Private/vfx_combat_director.cpp
    Source/Runtime/Private/vfx_typed_frame_adapter.cpp
    Source/Runtime/Private/vfx_effect_sources.cpp
    Source/Runtime/Private/vfx_payloads.cpp
    Source/Runtime/Private/vfx_typed_screen_commands.cpp
    Source/Runtime/Private/vfx_typed_entity_surface_commands.cpp
    Source/Runtime/Private/window.cpp
)
target_sources(
    hs_runtime PRIVATE
    $<$<NOT:$<CONFIG:Release>>:Source/Runtime/Private/asset_test_room.hpp>
    $<$<NOT:$<CONFIG:Release>>:Source/Runtime/Private/asset_test_room.cpp>
    $<$<NOT:$<CONFIG:Release>>:Source/Runtime/Private/experiment_spec.cpp>
    $<$<NOT:$<CONFIG:Release>>:Source/Runtime/Private/playtest_recording.cpp>
    $<$<NOT:$<CONFIG:Release>>:Source/Runtime/Private/render_thread_diagnostics.cpp>
    $<$<NOT:$<CONFIG:Release>>:Source/Runtime/Private/simulation_thread_diagnostics.cpp>
)
target_link_libraries(
    hs_runtime
    PUBLIC hs_runtime_contracts hs_gameplay hs_render_data
    PRIVATE hs_shipping_image_io hs_jobs hs_presentation hs_renderer_d3d12 $<$<NOT:$<CONFIG:Release>>:hs_asset_manifest> nlohmann_json::nlohmann_json
            user32 shell32 xaudio2 ole32
)
target_compile_definitions(hs_runtime PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE)
target_compile_definitions(
    hs_runtime PRIVATE $<$<NOT:$<CONFIG:Release>>:HS_DEVELOPMENT_TOOLS=1>
)
hs_configure_target(hs_runtime)
add_library(hs_runtime_audio_io OBJECT EXCLUDE_FROM_ALL
    Source/Runtime/Private/audio_engine_io.cpp)
target_link_libraries(hs_runtime_audio_io PRIVATE hs_runtime_contracts nlohmann_json::nlohmann_json)
target_compile_definitions(hs_runtime_audio_io PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE)
hs_configure_target(hs_runtime_audio_io)
target_sources(hs_runtime PRIVATE
    $<$<NOT:$<CONFIG:Release>>:$<TARGET_OBJECTS:hs_runtime_audio_io>>)
target_link_libraries(hs_runtime PRIVATE hs_vfx_image_io hs_audio_image_io hs_renderer_catalog_io hs_presentation_io hs_game_rules_io)
endif()
