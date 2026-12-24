cmake_minimum_required(VERSION 4.4)

project(ProjectHS VERSION 0.2.0 LANGUAGES C CXX)

set(HS_SHIPPING_PACK_RELATIVE_PATH "Content/content.hsp")
set(HS_SHIPPING_SOURCE_RELATIVE_PATH "Actions/shipping/content.generated.cpp")
set(HS_RUNTIME_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}")
set(HS_NATIVE_HOST_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/bin")

include(FetchContent)

if(MSVC AND CMAKE_GENERATOR MATCHES "Ninja")
    # Project the object-owned JSON header closure into Ninja's MSVC protocol.
    # Localized /showIncludes text is not a reliable dependency interchange.
    set(HS_MSVC_INCLUDE_PROJECTOR "${CMAKE_CURRENT_SOURCE_DIR}/cmake/MsvcIncludeProjection.cmake")
    file(SHA256 "${HS_MSVC_INCLUDE_PROJECTOR}" HS_MSVC_INCLUDE_PROJECTOR_ID)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${HS_MSVC_INCLUDE_PROJECTOR}")
    foreach(language IN ITEMS C CXX)
        set(CMAKE_${language}_COMPILER_LAUNCHER
            "${CMAKE_COMMAND}" "-DHS_INCLUDE_PROJECTOR_ID=${HS_MSVC_INCLUDE_PROJECTOR_ID}"
            -P "${HS_MSVC_INCLUDE_PROJECTOR}" -- ${CMAKE_${language}_COMPILER_LAUNCHER})
        set(CMAKE_${language}_CL_SHOWINCLUDES_PREFIX "Note: including file: ")
    endforeach()
    set(CMAKE_CL_SHOWINCLUDES_PREFIX "Note: including file: ")
endif()

set(CMAKE_C_STANDARD 17)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

option(HS_BUILD_TESTS "Build Project HS tests" OFF)
if(HS_BUILD_TESTS)
    cmake_file_api(QUERY API_VERSION 1 CODEMODEL 2.9)
else()
    file(REMOVE "${CMAKE_CURRENT_BINARY_DIR}/CTestTestfile.cmake")
endif()
option(HS_BUILD_RUNTIME "Build the D3D12 runtime and applications" ON)
option(HS_BUILD_CONTENT_TOOLS "Build FBX content cooker and content-dependent tests" ON)

if(CMAKE_CONFIGURATION_TYPES)
    message(FATAL_ERROR "Project HS supports single-config generators only (use the Ninja presets in CMakePresets.json).")
endif()
string(TOUPPER "${CMAKE_BUILD_TYPE}" HS_BUILD_TYPE_UPPER)
if(HS_BUILD_TYPE_UPPER STREQUAL "RELEASE")
    set(HS_SINGLE_CONFIG_RELEASE ON)
endif()
if(HS_BUILD_RUNTIME AND NOT HS_BUILD_CONTENT_TOOLS AND HS_SINGLE_CONFIG_RELEASE)
    foreach(shipping_input IN ITEMS
            "${HS_SHIPPING_SOURCE_RELATIVE_PATH}" "${HS_SHIPPING_PACK_RELATIVE_PATH}")
        if(NOT EXISTS "${CMAKE_CURRENT_BINARY_DIR}/${shipping_input}")
            message(FATAL_ERROR
                "Prebuilt Release requires ${shipping_input} in ${CMAKE_CURRENT_BINARY_DIR}; build with HS_BUILD_CONTENT_TOOLS=ON to produce the shipping pair first.")
        endif()
    endforeach()
endif()
if(HS_BUILD_RUNTIME AND HS_SINGLE_CONFIG_RELEASE)
    install(SCRIPT "${CMAKE_CURRENT_SOURCE_DIR}/cmake/install_release_begin.cmake" COMPONENT Runtime)
endif()

if(MSVC AND CMAKE_GENERATOR MATCHES "Ninja")
    # Each completed object owns its dependency snapshot. Querying Ninja's
    # shared writable deps log during a parallel build races Windows file locks.
    string(APPEND CMAKE_C_COMPILE_OBJECT " /sourceDependencies <OBJECT>.hsdeps.json")
    string(APPEND CMAKE_CXX_COMPILE_OBJECT " /sourceDependencies <OBJECT>.hsdeps.json")
endif()

set(TF_BUILD_BENCHMARKS OFF CACHE BOOL "" FORCE)
set(TF_BUILD_CUDA OFF CACHE BOOL "" FORCE)
set(TF_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(TF_BUILD_MODULES OFF CACHE BOOL "" FORCE)
set(TF_BUILD_PROFILER OFF CACHE BOOL "" FORCE)
set(TF_BUILD_TESTS OFF CACHE BOOL "" FORCE)
FetchContent_Declare(
    taskflow
    URL https://github.com/taskflow/taskflow/archive/45366fe5bc4f2f8ec9aa590b40c504e296886865.tar.gz
    URL_HASH SHA256=F10440E2630C5084B7905AF91AD0677507C6C09DA747620C7C503BE4FACFBA98
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
)
FetchContent_MakeAvailable(taskflow)
include(cmake/patches/taskflow-async-admission.cmake)
hs_patch_taskflow("${taskflow_SOURCE_DIR}")

if(HS_BUILD_RUNTIME OR HS_BUILD_CONTENT_TOOLS)
    FetchContent_Declare(
        nlohmann_json
        URL https://github.com/nlohmann/json/releases/download/v3.12.0/json.tar.xz
        URL_HASH SHA256=42F6E95CAD6EC532FD372391373363B62A14AF6D771056DBFC86160E6DFFF7AA
        DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    )
    FetchContent_MakeAvailable(nlohmann_json)
endif()

if(HS_BUILD_CONTENT_TOOLS OR (HS_BUILD_RUNTIME AND NOT HS_SINGLE_CONFIG_RELEASE))
    set(BUILD_TOOLS OFF CACHE BOOL "" FORCE)
    set(BUILD_SAMPLE OFF CACHE BOOL "" FORCE)
    set(BUILD_DX11 ${HS_BUILD_CONTENT_TOOLS} CACHE BOOL "" FORCE)
    FetchContent_Declare(
        directxtex
        GIT_REPOSITORY https://github.com/microsoft/DirectXTex.git
        GIT_TAG 4feb3e11a020f35b796fc769a74216a555d4f5ef
    )
    FetchContent_MakeAvailable(directxtex)
    if(HS_BUILD_CONTENT_TOOLS)
        include(cmake/patches/directxtex-bc7-batch.cmake)
        hs_patch_directxtex_bc7("${directxtex_SOURCE_DIR}")
    endif()
endif()

if(HS_BUILD_RUNTIME OR HS_BUILD_CONTENT_TOOLS)
    set(HS_FONT_DIRECTORY "${FETCHCONTENT_BASE_DIR}/notosanskr")
    if(HS_BUILD_RUNTIME AND NOT HS_SINGLE_CONFIG_RELEASE)
        set(HS_FONT_DIRECTORY "${HS_RUNTIME_DIRECTORY}/Fonts")
    endif()
    file(MAKE_DIRECTORY "${HS_FONT_DIRECTORY}")
    if(HS_BUILD_CONTENT_TOOLS OR NOT HS_SINGLE_CONFIG_RELEASE)
        file(
            DOWNLOAD
            "https://raw.githubusercontent.com/google/fonts/7ff85c87f93ea6cca5f41c69f2e4edcb90240f26/ofl/notosanskr/NotoSansKR%5Bwght%5D.ttf"
            "${HS_FONT_DIRECTORY}/NotoSansKR.ttf"
            EXPECTED_HASH SHA256=194018E6B2B293A7964F037B25C0249CE1418BC9AB3C971060A03AA57861E252
            TLS_VERIFY ON
        )
    endif()
    file(
        DOWNLOAD
        "https://raw.githubusercontent.com/google/fonts/7ff85c87f93ea6cca5f41c69f2e4edcb90240f26/ofl/notosanskr/OFL.txt"
        "${HS_FONT_DIRECTORY}/NotoSansKR-OFL.txt"
        EXPECTED_HASH SHA256=1C05C68C34F9708415AADA51F17E1B0092D2CEA709BF4A94CD38114F9E73D7D9
        TLS_VERIFY ON
    )

endif()

if(HS_BUILD_RUNTIME)
    if(NOT HS_SINGLE_CONFIG_RELEASE)
        FetchContent_Declare(
            imgui
            GIT_REPOSITORY https://github.com/ocornut/imgui.git
            GIT_TAG v1.91.9b
            GIT_SHALLOW TRUE
        )
        FetchContent_MakeAvailable(imgui)
    endif()

    FetchContent_Declare(
        agility
        URL https://www.nuget.org/api/v2/package/Microsoft.Direct3D.D3D12/1.619.4
        URL_HASH SHA256=D30F756CE05BB4B7705FC1B04A5DED32ED62F2C2A2B392AE8D3318181395C8BC
        DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    )
    FetchContent_MakeAvailable(agility)

    if(NOT HS_SINGLE_CONFIG_RELEASE)
    FetchContent_Declare(
        winpix
        URL https://www.nuget.org/api/v2/package/WinPixEventRuntime/1.0.240308001
        URL_HASH SHA256=726ACC93D6968E2146261A1E415521747D50AD69894C2B42B5D0D4C29FD66EC4
        DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    )
    FetchContent_MakeAvailable(winpix)
    add_library(WinPixEventRuntime SHARED IMPORTED GLOBAL)
    set_target_properties(
        WinPixEventRuntime PROPERTIES
        IMPORTED_IMPLIB "${winpix_SOURCE_DIR}/bin/x64/WinPixEventRuntime.lib"
        IMPORTED_LOCATION "${winpix_SOURCE_DIR}/bin/x64/WinPixEventRuntime.dll"
        INTERFACE_INCLUDE_DIRECTORIES "${winpix_SOURCE_DIR}/Include"
    )
    endif()

    set(D3D12MA_BUILD_SAMPLE OFF CACHE BOOL "" FORCE)
    set(D3D12MA_AGILITY_SDK_DIRECTORY "${agility_SOURCE_DIR}" CACHE STRING "" FORCE)
    FetchContent_Declare(
        d3d12ma
        GIT_REPOSITORY https://github.com/GPUOpen-LibrariesAndSDKs/D3D12MemoryAllocator.git
        GIT_TAG 1d86c1130f61453634b1df85782e1fecfd59a525
    )
    FetchContent_MakeAvailable(d3d12ma)
endif()

set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/lib")
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${HS_NATIVE_HOST_DIRECTORY}")
set(CMAKE_PDB_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/symbols")

function(hs_configure_target target)
    target_compile_features(${target} PUBLIC cxx_std_23)
    if(target MATCHES "^hs_.*tests$" OR target STREQUAL "hs_generation_reader_probe")
        set_target_properties(${target} PROPERTIES EXCLUDE_FROM_ALL TRUE)
    endif()
    if(MSVC)
        get_target_property(kind ${target} TYPE)
        if(kind STREQUAL "EXECUTABLE")
            # Agility SDK exports are read from the executable; no client links to it.
            target_link_options(${target} PRIVATE /NOIMPLIB /NOEXP
                "/ILK:${CMAKE_CURRENT_BINARY_DIR}/CMakeFiles/${target}.dir/${target}.ilk")
        endif()
        target_compile_options(
            ${target}
            PRIVATE /W4 /permissive- /Zc:__cplusplus /utf-8
        )
    endif()
endfunction()

include(cmake/Modules.cmake)

if(HS_BUILD_RUNTIME)
function(hs_copy_runtime_asset source destination output_list)
    get_filename_component(destination_directory "${destination}" DIRECTORY)
    add_custom_command(
        OUTPUT "${destination}"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${destination_directory}"
        COMMAND ${CMAKE_COMMAND} -E copy "${source}" "${destination}"
        DEPENDS "${source}"
        VERBATIM
    )
    set(${output_list} ${${output_list}} "${destination}" PARENT_SCOPE)
endfunction()


hs_copy_runtime_asset(
    "${agility_SOURCE_DIR}/build/native/bin/x64/D3D12Core.dll"
    "${HS_RUNTIME_DIRECTORY}/D3D12/D3D12Core.dll" HS_AGILITY_OUTPUTS)
if(NOT HS_SINGLE_CONFIG_RELEASE)
    hs_copy_runtime_asset(
        "${agility_SOURCE_DIR}/build/native/bin/x64/d3d12SDKLayers.dll"
        "${HS_RUNTIME_DIRECTORY}/D3D12/d3d12SDKLayers.dll" HS_AGILITY_OUTPUTS)
    hs_copy_runtime_asset(
        "${winpix_SOURCE_DIR}/bin/x64/WinPixEventRuntime.dll"
        "${HS_RUNTIME_DIRECTORY}/WinPixEventRuntime.dll" HS_RUNTIME_ASSET_OUTPUTS)
    hs_copy_runtime_asset(
        "${winpix_SOURCE_DIR}/bin/x64/WinPixEventRuntime.dll"
        "${HS_NATIVE_HOST_DIRECTORY}/WinPixEventRuntime.dll" HS_NATIVE_HOST_OUTPUTS)
endif()
include(cmake/RenderSDKs.cmake)
hs_configure_render_sdks()
add_custom_target(hs_runtime_native_assets DEPENDS
    ${HS_AGILITY_OUTPUTS} ${HS_NATIVE_HOST_OUTPUTS})
add_custom_target(hs_runtime_assets DEPENDS ${HS_AGILITY_OUTPUTS} ${HS_RUNTIME_ASSET_OUTPUTS})

add_executable(ProjectHS Source/Apps/ProjectHS/main.cpp
    Source/Apps/ProjectHS/command_line.cpp)
target_link_libraries(ProjectHS PRIVATE hs_runtime nlohmann_json::nlohmann_json)
target_include_directories(ProjectHS BEFORE PRIVATE "${agility_SOURCE_DIR}/build/native/include")
target_compile_definitions(ProjectHS PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
target_compile_definitions(ProjectHS PRIVATE $<$<NOT:$<CONFIG:Release>>:HS_DEVELOPMENT_TOOLS=1>)
hs_configure_target(ProjectHS)
if(MSVC)
    target_sources(ProjectHS PRIVATE "Source/Apps/Common/per_monitor_dpi.manifest")
endif()
set_property(TARGET ProjectHS PROPERTY RUNTIME_OUTPUT_DIRECTORY "${HS_RUNTIME_DIRECTORY}")
add_dependencies(ProjectHS hs_runtime_assets)

if(NOT HS_SINGLE_CONFIG_RELEASE)
add_executable(hs_experiment Source/Apps/Experiment/main.cpp)
target_link_libraries(
    hs_experiment PRIVATE hs_runtime hs_gameplay hs_game_rules_io hs_presentation hs_asset_manifest nlohmann_json::nlohmann_json
)
target_compile_definitions(
    hs_experiment PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX
                          $<$<NOT:$<CONFIG:Release>>:HS_DEVELOPMENT_TOOLS=1>
)
hs_configure_target(hs_experiment)
if(MSVC)
    target_sources(hs_experiment PRIVATE "Source/Apps/Common/per_monitor_dpi.manifest")
endif()
add_dependencies(hs_experiment hs_runtime_native_assets)
endif()

if(HS_BUILD_TESTS)
add_executable(hs_render_test_runner Source/Apps/RenderTestRunner/main.cpp)
target_link_libraries(
    hs_render_test_runner PRIVATE hs_renderer_d3d12 hs_render_data hs_renderer_catalog_io hs_shipping_image_io hs_shipping_content hs_jobs hs_environment_layout nlohmann_json::nlohmann_json
)
target_include_directories(hs_render_test_runner BEFORE PRIVATE "$<TARGET_PROPERTY:hs_renderer_d3d12_common,INCLUDE_DIRECTORIES>")
target_compile_definitions(hs_render_test_runner PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX
    "$<TARGET_PROPERTY:hs_renderer_d3d12_common,COMPILE_DEFINITIONS>")
if(MSVC)
    target_sources(hs_render_test_runner PRIVATE "Source/Apps/Common/per_monitor_dpi.manifest")
endif()
hs_configure_target(hs_render_test_runner)
add_dependencies(hs_render_test_runner hs_runtime_native_assets)
endif()
if(HS_BUILD_CONTENT_TOOLS)
    add_executable(hs_scene_probe_bake
        Source/Apps/SceneProbeBake/main.cpp
        Source/Apps/Common/world_transport_scene.cpp)
    target_link_libraries(hs_scene_probe_bake PRIVATE hs_asset_pipeline hs_probe_baker hs_render_data
        hs_asset_manifest hs_jobs hs_environment_layout nlohmann_json::nlohmann_json)
    target_compile_definitions(hs_scene_probe_bake PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
    hs_configure_target(hs_scene_probe_bake)
    if(MSVC)
        target_sources(hs_scene_probe_bake PRIVATE "Source/Apps/Common/per_monitor_dpi.manifest")
    endif()
    add_dependencies(hs_scene_probe_bake hs_runtime_native_assets)
    add_executable(hs_terrain_surface_bake
        Source/Apps/TerrainSurfaceBake/main.cpp)
    target_link_libraries(hs_terrain_surface_bake PRIVATE hs_asset_pipeline hs_probe_baker hs_render_data hs_terrain_surface
        hs_asset_manifest $<COMPILE_ONLY:hs_environment_layout> nlohmann_json::nlohmann_json DirectXTex d3d11 dxgi)
    target_compile_definitions(hs_terrain_surface_bake PRIVATE
        WIN32_LEAN_AND_MEAN NOMINMAX)
    hs_configure_target(hs_terrain_surface_bake)
    if(MSVC)
        target_sources(hs_terrain_surface_bake PRIVATE "Source/Apps/Common/per_monitor_dpi.manifest")
    endif()
    add_dependencies(hs_terrain_surface_bake hs_runtime_native_assets)
endif()
endif()

if(HS_BUILD_CONTENT_TOOLS OR (HS_BUILD_RUNTIME AND NOT HS_SINGLE_CONFIG_RELEASE))
    add_executable(hs_combat_sim Source/Apps/CombatSim/main.cpp)
    target_link_libraries(
        hs_combat_sim PRIVATE hs_gameplay hs_game_rules_io hs_asset_manifest nlohmann_json::nlohmann_json
    )
    target_compile_definitions(hs_combat_sim PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
    hs_configure_target(hs_combat_sim)
endif()

if(HS_BUILD_CONTENT_TOOLS)
    include(cmake/ContentActions.cmake)
endif()

if(HS_BUILD_RUNTIME)
    set_source_files_properties("${CMAKE_CURRENT_BINARY_DIR}/${HS_SHIPPING_SOURCE_RELATIVE_PATH}" PROPERTIES GENERATED TRUE)
    add_library(hs_shipping_content OBJECT EXCLUDE_FROM_ALL "${CMAKE_CURRENT_BINARY_DIR}/${HS_SHIPPING_SOURCE_RELATIVE_PATH}")
    target_link_libraries(hs_shipping_content PRIVATE hs_runtime_contracts)
    target_link_libraries(hs_shipping_content PUBLIC hs_core)
    hs_configure_target(hs_shipping_content)
    target_link_libraries(ProjectHS PRIVATE hs_shipping_content)
    if(TARGET hs_experiment)
        target_link_libraries(hs_experiment PRIVATE hs_shipping_content)
    endif()
    if(HS_BUILD_CONTENT_TOOLS)
        foreach(consumer IN ITEMS hs_shipping_image hs_experiment hs_render_test_runner)
            if(TARGET ${consumer})
                add_dependencies(${consumer} ProjectHS)
            endif()
        endforeach()
    endif()
endif()

if(HS_BUILD_TESTS)
    set(CMAKE_TEST_BUILD_DEPENDS ON)
    enable_testing()
    add_executable(hs_tests Tests/foundation_tests.cpp)
    target_link_libraries(hs_tests PRIVATE hs_core hs_jobs)
    hs_configure_target(hs_tests)
    add_test(NAME foundation.core COMMAND hs_tests)
    add_test(NAME architecture.layers COMMAND ${CMAKE_COMMAND}
        -DBUILD_ROOT=${CMAKE_BINARY_DIR} -DCONFIG=$<CONFIG>
        -DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}
        -P ${CMAKE_CURRENT_SOURCE_DIR}/Tests/check_architecture.cmake)
    add_executable(hs_simulation_tests Tests/simulation_tests.cpp)
    target_link_libraries(hs_simulation_tests PRIVATE hs_core hs_game_rules hs_gameplay)
    hs_configure_target(hs_simulation_tests)
    add_test(NAME simulation.determinism-core COMMAND hs_simulation_tests)
    add_executable(hs_vfx_session_state_tests Tests/vfx_session_state_tests.cpp)
    target_link_libraries(hs_vfx_session_state_tests PRIVATE hs_runtime_contracts)
    target_include_directories(hs_vfx_session_state_tests PRIVATE Source/Runtime/Private)
    hs_configure_target(hs_vfx_session_state_tests)
    add_test(NAME runtime.vfx-session-state COMMAND hs_vfx_session_state_tests)
    add_executable(hs_ui_command_admission_tests Tests/ui_command_admission_tests.cpp)
    target_link_libraries(hs_ui_command_admission_tests PRIVATE hs_presentation)
    hs_configure_target(hs_ui_command_admission_tests)
    add_test(NAME runtime.ui-command-admission COMMAND hs_ui_command_admission_tests)
    add_executable(hs_render_graph_validation_tests Tests/render_graph_validation_tests.cpp
        Source/RendererD3D12/Private/render_graph_validation.cpp)
    target_include_directories(hs_render_graph_validation_tests PRIVATE Source/RendererD3D12/Private)
    target_link_libraries(hs_render_graph_validation_tests PRIVATE hs_core hs_render_data_values)
    target_compile_definitions(hs_render_graph_validation_tests PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
    hs_configure_target(hs_render_graph_validation_tests)
    add_test(NAME rendering.graph-range-validation COMMAND hs_render_graph_validation_tests)
    set_tests_properties(rendering.graph-range-validation PROPERTIES TIMEOUT 30)
    if(HS_BUILD_CONTENT_TOOLS)
        if(CMAKE_GENERATOR MATCHES "Ninja")
            find_package(Python3 REQUIRED COMPONENTS Interpreter)
            add_executable(hs_generation_reader_probe Tests/generation_reader_probe.cpp)
            target_link_libraries(hs_generation_reader_probe PRIVATE hs_asset_manifest hs_asset_pipeline nlohmann_json::nlohmann_json)
            hs_configure_target(hs_generation_reader_probe)
            add_test(NAME content.generation-lifetime COMMAND "${Python3_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/Tests/check_generation_lifetime.py"
                --generation "$<TARGET_FILE:hs_generation>" --probe "$<TARGET_FILE:hs_generation_reader_probe>"
                BUILD_DEPENDS hs_generation hs_generation_reader_probe)
        endif()
        add_executable(hs_gameplay_tests Tests/gameplay_tests.cpp Tests/gameplay_test_support.cpp
            Tests/gameplay_combat_tests.cpp Tests/gameplay_skill_tests.cpp
            Tests/gameplay_progression_tests.cpp Tests/gameplay_presentation_tests.cpp)
        target_link_libraries(hs_gameplay_tests PRIVATE hs_core hs_gameplay
            hs_game_rules_io hs_presentation hs_presentation_io hs_asset_pipeline
            nlohmann_json::nlohmann_json)
        hs_configure_target(hs_gameplay_tests)
        foreach(suite IN ITEMS combat progression presentation)
            if(suite STREQUAL "presentation")
                set(test_name simulation.presentation-contract)
            else()
                set(test_name simulation.${suite})
            endif()
            add_test(NAME ${test_name} COMMAND hs_gameplay_tests ${suite}
                BUILD_DEPENDS
                    "${CMAKE_CURRENT_BINARY_DIR}/Actions/game-data/simulation-payload/result.json"
                    "${CMAKE_CURRENT_BINARY_DIR}/Actions/game-data/presentation-payload/result.json")
            set_tests_properties(${test_name} PROPERTIES TIMEOUT 120)
        endforeach()
    endif()
    if(HS_BUILD_RUNTIME)
        add_executable(hs_residency_streaming_tests Tests/residency_streaming_tests.cpp)
        target_link_libraries(hs_residency_streaming_tests PRIVATE hs_renderer_d3d12 D3D12MemoryAllocator)
        target_compile_definitions(hs_residency_streaming_tests PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
        target_include_directories(hs_residency_streaming_tests PRIVATE Source/RendererD3D12/Private)
        hs_configure_target(hs_residency_streaming_tests)
        add_dependencies(hs_residency_streaming_tests hs_runtime_native_assets)
        add_test(NAME rendering.residency-streaming COMMAND hs_residency_streaming_tests)
        add_executable(hs_render_graph_multi_queue_tests Tests/render_graph_multi_queue_tests.cpp)
        target_link_libraries(hs_render_graph_multi_queue_tests PRIVATE
            hs_renderer_d3d12 hs_render_data hs_jobs D3D12MemoryAllocator d3d12 dxgi)
        target_include_directories(hs_render_graph_multi_queue_tests PRIVATE Source/RendererD3D12/Private)
        target_compile_definitions(hs_render_graph_multi_queue_tests PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
        hs_configure_target(hs_render_graph_multi_queue_tests)
        add_dependencies(hs_render_graph_multi_queue_tests hs_runtime_native_assets)
        add_test(NAME rendering.multi-queue-graph COMMAND hs_render_graph_multi_queue_tests)
        set_tests_properties(rendering.multi-queue-graph PROPERTIES TIMEOUT 90 RESOURCE_LOCK projecths_d3d12)
        add_test(NAME rendering.cluster-retest COMMAND hs_render_test_runner
            --frames=24
            --surface=visibility --geometry=indexed --barriers=enhanced --validation
            --persistent-scene-probe --require-multi-queue
            BUILD_DEPENDS hs_render_test_runner)
        set_tests_properties(rendering.cluster-retest PROPERTIES TIMEOUT 120 RESOURCE_LOCK projecths_d3d12)
        add_executable(hs_runtime_tests Tests/runtime_tests.cpp Tests/graphics_settings_tests.cpp)
        target_link_libraries(hs_runtime_tests PRIVATE hs_runtime hs_presentation)
        target_compile_definitions(hs_runtime_tests PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX $<$<NOT:$<CONFIG:Release>>:HS_DEVELOPMENT_TOOLS=1>)
        target_include_directories(hs_runtime_tests PRIVATE Source/Runtime/Private)
        hs_configure_target(hs_runtime_tests)
        add_test(NAME runtime.integration COMMAND hs_runtime_tests)
        set_tests_properties(runtime.integration PROPERTIES TIMEOUT 30)
    endif()

    get_property(HS_REGISTERED_TESTS DIRECTORY PROPERTY TESTS)
    foreach(test_name IN LISTS HS_REGISTERED_TESTS)
        get_property(test_labels TEST ${test_name} PROPERTY LABELS)
        if(test_name MATCHES "^(foundation|architecture)\\.")
            list(APPEND test_labels core)
        endif()
        if(test_name MATCHES "^simulation\\.")
            list(APPEND test_labels gameplay)
        endif()
        if(test_name MATCHES "^content\\.")
            list(APPEND test_labels content)
        endif()
        if(test_name MATCHES "^runtime\\.")
            list(APPEND test_labels runtime)
        endif()
        if(test_name MATCHES "^rendering\\.")
            list(APPEND test_labels render)
        endif()
        get_test_property(${test_name} RESOURCE_LOCK test_resource_lock)
        if(test_resource_lock STREQUAL "projecths_d3d12")
            list(APPEND test_labels gpu)
        else()
            list(APPEND test_labels cpu)
        endif()
        list(REMOVE_DUPLICATES test_labels)
        set_tests_properties(${test_name} PROPERTIES LABELS "${test_labels}")
    endforeach()
endif()

if(HS_BUILD_RUNTIME)
install(
    TARGETS ProjectHS
    RUNTIME DESTINATION .
    COMPONENT Runtime
)
install(
    FILES "${agility_SOURCE_DIR}/build/native/bin/x64/D3D12Core.dll"
    DESTINATION D3D12
    COMPONENT Runtime
)
if(NOT HS_SINGLE_CONFIG_RELEASE)
    install(
        FILES "${winpix_SOURCE_DIR}/bin/x64/WinPixEventRuntime.dll"
        DESTINATION .
        CONFIGURATIONS Debug RelWithDebInfo MinSizeRel
        COMPONENT Runtime
    )
endif()
install(
    FILES "${HS_FONT_DIRECTORY}/NotoSansKR-OFL.txt"
    DESTINATION Licenses
    COMPONENT Runtime
)
get_filename_component(hs_pack_directory "${HS_SHIPPING_PACK_RELATIVE_PATH}" DIRECTORY)
install(FILES "${HS_RUNTIME_DIRECTORY}/${HS_SHIPPING_PACK_RELATIVE_PATH}"
    DESTINATION "${hs_pack_directory}" COMPONENT Runtime)
install(FILES ThirdPartyNotices.txt DESTINATION . COMPONENT Runtime)
if(HS_SINGLE_CONFIG_RELEASE)
    install(CODE
        "set(_hs_release_source_exe \"$<TARGET_FILE:ProjectHS>\")\nset(_hs_release_source_pack \"${HS_RUNTIME_DIRECTORY}/${HS_SHIPPING_PACK_RELATIVE_PATH}\")"
        COMPONENT Runtime)
    install(SCRIPT "${CMAKE_CURRENT_SOURCE_DIR}/cmake/install_release_finish.cmake" COMPONENT Runtime)
endif()

endif()

foreach(hs_development_host IN ITEMS hs_experiment hs_render_test_runner hs_combat_sim)
    if(TARGET ${hs_development_host})
        set_property(TARGET ${hs_development_host} PROPERTY EXCLUDE_FROM_ALL TRUE)
    endif()
endforeach()

if(MSVC AND TARGET hs_experiment)
    include(cmake/OptimizedExperiment.cmake)
    hs_add_optimized_executable(hs_experiment)
endif()
