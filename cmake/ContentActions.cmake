add_library(hs_meshoptimizer_cook STATIC
    ThirdParty/meshoptimizer/src/indexgenerator.cpp
    ThirdParty/meshoptimizer/src/clusterizer.cpp
    ThirdParty/meshoptimizer/src/meshletutils.cpp
    ThirdParty/meshoptimizer/src/partition.cpp
    ThirdParty/meshoptimizer/src/simplifier.cpp
    ThirdParty/meshoptimizer/src/tangentspace.cpp)
target_include_directories(hs_meshoptimizer_cook PUBLIC ThirdParty/meshoptimizer/src)
add_library(hs_geometry_cooker STATIC
    Source/Apps/Content/geometry_cooker.cpp
    Source/Apps/Content/geometry_hierarchy_cooker.cpp
    Source/Apps/Content/geometry_error.cpp)
target_include_directories(hs_geometry_cooker PUBLIC Source/Apps/Content)
target_link_libraries(hs_geometry_cooker PUBLIC hs_render_data PRIVATE hs_meshoptimizer_cook)
hs_configure_target(hs_geometry_cooker)
if(MSVC)
    set_source_files_properties(Source/Apps/Content/geometry_error.cpp PROPERTIES
        COMPILE_OPTIONS /fp:strict)
    set_source_files_properties(Source/Apps/Content/character_products.cpp PROPERTIES
        COMPILE_OPTIONS /fp:strict)
endif()
add_library(hs_scene_hlod_cooker STATIC Source/Apps/Content/scene_hlod_cooker.cpp)
target_link_libraries(hs_scene_hlod_cooker PUBLIC hs_geometry_cooker PRIVATE hs_meshoptimizer_cook hs_jobs)
hs_configure_target(hs_scene_hlod_cooker)
# Asset cooking can perform hundreds of thousands of BVH distance queries per
# HLOD group. Keep the runtime, renderer and tests in the regular checked Debug
# configuration, but optimize only these offline geometry-building libraries.
# CMP0184 (NEW under the project's CMake 4.4 minimum) allows runtime checks to
# be disabled per target; MSVC otherwise rejects /O2 together with /RTC1.
if(MSVC)
    foreach(hs_offline_geometry_target IN ITEMS
        hs_meshoptimizer_cook hs_geometry_cooker hs_scene_hlod_cooker)
        set_property(TARGET ${hs_offline_geometry_target} PROPERTY MSVC_RUNTIME_CHECKS "")
        # /O2 does not override the explicit /Ob0 inherited from Debug.
        target_compile_options(${hs_offline_geometry_target} PRIVATE "$<$<CONFIG:Debug>:/O2;/Ob2>")
    endforeach()
endif()
set(
    HS_FBX_SDK_ROOT
    "C:/Program Files/Autodesk/FBX/FBX SDK/2020.3.7"
    CACHE PATH
    "Autodesk FBX SDK 2020.3.7 VS2022 root"
)
if(NOT EXISTS "${HS_FBX_SDK_ROOT}/include/fbxsdk.h")
    message(FATAL_ERROR "FBX SDK 2020.3.7 VS2022 not found: ${HS_FBX_SDK_ROOT}")
endif()

add_library(fbxsdk STATIC IMPORTED GLOBAL)
set_target_properties(
    fbxsdk PROPERTIES
    IMPORTED_LOCATION "${HS_FBX_SDK_ROOT}/lib/x64/release/libfbxsdk-mt.lib"
    IMPORTED_LOCATION_DEBUG "${HS_FBX_SDK_ROOT}/lib/x64/debug/libfbxsdk-mt.lib"
    INTERFACE_INCLUDE_DIRECTORIES "${HS_FBX_SDK_ROOT}/include"
)
add_library(fbx_xml STATIC IMPORTED GLOBAL)
set_target_properties(
    fbx_xml PROPERTIES
    IMPORTED_LOCATION "${HS_FBX_SDK_ROOT}/lib/x64/release/libxml2-mt.lib"
    IMPORTED_LOCATION_DEBUG "${HS_FBX_SDK_ROOT}/lib/x64/debug/libxml2-mt.lib"
)
add_library(fbx_zlib STATIC IMPORTED GLOBAL)
set_target_properties(
    fbx_zlib PROPERTIES
    IMPORTED_LOCATION "${HS_FBX_SDK_ROOT}/lib/x64/release/zlib-mt.lib"
    IMPORTED_LOCATION_DEBUG "${HS_FBX_SDK_ROOT}/lib/x64/debug/zlib-mt.lib"
)

include(cmake/AssetActions.cmake)
hs_add_asset_action(
    NAME hs_audio_products
    BUILDER hs_audio_content
    RESULT "${CMAKE_CURRENT_BINARY_DIR}/Actions/audio/result.json"
    DEPFILE "${CMAKE_CURRENT_BINARY_DIR}/Actions/audio/result.d"
    STATIC_INPUTS "${CMAKE_CURRENT_SOURCE_DIR}/ContentSource/GameData/audio_cues.json"
    ARGS --produce --source-root "${CMAKE_CURRENT_SOURCE_DIR}"
         --build-root "${CMAKE_CURRENT_BINARY_DIR}"
)
add_library(hs_content_json OBJECT Source/Apps/Content/content_json.cpp)
target_link_libraries(hs_content_json PRIVATE nlohmann_json::nlohmann_json)
hs_configure_target(hs_content_json)
include(cmake/GameData.cmake)
add_executable(hs_content_linker Source/Apps/ContentLinker/main.cpp)
target_compile_definitions(hs_content_linker PRIVATE
    HS_SHIPPING_PACK_RELATIVE_PATH="${HS_SHIPPING_PACK_RELATIVE_PATH}"
    HS_SHIPPING_SOURCE_RELATIVE_PATH="${HS_SHIPPING_SOURCE_RELATIVE_PATH}")
target_link_libraries(hs_content_linker PRIVATE hs_asset_pipeline hs_vfx_image_io
    hs_renderer_catalog_io nlohmann_json::nlohmann_json)
hs_configure_target(hs_content_linker)
add_executable(hs_environment
    Source/Apps/Environment/main.cpp
    Source/Apps/Content/environment_histogram_cooker.cpp
    Source/Apps/Content/environment_texture_cooker.cpp)
target_link_libraries(hs_environment PRIVATE hs_asset_pipeline)
target_include_directories(hs_environment PRIVATE Source/Apps/Content)
target_link_libraries(hs_environment PRIVATE
    hs_render_data_texture hs_core nlohmann_json::nlohmann_json DirectXTex d3d11 dxgi ole32 bcrypt)
