# Shader builders and their actions. List only entry files here: each builder
# writes every included file to its DEPFILE, so includes need no CMake edit.
find_program(
    HS_DXC
    NAMES dxc.exe
    REQUIRED
    HINTS
        "$ENV{WindowsSdkBinPath}/x64"
)
cmake_path(GET HS_DXC PARENT_PATH HS_DXC_TOOL_DIRECTORY)
set(HS_DXC_TOOL_INPUTS "${HS_DXC}")
foreach(dll IN ITEMS dxcompiler.dll dxil.dll)
    if(NOT EXISTS "${HS_DXC_TOOL_DIRECTORY}/${dll}")
        message(FATAL_ERROR "DXC companion ${dll} is missing beside ${HS_DXC}")
    endif()
    list(APPEND HS_DXC_TOOL_INPUTS "${HS_DXC_TOOL_DIRECTORY}/${dll}")
endforeach()

add_executable(hs_render_material_shader
    Source/Apps/RenderMaterialShader/main.cpp)
target_link_libraries(hs_render_material_shader PRIVATE hs_asset_pipeline)
target_link_libraries(hs_render_material_shader PRIVATE
    hs_material_graph_parser hs_core nlohmann_json::nlohmann_json bcrypt)
target_compile_definitions(hs_render_material_shader PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
hs_configure_target(hs_render_material_shader)
set(HS_RENDER_SHADER_RESULTS)
add_executable(hs_render_runtime_shader
    Source/Apps/RenderRuntimeShader/main.cpp)
target_include_directories(hs_render_runtime_shader PRIVATE Source/RenderData/Public)
target_link_libraries(hs_render_runtime_shader PRIVATE
    hs_asset_pipeline hs_core nlohmann_json::nlohmann_json)
target_compile_definitions(hs_render_runtime_shader PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
hs_configure_target(hs_render_runtime_shader)
foreach(family IN ITEMS terrain-page project fullscreen ui-draw geometry visibility visibility-classification static-visibility depth-pyramid skin-cache cluster-refinement ambient-occlusion adaptive-gtao reconstruction-guides sdk-presentation hdr-post light-list virtual-shadow volumetrics scene-hlod local-probe-bake)
    if(family STREQUAL "project" OR family STREQUAL "fullscreen")
        set(family_source project_hs.hlsl)
    elseif(family STREQUAL "visibility")
        set(family_source visibility_buffer.hlsl)
    else()
        string(REPLACE "-" "_" family_source "${family}")
        string(APPEND family_source ".hlsl")
    endif()
    set(family_result "${CMAKE_CURRENT_BINARY_DIR}/Actions/render/shader/runtime/${family}/result.json")
    hs_add_asset_action(
        BUILDER hs_render_runtime_shader
        RESULT "${family_result}"
        DEPFILE "${CMAKE_CURRENT_BINARY_DIR}/Actions/render/shader/runtime/${family}/result.d"
        STATIC_INPUTS "${CMAKE_CURRENT_SOURCE_DIR}/Content/Shaders/${family_source}"
            ${HS_DXC_TOOL_INPUTS}
        ARGS "--family=${family}" "--source=${CMAKE_CURRENT_SOURCE_DIR}"
            "--build=${CMAKE_CURRENT_BINARY_DIR}" "--dxc=${HS_DXC}")
    list(APPEND HS_RENDER_SHADER_RESULTS "${family_result}")
endforeach()
set(HS_SURFACE_SHADER_RESULT
    "${CMAKE_CURRENT_BINARY_DIR}/Actions/render/shader/surface-passes/result.json")
set(HS_CHARACTER_MATERIAL_NAMES
    archer_skin archer_cloth archer_cutout archer_equipment slime_features slime_body monster_pbr)
set(HS_DEFERRED_MATERIAL_INPUTS)
foreach(name IN LISTS HS_AUTHORED_MATERIAL_NAMES HS_CHARACTER_MATERIAL_NAMES)
    list(APPEND HS_DEFERRED_MATERIAL_INPUTS
        "${CMAKE_CURRENT_SOURCE_DIR}/ContentSource/Materials/${name}.json")
endforeach()
hs_add_asset_action(
    NAME hs_render_surface_passes
    BUILDER hs_render_material_shader
    RESULT "${HS_SURFACE_SHADER_RESULT}"
    DEPFILE "${CMAKE_CURRENT_BINARY_DIR}/Actions/render/shader/surface-passes/result.d"
    STATIC_INPUTS
        "${CMAKE_CURRENT_SOURCE_DIR}/Content/Shaders/project_hs.hlsl"
        "${CMAKE_CURRENT_SOURCE_DIR}/Content/Shaders/layered_translucency.hlsl"
        "${CMAKE_CURRENT_SOURCE_DIR}/Content/Shaders/subsurface_diffusion.hlsl"
        "${CMAKE_CURRENT_SOURCE_DIR}/Content/Shaders/vfx_screen_overlay.hlsl"
        "${CMAKE_CURRENT_SOURCE_DIR}/Content/Shaders/adaptive_shading.hlsl"
        ${HS_DEFERRED_MATERIAL_INPUTS}
        ${HS_DXC_TOOL_INPUTS}
    ARGS --surface-passes --source-root "${CMAKE_CURRENT_SOURCE_DIR}"
        --build-root "${CMAKE_CURRENT_BINARY_DIR}" --dxc "${HS_DXC}")
list(APPEND HS_RENDER_SHADER_RESULTS "${HS_SURFACE_SHADER_RESULT}")
set(HS_SSR_SHADER_RESULT "${CMAKE_CURRENT_BINARY_DIR}/Actions/render/shader/screen-reflections/result.json")
hs_add_asset_action(
    NAME hs_render_screen_reflections
    BUILDER hs_render_material_shader
    RESULT "${HS_SSR_SHADER_RESULT}"
    DEPFILE "${CMAKE_CURRENT_BINARY_DIR}/Actions/render/shader/screen-reflections/result.d"
    STATIC_INPUTS
        "${CMAKE_CURRENT_SOURCE_DIR}/Content/Shaders/screen_reflections.hlsl"
        ${HS_DEFERRED_MATERIAL_INPUTS} ${HS_DXC_TOOL_INPUTS}
    ARGS --screen-reflections --source-root "${CMAKE_CURRENT_SOURCE_DIR}"
        --build-root "${CMAKE_CURRENT_BINARY_DIR}" --dxc "${HS_DXC}")
list(APPEND HS_RENDER_SHADER_RESULTS "${HS_SSR_SHADER_RESULT}")
if(NOT HS_SINGLE_CONFIG_RELEASE)
    set(HS_TRANSLUCENCY_DIAGNOSTICS_SHADER_RESULT "${CMAKE_CURRENT_BINARY_DIR}/Actions/render/shader/translucency-diagnostics/result.json")
    hs_add_asset_action(
        NAME hs_render_translucency_diagnostics
        BUILDER hs_render_material_shader
        RESULT "${HS_TRANSLUCENCY_DIAGNOSTICS_SHADER_RESULT}"
        DEPFILE "${CMAKE_CURRENT_BINARY_DIR}/Actions/render/shader/translucency-diagnostics/result.d"
        STATIC_INPUTS
            "${CMAKE_CURRENT_SOURCE_DIR}/Content/Shaders/project_hs.hlsl"
            "${CMAKE_CURRENT_SOURCE_DIR}/Content/Shaders/layered_translucency.hlsl"
            "${CMAKE_CURRENT_SOURCE_DIR}/Content/Shaders/subsurface_diffusion.hlsl"
            "${CMAKE_CURRENT_SOURCE_DIR}/Content/Shaders/vfx_screen_overlay.hlsl"
            "${CMAKE_CURRENT_SOURCE_DIR}/Content/Shaders/adaptive_shading.hlsl"
            ${HS_DEFERRED_MATERIAL_INPUTS}
            ${HS_DXC_TOOL_INPUTS}
        ARGS --translucency-diagnostics --source-root "${CMAKE_CURRENT_SOURCE_DIR}"
            --build-root "${CMAKE_CURRENT_BINARY_DIR}" --dxc "${HS_DXC}")
endif()