target_compile_definitions(hs_environment PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
hs_configure_target(hs_environment)
if(MSVC)
    set_property(TARGET hs_environment PROPERTY MSVC_RUNTIME_CHECKS "")
    target_compile_options(hs_environment PRIVATE "$<$<CONFIG:Debug>:/O2;/Ob2>")
endif()
add_executable(hs_environment_mesh_cook
    Source/Apps/EnvironmentMeshes/main.cpp
    Source/Apps/Content/environment_mesh_cooker.cpp
    Source/Apps/Content/surface_remesh.cpp)
target_link_libraries(hs_environment_mesh_cook PRIVATE hs_asset_pipeline hs_render_data_material hs_core nlohmann_json::nlohmann_json)
hs_configure_target(hs_environment_mesh_cook)
if(MSVC)
    set_property(TARGET hs_environment_mesh_cook PROPERTY MSVC_RUNTIME_CHECKS "")
    target_compile_options(hs_environment_mesh_cook PRIVATE "$<$<CONFIG:Debug>:/O2;/Ob2>")
endif()
set(HS_ENVIRONMENT_MANIFEST
    "${CMAKE_CURRENT_SOURCE_DIR}/ContentSource/Textures/Environment/project_hs_environment_materials_v9_LEAN.json")
set(HS_AUTHORED_MATERIAL_NAMES
    trunk_0 trunk_1 trunk_2 leaf_0 leaf_1 leaf_2 rock_0 rock_1 rock_2 rock_3
    grass_0 grass_1 grass_2 grass_3 terrain ground_detail)
set(HS_SHARED_MATERIAL_MESH_NAMES
    flower_daisy flower_buttercup flower_violet clover_patch ground_leaves twig_cluster fence_short
    shrub_low stump_roots crate_intact crate_broken barrel_intact barrel_broken cart_broken fence_broken fence_splitrail sack_tied fallen_log rock_mossy waypost
    wicker_basket haystack spent_fire trailing_vine log_fresh log_rotten pine_field birch_field
    meadow_ground meadow_water grass_4 grass_5 grass_6 grass_7)
set(HS_ENVIRONMENT_MESH_NAMES ${HS_AUTHORED_MATERIAL_NAMES} ${HS_SHARED_MATERIAL_MESH_NAMES})
list(REMOVE_ITEM HS_ENVIRONMENT_MESH_NAMES terrain ground_detail)
set(HS_ENVIRONMENT_MESH_RESULTS)
foreach(name IN LISTS HS_ENVIRONMENT_MESH_NAMES)
    set(mesh_action "${CMAKE_CURRENT_BINARY_DIR}/Actions/environment/meshes/${name}")
    hs_add_asset_action(
        BUILDER hs_environment_mesh_cook
        RESULT "${mesh_action}/result.json"
        DEPFILE "${mesh_action}/result.d"
        STATIC_INPUTS "${CMAKE_CURRENT_SOURCE_DIR}/ContentSource/Models/Environment/Meshes/${name}.hsmesh"
            "${CMAKE_CURRENT_SOURCE_DIR}/Content/Shaders/grass_plant_abi.hlsli"
        ARGS --mesh ${name} --source-root "${CMAKE_CURRENT_SOURCE_DIR}"
            --build-root "${CMAKE_CURRENT_BINARY_DIR}")
    set(HS_ENVIRONMENT_MESH_RESULTS_${name} "${mesh_action}/result.json")
    list(APPEND HS_ENVIRONMENT_MESH_RESULTS "${mesh_action}/result.json")
endforeach()
add_custom_target(hs_environment_meshes DEPENDS ${HS_ENVIRONMENT_MESH_RESULTS})
set_property(GLOBAL APPEND PROPERTY JOB_POOLS hs_environment_texture=4)
set(HS_ENVIRONMENT_TEXTURE_INPUTS
    "${HS_ENVIRONMENT_MANIFEST}"
    "${CMAKE_CURRENT_SOURCE_DIR}/ContentSource/Textures/Environment/baked_materials.json")
set(HS_ENVIRONMENT_HISTOGRAM_RESULT "${CMAKE_CURRENT_BINARY_DIR}/Actions/environment/histogram/result.json")
hs_add_asset_action(
    BUILDER hs_environment
    RESULT "${HS_ENVIRONMENT_HISTOGRAM_RESULT}"
    DEPFILE "${CMAKE_CURRENT_BINARY_DIR}/Actions/environment/histogram/result.d"
    STATIC_INPUTS "${HS_ENVIRONMENT_MANIFEST}"
    JOB_POOL hs_environment_texture
    ARGS --histogram --source-root "${CMAKE_CURRENT_SOURCE_DIR}" --build-root "${CMAKE_CURRENT_BINARY_DIR}")
set(HS_ENVIRONMENT_TEXTURE_RESULTS)
foreach(group IN ITEMS terrain rock bark grass leaf ground_detail water)
    if(group STREQUAL "water")
        set(roles normal)
    elseif(group STREQUAL "terrain")
        set(roles surface_ra normal detail_normal height)
    elseif(group STREQUAL "ground_detail")
        set(roles base_color surface_ra normal)
    elseif(group STREQUAL "rock" OR group STREQUAL "bark")
        set(roles base_color surface_ra normal detail_normal)
    else()
        set(roles base_color normal roughness)
    endif()
    foreach(role IN LISTS roles)
        set(texture_action "${CMAKE_CURRENT_BINARY_DIR}/Actions/environment/textures/${group}/${role}")
        hs_add_asset_action(
            BUILDER hs_environment
            RESULT "${texture_action}/result.json"
            DEPFILE "${texture_action}/result.d"
            STATIC_INPUTS ${HS_ENVIRONMENT_TEXTURE_INPUTS}
            JOB_POOL hs_environment_texture
            ARGS --texture ${group}/${role} --source-root "${CMAKE_CURRENT_SOURCE_DIR}"
                --build-root "${CMAKE_CURRENT_BINARY_DIR}")
        list(APPEND HS_ENVIRONMENT_TEXTURE_RESULTS "${texture_action}/result.json")
    endforeach()
endforeach()
add_custom_target(hs_environment_products
    DEPENDS
        "${HS_ENVIRONMENT_HISTOGRAM_RESULT}"
        ${HS_ENVIRONMENT_TEXTURE_RESULTS}
        ${HS_ENVIRONMENT_MESH_RESULTS})
add_executable(hs_lighting_probe
    Source/Apps/LightingProbe/main.cpp
    Source/Apps/LightingProbe/coated_dfg_cooker.cpp)
target_link_libraries(hs_lighting_probe PRIVATE hs_asset_pipeline)
target_link_libraries(hs_lighting_probe PRIVATE
    hs_render_data hs_core nlohmann_json::nlohmann_json bcrypt DirectXTex)
target_compile_definitions(hs_lighting_probe PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
hs_configure_target(hs_lighting_probe)
set(HS_LIGHTING_PROBE_RESULT
    "${CMAKE_CURRENT_BINARY_DIR}/Actions/render/lighting/default_probe/result.json")
hs_add_asset_action(
    NAME hs_lighting_probe_products
    BUILDER hs_lighting_probe
    RESULT "${HS_LIGHTING_PROBE_RESULT}"
    DEPFILE "${CMAKE_CURRENT_BINARY_DIR}/Actions/render/lighting/default_probe/result.d"
    STATIC_INPUTS
        "${CMAKE_CURRENT_SOURCE_DIR}/ContentSource/Lighting/default_probe.json"
        "${CMAKE_CURRENT_SOURCE_DIR}/Schemas/lighting_probe.schema.json"
    ARGS --produce --source-root "${CMAKE_CURRENT_SOURCE_DIR}"
        --build-root "${CMAKE_CURRENT_BINARY_DIR}")
set(HS_COATED_DFG_RESULT "${CMAKE_CURRENT_BINARY_DIR}/Actions/render/lighting/coated-dfg/result.json")
hs_add_asset_action(
    BUILDER hs_lighting_probe
    RESULT "${HS_COATED_DFG_RESULT}"
    DEPFILE "${CMAKE_CURRENT_BINARY_DIR}/Actions/render/lighting/coated-dfg/result.d"
    ARGS --coated-dfg --build-root "${CMAKE_CURRENT_BINARY_DIR}")
add_executable(hs_render_texture_package
    Source/Apps/RenderTexturePackage/main.cpp)
target_link_libraries(hs_render_texture_package PRIVATE hs_asset_pipeline)
target_link_libraries(hs_render_texture_package PRIVATE
    hs_render_data_texture hs_core nlohmann_json::nlohmann_json bcrypt)
target_compile_definitions(hs_render_texture_package PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
hs_configure_target(hs_render_texture_package)
set(HS_RENDER_TEXTURE_RESULTS)
set(HS_RENDER_TEXTURE_NAMES
    terrain_gaussian terrain_surface terrain_normal terrain_detail terrain_height terrain_histogram
    rock_basecolor rock_surface rock_normal rock_detail
    bark_basecolor bark_surface bark_normal bark_detail
    grass_basecolor grass_normal grass_roughness
    leaf_basecolor leaf_normal leaf_roughness
    ground_detail_basecolor ground_detail_surface ground_detail_normal water_normal)
foreach(texture_name IN LISTS HS_RENDER_TEXTURE_NAMES)
    if(texture_name STREQUAL "terrain_gaussian" OR texture_name STREQUAL "terrain_histogram")
        set(texture_upstream
            "${CMAKE_CURRENT_BINARY_DIR}/Actions/environment/histogram/result.json")
    else()
        string(REGEX MATCH "^(.+)_([^_]+)$" ignored "${texture_name}")
        set(texture_group "${CMAKE_MATCH_1}")
        set(texture_role "${CMAKE_MATCH_2}")
        if(texture_role STREQUAL "basecolor")
            set(texture_role base_color)
        elseif(texture_role STREQUAL "surface")
            set(texture_role surface_ra)
        elseif(texture_role STREQUAL "detail")
            set(texture_role detail_normal)
        endif()
        set(texture_upstream
            "${CMAKE_CURRENT_BINARY_DIR}/Actions/environment/textures/${texture_group}/${texture_role}/result.json")
    endif()
    set(texture_result
        "${CMAKE_CURRENT_BINARY_DIR}/Actions/render/texture/environment_${texture_name}/result.json")
    hs_add_asset_action(
        BUILDER hs_render_texture_package
        RESULT "${texture_result}"
        DEPFILE "${CMAKE_CURRENT_BINARY_DIR}/Actions/render/texture/environment_${texture_name}/result.d"
        UPSTREAM_RESULTS "${texture_upstream}"
        ARGS --build-root "${CMAKE_CURRENT_BINARY_DIR}" --name "${texture_name}")
    list(APPEND HS_RENDER_TEXTURE_RESULTS "${texture_result}")
endforeach()
add_library(hs_material_graph_parser OBJECT Source/Apps/RenderMaterialShader/material_graph_parser.cpp)
target_link_libraries(hs_material_graph_parser PUBLIC hs_material_compiler PRIVATE nlohmann_json::nlohmann_json)
hs_configure_target(hs_material_graph_parser)
add_executable(hs_render_package Source/Apps/RenderPackage/main.cpp)
target_link_libraries(hs_render_package PRIVATE hs_asset_pipeline)
target_link_libraries(hs_render_package PRIVATE
    hs_geometry_cooker hs_material_graph_parser hs_render_data hs_core nlohmann_json::nlohmann_json bcrypt)
target_compile_definitions(hs_render_package PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
hs_configure_target(hs_render_package)
add_executable(hs_render_scene_package
    Source/Apps/RenderScenePackage/main.cpp)
target_link_libraries(hs_render_scene_package PRIVATE hs_asset_pipeline)
target_link_libraries(hs_render_scene_package PRIVATE
    hs_scene_hlod_cooker hs_render_data hs_game_rules hs_environment_layout
    nlohmann_json::nlohmann_json bcrypt)
target_compile_definitions(hs_render_scene_package PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
hs_configure_target(hs_render_scene_package)
add_executable(hs_render_scene_probe
    Source/Apps/RenderSceneProbe/main.cpp)
target_link_libraries(hs_render_scene_probe PRIVATE hs_asset_pipeline)
target_link_libraries(hs_render_scene_probe PRIVATE
    hs_render_data hs_core nlohmann_json::nlohmann_json bcrypt)
target_compile_definitions(hs_render_scene_probe PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
hs_configure_target(hs_render_scene_probe)
add_executable(hs_render_quality_profiles
    Source/Apps/RenderQualityProfiles/main.cpp)
target_link_libraries(hs_render_quality_profiles PRIVATE hs_asset_pipeline)
target_link_libraries(hs_render_quality_profiles PRIVATE
    hs_render_data hs_core nlohmann_json::nlohmann_json bcrypt)
target_compile_definitions(hs_render_quality_profiles PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
hs_configure_target(hs_render_quality_profiles)
set(HS_QUALITY_PROFILES_RESULT "${CMAKE_CURRENT_BINARY_DIR}/Actions/render/config/quality-profiles/result.json")
hs_add_asset_action(NAME hs_render_quality_profiles_products BUILDER hs_render_quality_profiles
    RESULT "${HS_QUALITY_PROFILES_RESULT}"
    DEPFILE "${CMAKE_CURRENT_BINARY_DIR}/Actions/render/config/quality-profiles/result.d"
    STATIC_INPUTS
        "${CMAKE_CURRENT_SOURCE_DIR}/ContentSource/Graphics/quality_profiles.json"
        "${CMAKE_CURRENT_SOURCE_DIR}/Schemas/quality_profiles.schema.json"
    ARGS --source-root "${CMAKE_CURRENT_SOURCE_DIR}" --build-root "${CMAKE_CURRENT_BINARY_DIR}")
add_executable(hs_render_volumetric_package
    Source/Apps/RenderVolumetricPackage/main.cpp)
target_link_libraries(hs_render_volumetric_package PRIVATE hs_asset_pipeline)
target_link_libraries(hs_render_volumetric_package PRIVATE
    hs_render_data hs_core nlohmann_json::nlohmann_json bcrypt)
target_compile_definitions(hs_render_volumetric_package PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
hs_configure_target(hs_render_volumetric_package)
set(HS_VOLUMETRIC_MEDIA_RESULT "${CMAKE_CURRENT_BINARY_DIR}/Actions/render/lighting/volumetric-media/result.json")
hs_add_asset_action(NAME hs_render_volumetric_media BUILDER hs_render_volumetric_package
    RESULT "${HS_VOLUMETRIC_MEDIA_RESULT}"
    DEPFILE "${CMAKE_CURRENT_BINARY_DIR}/Actions/render/lighting/volumetric-media/result.d"
    STATIC_INPUTS "${CMAKE_CURRENT_SOURCE_DIR}/ContentSource/Lighting/volumetrics.json"
        "${CMAKE_CURRENT_SOURCE_DIR}/Schemas/volumetric_medium.schema.json"
    ARGS --source-root "${CMAKE_CURRENT_SOURCE_DIR}" --build-root "${CMAKE_CURRENT_BINARY_DIR}")
include(cmake/ShaderActions.cmake)
set(HS_RENDER_ACTION_RESULTS)
foreach(name IN LISTS HS_AUTHORED_MATERIAL_NAMES)
    set(action_result "${CMAKE_CURRENT_BINARY_DIR}/Actions/render/${name}/result.json")
    set(shader_result "${CMAKE_CURRENT_BINARY_DIR}/Actions/render/shader/${name}/result.json")
    set(parameter_result "${CMAKE_CURRENT_BINARY_DIR}/Actions/render/material/${name}/parameters/result.json")
    set(material_source "${CMAKE_CURRENT_SOURCE_DIR}/ContentSource/Materials/${name}.json")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${material_source}")
    file(READ "${material_source}" material_document)
    set(material_texture_results)
    string(JSON texture_count LENGTH "${material_document}" textures)
    if(texture_count LESS 3 OR texture_count GREATER 6)
        message(FATAL_ERROR "${name}: material requires three to six texture declarations")
    endif()
    math(EXPR last_texture "${texture_count} - 1")
    foreach(texture RANGE 0 ${last_texture})
        string(JSON product GET "${material_document}" textures ${texture} product_id)
        if(NOT product MATCHES "^render/texture/(environment_[A-Za-z0-9_]+)\\.rpkg$")
            message(FATAL_ERROR "${name}: unsupported material texture product '${product}'")
        endif()
        list(APPEND material_texture_results
            "${CMAKE_CURRENT_BINARY_DIR}/Actions/render/texture/${CMAKE_MATCH_1}/result.json")
    endforeach()
    list(REMOVE_DUPLICATES material_texture_results)
    set(material_geometry_results)
    if(NOT name STREQUAL "terrain" AND NOT name STREQUAL "ground_detail")
        list(APPEND material_geometry_results ${HS_ENVIRONMENT_MESH_RESULTS_${name}})
    endif()
    hs_add_asset_action(
        BUILDER hs_render_material_shader
        RESULT "${shader_result}"
        DEPFILE "${CMAKE_CURRENT_BINARY_DIR}/Actions/render/shader/${name}/result.d"
        STATIC_INPUTS
            "${CMAKE_CURRENT_SOURCE_DIR}/ContentSource/Materials/${name}.json"
            ${HS_DEFERRED_MATERIAL_INPUTS}
            "${CMAKE_CURRENT_SOURCE_DIR}/Content/Shaders/project_hs.hlsl"
            "${CMAKE_CURRENT_SOURCE_DIR}/Content/Shaders/local_probe_capture.hlsl"
            "${CMAKE_CURRENT_SOURCE_DIR}/Content/Shaders/visibility_buffer.hlsl"
            ${HS_DXC_TOOL_INPUTS}
        ARGS --name "${name}" --source-root "${CMAKE_CURRENT_SOURCE_DIR}"
            --build-root "${CMAKE_CURRENT_BINARY_DIR}" --dxc "${HS_DXC}")
    hs_add_asset_action(
        BUILDER hs_render_material_shader
        RESULT "${parameter_result}"
        DEPFILE "${CMAKE_CURRENT_BINARY_DIR}/Actions/render/material/${name}/parameters/result.d"
        STATIC_INPUTS "${material_source}"
        ARGS --parameters --name "${name}" --source-root "${CMAKE_CURRENT_SOURCE_DIR}"
            --build-root "${CMAKE_CURRENT_BINARY_DIR}")
    list(APPEND HS_RENDER_SHADER_RESULTS "${shader_result}")
    list(APPEND HS_RENDER_ACTION_RESULTS "${action_result}" "${parameter_result}")
    hs_add_asset_action(
        BUILDER hs_render_package
        RESULT "${action_result}"
        DEPFILE "${CMAKE_CURRENT_BINARY_DIR}/Actions/render/${name}/result.d"
        STATIC_INPUTS
            "${CMAKE_CURRENT_SOURCE_DIR}/ContentSource/Materials/${name}.json"
        UPSTREAM_RESULTS
            ${material_geometry_results}
            ${material_texture_results}
            ${parameter_result}
        ARGS --name "${name}" --source-root "${CMAKE_CURRENT_SOURCE_DIR}"
            --build-root "${CMAKE_CURRENT_BINARY_DIR}")
endforeach()
set(HS_SHARED_MATERIAL_GEOMETRY_RESULTS)
set(HS_HLOD_GROUND_DETAIL_GEOMETRY_RESULTS)
foreach(name IN LISTS HS_SHARED_MATERIAL_MESH_NAMES)
    if(name STREQUAL "meadow_ground")
        set(surface_material terrain)
    elseif(name MATCHES "^grass_([0-9]+)$")
        math(EXPR surface_material "${CMAKE_MATCH_1} % 4")
        set(surface_material "grass_${surface_material}")
    else()
        set(surface_material ground_detail)
    endif()
    set(action_result "${CMAKE_CURRENT_BINARY_DIR}/Actions/render/${name}/result.json")
    hs_add_asset_action(
        BUILDER hs_render_package
        RESULT "${action_result}"
        DEPFILE "${CMAKE_CURRENT_BINARY_DIR}/Actions/render/${name}/result.d"
        STATIC_INPUTS "${CMAKE_CURRENT_SOURCE_DIR}/ContentSource/Materials/${surface_material}.json"
        UPSTREAM_RESULTS ${HS_ENVIRONMENT_MESH_RESULTS_${name}}
            "${CMAKE_CURRENT_BINARY_DIR}/Actions/render/${surface_material}/result.json"
        ARGS --name "${name}" --source-root "${CMAKE_CURRENT_SOURCE_DIR}"
            --build-root "${CMAKE_CURRENT_BINARY_DIR}")
    list(APPEND HS_SHARED_MATERIAL_GEOMETRY_RESULTS "${action_result}")
    if(NOT name MATCHES "^(meadow|grass)_")
        list(APPEND HS_HLOD_GROUND_DETAIL_GEOMETRY_RESULTS "${action_result}")
    endif()
endforeach()
list(APPEND HS_RENDER_ACTION_RESULTS ${HS_SHARED_MATERIAL_GEOMETRY_RESULTS})
set(HS_SCENE_HLOD_RESULT "${CMAKE_CURRENT_BINARY_DIR}/Actions/render/hlod/arena/result.json")
set(HS_SCENE_HLOD_UPSTREAMS "${HS_ARENA_LAYOUT_RESULT}")
set(HS_SCENE_RENDER_RESULTS
    "${HS_ARENA_LAYOUT_RESULT}"
    "${CMAKE_CURRENT_BINARY_DIR}/Actions/render/terrain/result.json"
    "${CMAKE_CURRENT_BINARY_DIR}/Actions/render/material/terrain/parameters/result.json")
foreach(name IN LISTS HS_AUTHORED_MATERIAL_NAMES)
    if(name STREQUAL "terrain")
        continue()
    endif()
    list(APPEND HS_SCENE_RENDER_RESULTS
        "${CMAKE_CURRENT_BINARY_DIR}/Actions/render/${name}/result.json"
        "${CMAKE_CURRENT_BINARY_DIR}/Actions/render/material/${name}/parameters/result.json")
    if(NOT name MATCHES "^grass_")
        list(APPEND HS_SCENE_HLOD_UPSTREAMS "${CMAKE_CURRENT_BINARY_DIR}/Actions/render/${name}/result.json")
    endif()
endforeach()
list(APPEND HS_SCENE_HLOD_UPSTREAMS ${HS_HLOD_GROUND_DETAIL_GEOMETRY_RESULTS})
hs_add_asset_action(NAME hs_render_scene_hlod BUILDER hs_render_scene_package
    RESULT "${HS_SCENE_HLOD_RESULT}"
    DEPFILE "${CMAKE_CURRENT_BINARY_DIR}/Actions/render/hlod/arena/result.d"
    UPSTREAM_RESULTS ${HS_SCENE_HLOD_UPSTREAMS}
    ARGS --source-root "${CMAKE_CURRENT_SOURCE_DIR}" --build-root "${CMAKE_CURRENT_BINARY_DIR}")
set(HS_SCENE_PROBE_RESULT "${CMAKE_CURRENT_BINARY_DIR}/Actions/render/lighting/local-probes/result.json")
list(APPEND HS_SCENE_RENDER_RESULTS
    ${HS_SHARED_MATERIAL_GEOMETRY_RESULTS} ${HS_ENVIRONMENT_TEXTURE_RESULTS} ${HS_RENDER_TEXTURE_RESULTS}
    ${HS_ENVIRONMENT_MESH_RESULTS}
    "${CMAKE_CURRENT_BINARY_DIR}/Actions/environment/histogram/result.json")
foreach(name IN LISTS HS_AUTHORED_MATERIAL_NAMES)
    list(APPEND HS_SCENE_RENDER_RESULTS
        "${CMAKE_CURRENT_BINARY_DIR}/Actions/render/shader/${name}/result.json")
endforeach()
list(REMOVE_DUPLICATES HS_SCENE_RENDER_RESULTS)
list(REMOVE_ITEM HS_SCENE_RENDER_RESULTS
    "${CMAKE_CURRENT_BINARY_DIR}/Actions/environment/textures/water/normal/result.json"
    "${CMAKE_CURRENT_BINARY_DIR}/Actions/render/texture/environment_water_normal/result.json")
set(HS_SCENE_PROBE_RESOLVE_RESULTS "${HS_LIGHTING_PROBE_RESULT}" ${HS_SCENE_RENDER_RESULTS})
set(HS_SCENE_PROBE_RESULT_LIST "${CMAKE_CURRENT_BINARY_DIR}/CMakeFiles/hs-content/scene-probe-input-results.txt")
hs_write_result_list("${HS_SCENE_PROBE_RESULT_LIST}" ${HS_SCENE_PROBE_RESOLVE_RESULTS})
hs_add_asset_action(NAME hs_render_scene_probes BUILDER hs_render_scene_probe
    RESULT "${HS_SCENE_PROBE_RESULT}"
    DEPFILE "${CMAKE_CURRENT_BINARY_DIR}/Actions/render/lighting/local-probes/result.d"
    STATIC_INPUTS
        "${CMAKE_CURRENT_SOURCE_DIR}/ContentSource/Lighting/local_probes.json"
        "${CMAKE_CURRENT_SOURCE_DIR}/Schemas/scene_probe.schema.json"
        "${HS_SCENE_PROBE_RESULT_LIST}"
    UPSTREAM_RESULTS ${HS_SCENE_PROBE_RESOLVE_RESULTS}
    ARGS --source-root "${CMAKE_CURRENT_SOURCE_DIR}" --build-root "${CMAKE_CURRENT_BINARY_DIR}"
        --result-list "${HS_SCENE_PROBE_RESULT_LIST}")
foreach(name IN LISTS HS_CHARACTER_MATERIAL_NAMES)
    set(hero_result "${CMAKE_CURRENT_BINARY_DIR}/Actions/render/shader/${name}/result.json")
    set(hero_parameters "${CMAKE_CURRENT_BINARY_DIR}/Actions/render/material/${name}/parameters/result.json")
    hs_add_asset_action(
        BUILDER hs_render_material_shader
        RESULT "${hero_result}"
        DEPFILE "${CMAKE_CURRENT_BINARY_DIR}/Actions/render/shader/${name}/result.d"
        STATIC_INPUTS "${CMAKE_CURRENT_SOURCE_DIR}/ContentSource/Materials/${name}.json"
        ARGS --name "${name}" --source-root "${CMAKE_CURRENT_SOURCE_DIR}"
            --build-root "${CMAKE_CURRENT_BINARY_DIR}")
    hs_add_asset_action(
        BUILDER hs_render_material_shader
        RESULT "${hero_parameters}"
        DEPFILE "${CMAKE_CURRENT_BINARY_DIR}/Actions/render/material/${name}/parameters/result.d"
        STATIC_INPUTS "${CMAKE_CURRENT_SOURCE_DIR}/ContentSource/Materials/${name}.json"
        ARGS --parameters --name "${name}" --source-root "${CMAKE_CURRENT_SOURCE_DIR}"
            --build-root "${CMAKE_CURRENT_BINARY_DIR}")
    list(APPEND HS_RENDER_SHADER_RESULTS "${hero_result}")
    list(APPEND HS_RENDER_ACTION_RESULTS "${hero_parameters}")
endforeach()
add_custom_target(hs_shaders DEPENDS ${HS_RENDER_SHADER_RESULTS})
add_library(hs_character_geometry_cooker STATIC Source/Apps/Content/character_products.cpp)
target_link_libraries(hs_character_geometry_cooker PRIVATE
    hs_core hs_render_data hs_geometry_cooker hs_meshoptimizer_cook nlohmann_json::nlohmann_json)
target_compile_definitions(hs_character_geometry_cooker PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
hs_configure_target(hs_character_geometry_cooker)
if(MSVC)
    set_property(TARGET hs_character_geometry_cooker PROPERTY MSVC_RUNTIME_CHECKS "")
    target_compile_options(hs_character_geometry_cooker PRIVATE "$<$<CONFIG:Debug>:/O2;/Ob2>")
endif()
add_executable(hs_character_content
    Source/Apps/CharacterContent/main.cpp
    Source/Apps/Content/character_asset_cooker.cpp
    Source/Apps/Content/character_fbx.cpp)
target_link_libraries(hs_character_content PRIVATE hs_asset_pipeline)
target_include_directories(hs_character_content PRIVATE Source/Apps/Content)
target_include_directories(hs_character_content SYSTEM PRIVATE "${HS_FBX_SDK_ROOT}/include")
target_link_libraries(hs_character_content PRIVATE
    hs_core hs_render_data hs_character_geometry_cooker hs_meshoptimizer_cook nlohmann_json::nlohmann_json
    fbxsdk fbx_xml fbx_zlib ws2_32 ole32 bcrypt)
target_compile_definitions(hs_character_content PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
hs_configure_target(hs_character_content)
set(HS_CHARACTER_ACTION_RESULTS)
set(HS_CHARACTER_MODES archer slime-melee slime-ranged slime-suicide slime-projectile
    boss-5m boss-10m boss-final)
set(HS_CHARACTER_STEMS archer enemy_melee enemy_ranged enemy_suicide enemy_gel_projectile
    boss_5m boss_10m boss_final)
set(HS_HERO_BINDINGS_SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/ContentSource/Materials/hero_bindings.json")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${HS_HERO_BINDINGS_SOURCE}")
file(READ "${HS_HERO_BINDINGS_SOURCE}" HS_HERO_BINDINGS_JSON)
foreach(mode character_stem IN ZIP_LISTS HS_CHARACTER_MODES HS_CHARACTER_STEMS)
    set(character_material_results)
    string(JSON binding_count LENGTH "${HS_HERO_BINDINGS_JSON}" characters "${character_stem}")
    math(EXPR binding_last "${binding_count} - 1")
    foreach(binding_index RANGE 0 ${binding_last})
        string(JSON material_count ERROR_VARIABLE materials_error LENGTH
            "${HS_HERO_BINDINGS_JSON}" characters "${character_stem}" ${binding_index} materials)
        if(materials_error)
            string(JSON material_name GET "${HS_HERO_BINDINGS_JSON}" characters "${character_stem}" ${binding_index} material)
            list(APPEND character_material_results
                "${CMAKE_CURRENT_BINARY_DIR}/Actions/render/shader/${material_name}/result.json")
        else()
            math(EXPR material_last "${material_count} - 1")
            foreach(material_index RANGE 0 ${material_last})
                string(JSON material_name GET "${HS_HERO_BINDINGS_JSON}" characters "${character_stem}"
                    ${binding_index} materials ${material_index})
                list(APPEND character_material_results
                    "${CMAKE_CURRENT_BINARY_DIR}/Actions/render/shader/${material_name}/result.json")
            endforeach()
        endif()
    endforeach()
    list(REMOVE_DUPLICATES character_material_results)
    hs_add_asset_action(
        BUILDER hs_character_content
        RESULT "${CMAKE_CURRENT_BINARY_DIR}/Actions/character/${mode}/result.json"
        DEPFILE "${CMAKE_CURRENT_BINARY_DIR}/Actions/character/${mode}/result.d"
        UPSTREAM_RESULTS ${character_material_results}
        STATIC_INPUTS "${HS_HERO_BINDINGS_SOURCE}"
        ARGS "--${mode}" --source-root "${CMAKE_CURRENT_SOURCE_DIR}"
            --build-root "${CMAKE_CURRENT_BINARY_DIR}")
    list(APPEND HS_CHARACTER_ACTION_RESULTS
        "${CMAKE_CURRENT_BINARY_DIR}/Actions/character/${mode}/result.json")
endforeach()
add_custom_target(hs_character_products DEPENDS ${HS_CHARACTER_ACTION_RESULTS})
add_executable(hs_render_character_texture_package
    Source/Apps/RenderCharacterTexturePackage/main.cpp
    Source/Apps/Content/character_fbx.cpp
    Source/Apps/Content/character_texture_cooker.cpp)
target_include_directories(hs_render_character_texture_package SYSTEM PRIVATE "${HS_FBX_SDK_ROOT}/include")
target_link_libraries(hs_render_character_texture_package PRIVATE
    hs_asset_pipeline hs_render_data_texture hs_core nlohmann_json::nlohmann_json
    DirectXTex fbxsdk fbx_xml fbx_zlib ws2_32 windowscodecs d3d11 ole32)
target_compile_definitions(hs_render_character_texture_package PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
hs_configure_target(hs_render_character_texture_package)
if(MSVC)
    foreach(cooker IN ITEMS hs_character_content hs_render_character_texture_package)
        target_sources(${cooker} PRIVATE "Source/Apps/Common/long_paths.manifest")
    endforeach()
endif()
set(HS_CHARACTER_TEXTURE_RESULTS)
foreach(mode IN ITEMS ${HS_CHARACTER_MODES} monster-materials)
    set(texture_result
        "${CMAKE_CURRENT_BINARY_DIR}/Actions/render/texture/character/${mode}/result.json")
    hs_add_asset_action(
        BUILDER hs_render_character_texture_package
        RESULT "${texture_result}"
        DEPFILE "${CMAKE_CURRENT_BINARY_DIR}/Actions/render/texture/character/${mode}/result.d"
        ARGS --mode "${mode}" --source-root "${CMAKE_CURRENT_SOURCE_DIR}"
            --build-root "${CMAKE_CURRENT_BINARY_DIR}")
    list(APPEND HS_CHARACTER_TEXTURE_RESULTS "${texture_result}")
endforeach()
add_custom_target(hs_render_character_texture_products DEPENDS ${HS_CHARACTER_TEXTURE_RESULTS})
add_executable(hs_vfx_content
    Source/Apps/VfxContent/main.cpp
    Source/Apps/Content/vfx_cooker.cpp)
target_link_libraries(hs_vfx_content PRIVATE
    hs_asset_pipeline hs_content_json hs_core hs_vfx_image_io hs_render_data_texture
    nlohmann_json::nlohmann_json)
target_compile_definitions(hs_vfx_content PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
hs_configure_target(hs_vfx_content)
set(HS_VFX_RUNTIME_RESULT "${CMAKE_CURRENT_BINARY_DIR}/Actions/vfx/vfx-runtime/result.json")
hs_add_asset_action(
    BUILDER hs_vfx_content
    RESULT "${HS_VFX_RUNTIME_RESULT}"
    DEPFILE "${CMAKE_CURRENT_BINARY_DIR}/Actions/vfx/vfx-runtime/result.d"
    STATIC_INPUTS "${CMAKE_CURRENT_SOURCE_DIR}/ContentSource/VFX/effects.json"
    ARGS --source-root "${CMAKE_CURRENT_SOURCE_DIR}" --build-root "${CMAKE_CURRENT_BINARY_DIR}")
add_custom_target(hs_vfx_products DEPENDS "${HS_VFX_RUNTIME_RESULT}")
add_executable(hs_render_vfx_texture_package
    Source/Apps/RenderVfxTexturePackage/main.cpp)
target_link_libraries(hs_render_vfx_texture_package PRIVATE
    hs_asset_pipeline hs_render_data_texture hs_core nlohmann_json::nlohmann_json)
target_compile_definitions(hs_render_vfx_texture_package PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
hs_configure_target(hs_render_vfx_texture_package)
set(HS_RENDER_VFX_TEXTURE_RESULTS)
foreach(texture_name IN ITEMS vfx_gradient_lut vfx_noise_basis_2d vfx_noise_volume_64 vfx_stbn_scalar)
    set(texture_result
        "${CMAKE_CURRENT_BINARY_DIR}/Actions/render/texture/${texture_name}/result.json")
    hs_add_asset_action(
        BUILDER hs_render_vfx_texture_package
        RESULT "${texture_result}"
        DEPFILE "${CMAKE_CURRENT_BINARY_DIR}/Actions/render/texture/${texture_name}/result.d"
        UPSTREAM_RESULTS "${HS_VFX_RUNTIME_RESULT}"
        ARGS --build-root "${CMAKE_CURRENT_BINARY_DIR}" --name "${texture_name}")
    list(APPEND HS_RENDER_VFX_TEXTURE_RESULTS "${texture_result}")
endforeach()
set(HS_RUNTIME_FULL_RESULTS
    "${HS_COATED_DFG_RESULT}"
    "${HS_QUALITY_PROFILES_RESULT}"
    "${HS_VOLUMETRIC_MEDIA_RESULT}"
    "${HS_SCENE_HLOD_RESULT}"
    "${HS_SCENE_PROBE_RESULT}"
    "${HS_LIGHTING_PROBE_RESULT}"
    "${CMAKE_CURRENT_BINARY_DIR}/Actions/audio/result.json"
    "${HS_ARENA_LAYOUT_RESULT}"
    ${HS_SIMULATION_FINALIZER_RESULTS}
    ${HS_PRESENTATION_FINALIZER_RESULTS}
    "${CMAKE_CURRENT_BINARY_DIR}/Actions/game-data/finalize-simulation/result.json"
    "${CMAKE_CURRENT_BINARY_DIR}/Actions/game-data/finalize-presentation/result.json"
    "${CMAKE_CURRENT_BINARY_DIR}/Actions/environment/histogram/result.json"
    ${HS_ENVIRONMENT_TEXTURE_RESULTS}
    ${HS_RENDER_TEXTURE_RESULTS}
    ${HS_ENVIRONMENT_MESH_RESULTS}
    ${HS_RENDER_SHADER_RESULTS}
    ${HS_RENDER_ACTION_RESULTS}
    "${HS_VFX_RUNTIME_RESULT}"
    ${HS_RENDER_VFX_TEXTURE_RESULTS}
    ${HS_CHARACTER_ACTION_RESULTS}
    ${HS_CHARACTER_TEXTURE_RESULTS})
if(HS_BUILD_RUNTIME)
    set(HS_TERRAIN_SURFACE_INPUT_RESULTS
        "${HS_ARENA_LAYOUT_RESULT}"
        ${HS_ENVIRONMENT_MESH_RESULTS}
        "${CMAKE_CURRENT_BINARY_DIR}/Actions/environment/histogram/result.json"
        "${CMAKE_CURRENT_BINARY_DIR}/Actions/render/meadow_ground/result.json"
        "${CMAKE_CURRENT_BINARY_DIR}/Actions/render/terrain/result.json"
        "${CMAKE_CURRENT_BINARY_DIR}/Actions/render/material/terrain/parameters/result.json"
        "${CMAKE_CURRENT_BINARY_DIR}/Actions/render/shader/terrain/result.json"
        "${CMAKE_CURRENT_BINARY_DIR}/Actions/render/shader/runtime/terrain-page/result.json")
    foreach(channel IN ITEMS surface_ra normal detail_normal height)
        list(APPEND HS_TERRAIN_SURFACE_INPUT_RESULTS
            "${CMAKE_CURRENT_BINARY_DIR}/Actions/environment/textures/terrain/${channel}/result.json")
    endforeach()
    foreach(channel IN ITEMS gaussian surface normal detail height histogram)
        list(APPEND HS_TERRAIN_SURFACE_INPUT_RESULTS
            "${CMAKE_CURRENT_BINARY_DIR}/Actions/render/texture/environment_terrain_${channel}/result.json")
    endforeach()
    set(HS_TERRAIN_SURFACE_INPUT_LIST
        "${CMAKE_CURRENT_BINARY_DIR}/CMakeFiles/hs-content/terrain-surface-input-results.txt")
    set(HS_TERRAIN_SURFACE_INPUT
        "${CMAKE_CURRENT_BINARY_DIR}/Generations/current/terrain-surface-input.json")
    hs_write_result_list("${HS_TERRAIN_SURFACE_INPUT_LIST}" ${HS_TERRAIN_SURFACE_INPUT_RESULTS})
    hs_compose_selection(terrain-surface-input "${HS_TERRAIN_SURFACE_INPUT}"
        "${HS_TERRAIN_SURFACE_INPUT_LIST}" HS_TERRAIN_SURFACE_INPUT_RESULTS)
    set(HS_TERRAIN_SURFACE_RESULT
        "${CMAKE_CURRENT_BINARY_DIR}/Actions/render/terrain/surface/result.json")
    hs_add_asset_action(NAME hs_render_terrain_surface BUILDER hs_terrain_surface_bake
        RESULT "${HS_TERRAIN_SURFACE_RESULT}"
        DEPFILE "${CMAKE_CURRENT_BINARY_DIR}/Actions/render/terrain/surface/result.d"
        STATIC_INPUTS "${HS_TERRAIN_SURFACE_INPUT}"
        ARGS --source-root "${CMAKE_CURRENT_SOURCE_DIR}" --build-root "${CMAKE_CURRENT_BINARY_DIR}"
            --generation "${HS_TERRAIN_SURFACE_INPUT}")
    list(APPEND HS_RUNTIME_FULL_RESULTS "${HS_TERRAIN_SURFACE_RESULT}")

    set(HS_SCENE_PROBE_BAKE_INPUT_LIST
        "${CMAKE_CURRENT_BINARY_DIR}/CMakeFiles/hs-content/scene-probe-bake-input-results.txt")
    hs_write_result_list("${HS_SCENE_PROBE_BAKE_INPUT_LIST}" ${HS_SCENE_RENDER_RESULTS})

    set(HS_SCENE_PROBE_BAKE_INPUT
        "${CMAKE_CURRENT_BINARY_DIR}/Generations/current/scene-probe-bake-input.json")
    hs_compose_selection(scene-probe-bake-input "${HS_SCENE_PROBE_BAKE_INPUT}"
        "${HS_SCENE_PROBE_BAKE_INPUT_LIST}" HS_SCENE_RENDER_RESULTS
        "${HS_SCENE_PROBE_RESULT}"
        "${HS_LIGHTING_PROBE_RESULT}"
        "${HS_QUALITY_PROFILES_RESULT}"
        "${HS_COATED_DFG_RESULT}"
        "${HS_TERRAIN_SURFACE_RESULT}"
        "${CMAKE_CURRENT_BINARY_DIR}/Actions/render/shader/runtime/terrain-page/result.json"
        "${CMAKE_CURRENT_BINARY_DIR}/Actions/render/shader/runtime/fullscreen/result.json"
        "${CMAKE_CURRENT_BINARY_DIR}/Actions/render/shader/runtime/light-list/result.json"
        "${CMAKE_CURRENT_BINARY_DIR}/Actions/render/shader/runtime/local-probe-bake/result.json")
    set(HS_SCENE_PROBE_BAKED_RESULT
        "${CMAKE_CURRENT_BINARY_DIR}/Actions/render/lighting/scene-probes-baked/result.json")
    hs_add_asset_action(NAME hs_render_scene_probe_bake BUILDER hs_scene_probe_bake
        RESULT "${HS_SCENE_PROBE_BAKED_RESULT}"
        DEPFILE "${CMAKE_CURRENT_BINARY_DIR}/Actions/render/lighting/scene-probes-baked/result.d"
        STATIC_INPUTS "${HS_SCENE_PROBE_BAKE_INPUT}"
        ARGS --source-root "${CMAKE_CURRENT_SOURCE_DIR}" --build-root "${CMAKE_CURRENT_BINARY_DIR}"
            --generation "${HS_SCENE_PROBE_BAKE_INPUT}")
    list(REMOVE_ITEM HS_RUNTIME_FULL_RESULTS "${HS_SCENE_PROBE_RESULT}")
    list(APPEND HS_RUNTIME_FULL_RESULTS "${HS_SCENE_PROBE_BAKED_RESULT}")
endif()
set(HS_RUNTIME_FULL_RESULT_LIST
    "${CMAKE_CURRENT_BINARY_DIR}/CMakeFiles/hs-content/runtime-full-results.txt")
hs_write_result_list("${HS_RUNTIME_FULL_RESULT_LIST}" ${HS_RUNTIME_FULL_RESULTS})
set(HS_SHIPPING_INPUTS_STAMP
    "${CMAKE_CURRENT_BINARY_DIR}/CMakeFiles/hs-content/shipping-inputs.sha256")
add_custom_command(
    OUTPUT "${HS_SHIPPING_INPUTS_STAMP}"
    COMMAND "${CMAKE_COMMAND}"
        "-DRESULT_LIST=${HS_RUNTIME_FULL_RESULT_LIST}"
        "-DOUTPUT=${HS_SHIPPING_INPUTS_STAMP}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/ShippingInputs.cmake"
    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/cmake/ShippingInputs.cmake"
        "${HS_RUNTIME_FULL_RESULT_LIST}" ${HS_RUNTIME_FULL_RESULTS}
    VERBATIM)
add_custom_command(
    OUTPUT "${HS_RUNTIME_DIRECTORY}/${HS_SHIPPING_PACK_RELATIVE_PATH}"
        "${CMAKE_CURRENT_BINARY_DIR}/${HS_SHIPPING_SOURCE_RELATIVE_PATH}"
    COMMAND "$<TARGET_FILE:hs_content_linker>" --build-root "${CMAKE_CURRENT_BINARY_DIR}"
        --font "${HS_FONT_DIRECTORY}/NotoSansKR.ttf"
        --renderer-result-list "${HS_RUNTIME_FULL_RESULT_LIST}"
    DEPENDS hs_content_linker "${HS_FONT_DIRECTORY}/NotoSansKR.ttf"
        "${HS_RUNTIME_FULL_RESULT_LIST}" "${HS_SHIPPING_INPUTS_STAMP}"
    VERBATIM)
add_custom_target(hs_shipping_image
    DEPENDS "${HS_RUNTIME_DIRECTORY}/${HS_SHIPPING_PACK_RELATIVE_PATH}")
hs_compose_selection(runtime-full "${CMAKE_CURRENT_BINARY_DIR}/Generations/current/runtime-full.json"
    "${HS_RUNTIME_FULL_RESULT_LIST}" HS_RUNTIME_FULL_RESULTS ${HS_TRANSLUCENCY_DIAGNOSTICS_SHADER_RESULT})
add_custom_target(hs_content_generation
    DEPENDS "${CMAKE_CURRENT_BINARY_DIR}/Generations/current/runtime-full.json")
