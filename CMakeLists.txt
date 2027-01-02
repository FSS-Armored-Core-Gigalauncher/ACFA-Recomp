# acfa - ReXGlue Recompiled Project
#
# The SDK package provides rexglue_project and the rexglue_setup_* functions.

cmake_minimum_required(VERSION 3.25)
project(acfa LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(REXGLUE_ENABLE_ACFA ON CACHE BOOL "Enable AC:FA forward integration" FORCE)
set(REXGLUE_ENABLE_ACVD OFF CACHE BOOL "Disable AC:VD Light Pre-Pass integration" FORCE)
if (REXSDK_DIR)
  add_subdirectory("${REXSDK_DIR}" rexglue-sdk)
else ()
  find_package(rexglue 0.15.0 REQUIRED CONFIG)
endif ()

# Shared AC Recomp Core (process guard, DLL search lock, --version-json build stamps).
set(_ac_core_local "")
if (DEFINED AC_CORE_DIR AND EXISTS "${AC_CORE_DIR}/CMakeLists.txt")
  set(_ac_core_local "${AC_CORE_DIR}")
elseif (EXISTS "D:/AC-Recomp/ac-recomp-core/CMakeLists.txt")
  set(_ac_core_local "D:/AC-Recomp/ac-recomp-core")
elseif (EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../ac-recomp-core/CMakeLists.txt")
  get_filename_component(_ac_core_local "${CMAKE_CURRENT_SOURCE_DIR}/../ac-recomp-core" ABSOLUTE)
endif ()
if (_ac_core_local)
  message(STATUS "[acfa] Using local ac-recomp-core: ${_ac_core_local}")
  add_subdirectory("${_ac_core_local}" ac-recomp-core)
else ()
  include(FetchContent)
  FetchContent_Declare(
    ac_recomp_core
    GIT_REPOSITORY https://github.com/FSS-Armored-Core-Gigalauncher/ac-recomp-core.git
    GIT_TAG 77c7de697764bf0411c9d48754ab07de1f7396cd
  )
  FetchContent_MakeAvailable(ac_recomp_core)
endif ()

option(ACFA_CINDER_AUTO_COMPILE "Run incremental Cinder (.cnd) shader compilation before build" ON)
if (WIN32 AND ACFA_CINDER_AUTO_COMPILE)
  set(_acfa_cinder_sdk_args "")
  if (REXSDK_DIR)
    list(APPEND _acfa_cinder_sdk_args -RexSdkDir "${REXSDK_DIR}")
  endif ()
  add_custom_target(acfa_cinder_shaders
    COMMAND powershell -NoProfile -ExecutionPolicy Bypass -File "${CMAKE_CURRENT_SOURCE_DIR}/scripts/compile_cinder.ps1" ${_acfa_cinder_sdk_args} -Quiet
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
    COMMENT "Cinder incremental shader & ABI check/compile"
    VERBATIM
  )
  if (TARGET rexgpu-xenos-d3d12)
    add_dependencies(rexgpu-xenos-d3d12 acfa_cinder_shaders)
  endif ()
endif ()

rexglue_project(acfa OUTPUT_DIR generated)

# Host sources. src/main.cpp stays on the executable.
set(ACFA_HOST_SOURCES src/acfa_hooks.cpp src/acfa_smd4_synth.cpp src/acfa_mesh_cache.cpp src/acfa_mission_presets.cpp)

# OBJECT and never STATIC, an archive drops the REX_EXPORT symbols.
add_library(acfa_common OBJECT ${ACFA_HOST_SOURCES})
rexglue_setup_host_library(acfa_common)

if (WIN32)
  add_executable(acfa WIN32 src/main.cpp src/acfa_debug_ui.cpp src/acfa_music.cpp src/acfa_point_lights.cpp src/acfa_material_studio.cpp src/acfa_cubemaps.cpp src/acfa_space_sky.cpp src/acfa_workbench_ipc.cpp src/acfa_save_paths.cpp)
else ()
  add_executable(acfa src/main.cpp src/acfa_debug_ui.cpp src/acfa_music.cpp src/acfa_point_lights.cpp src/acfa_material_studio.cpp src/acfa_cubemaps.cpp src/acfa_space_sky.cpp src/acfa_workbench_ipc.cpp src/acfa_save_paths.cpp)
endif ()

rexglue_setup_target(acfa)
target_link_libraries(acfa PRIVATE acfa_common ac::core)
if (TARGET libavcodec)
  target_link_libraries(acfa PRIVATE libavcodec libavutil)
endif ()
ac_core_configure_build_stamp(
  TARGET acfa
  GAME_ID "acfa"
  DISPLAY_NAME "Armored Core: For Answer"
  VERSION_FILE "${CMAKE_CURRENT_SOURCE_DIR}/VERSION.txt"
)
if (WIN32)
  target_link_libraries(acfa PRIVATE shell32 ole32 advapi32 gdi32 windowscodecs)
endif ()

add_custom_command(TARGET acfa POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E copy_if_different
    "${CMAKE_CURRENT_SOURCE_DIR}/config/gamecontrollerdb.txt"
    "$<TARGET_FILE_DIR:acfa>/gamecontrollerdb.txt"
  COMMAND ${CMAKE_COMMAND}
    "-DSRC=${CMAKE_CURRENT_SOURCE_DIR}/config/acfa.toml"
    "-DDST=$<TARGET_FILE_DIR:acfa>/acfa.toml"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/copy_if_missing.cmake"
  COMMAND ${CMAKE_COMMAND}
    "-DSRC=${CMAKE_CURRENT_SOURCE_DIR}/thirdparty/onnxruntime-dml/bin/onnxruntime.dll"
    "-DDST=$<TARGET_FILE_DIR:acfa>/onnxruntime.dll"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/copy_if_missing.cmake"
  COMMAND ${CMAKE_COMMAND}
    "-DSRC=${CMAKE_CURRENT_SOURCE_DIR}/thirdparty/onnxruntime-dml/bin/DirectML.dll"
    "-DDST=$<TARGET_FILE_DIR:acfa>/DirectML.dll"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/copy_if_missing.cmake"
  COMMAND ${CMAKE_COMMAND}
    "-DSRC=${CMAKE_CURRENT_SOURCE_DIR}/config/models/deepbump256.onnx"
    "-DDST=$<TARGET_FILE_DIR:acfa>/models/deepbump256.onnx"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/copy_if_missing.cmake"
  COMMAND ${CMAKE_COMMAND}
    "-DSRC=${CMAKE_CURRENT_SOURCE_DIR}/config/models/1x-PBRify_RoughnessV2.onnx"
    "-DDST=$<TARGET_FILE_DIR:acfa>/models/1x-PBRify_RoughnessV2.onnx"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/copy_if_missing.cmake"
  COMMAND ${CMAKE_COMMAND}
    "-DSRC=${CMAKE_CURRENT_SOURCE_DIR}/config/models/1x-PBRify_Height.onnx"
    "-DDST=$<TARGET_FILE_DIR:acfa>/models/1x-PBRify_Height.onnx"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/copy_if_missing.cmake"
  COMMAND ${CMAKE_COMMAND}
    "-DSRC=${CMAKE_CURRENT_SOURCE_DIR}/thirdparty/streamline/bin/x64/sl.interposer.dll"
    "-DDST=$<TARGET_FILE_DIR:acfa>/streamline/sl.interposer.dll"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/copy_if_different_if_exists.cmake"
  COMMAND ${CMAKE_COMMAND}
    "-DSRC=${CMAKE_CURRENT_SOURCE_DIR}/thirdparty/streamline/bin/x64/sl.common.dll"
    "-DDST=$<TARGET_FILE_DIR:acfa>/streamline/sl.common.dll"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/copy_if_different_if_exists.cmake"
  COMMAND ${CMAKE_COMMAND}
    "-DSRC=${CMAKE_CURRENT_SOURCE_DIR}/thirdparty/streamline/bin/x64/sl.dlss.dll"
    "-DDST=$<TARGET_FILE_DIR:acfa>/streamline/sl.dlss.dll"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/copy_if_different_if_exists.cmake"
  COMMAND ${CMAKE_COMMAND}
    "-DSRC=${CMAKE_CURRENT_SOURCE_DIR}/thirdparty/streamline/bin/x64/sl.reflex.dll"
    "-DDST=$<TARGET_FILE_DIR:acfa>/streamline/sl.reflex.dll"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/copy_if_different_if_exists.cmake"
  COMMAND ${CMAKE_COMMAND}
    "-DSRC=${CMAKE_CURRENT_SOURCE_DIR}/thirdparty/streamline/bin/x64/sl.pcl.dll"
    "-DDST=$<TARGET_FILE_DIR:acfa>/streamline/sl.pcl.dll"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/copy_if_different_if_exists.cmake"
  COMMAND ${CMAKE_COMMAND}
    "-DSRC=${CMAKE_CURRENT_SOURCE_DIR}/thirdparty/streamline/bin/x64/nvngx_dlss.dll"
    "-DDST=$<TARGET_FILE_DIR:acfa>/streamline/nvngx_dlss.dll"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/copy_if_different_if_exists.cmake"
  COMMAND ${CMAKE_COMMAND}
    "-DSRC=${CMAKE_CURRENT_SOURCE_DIR}/thirdparty/fidelityfx/bin/x64/amd_fidelityfx_loader_dx12.dll"
    "-DDST=$<TARGET_FILE_DIR:acfa>/fidelityfx/amd_fidelityfx_loader_dx12.dll"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/copy_if_different_if_exists.cmake"
  COMMAND ${CMAKE_COMMAND}
    "-DSRC=${CMAKE_CURRENT_SOURCE_DIR}/thirdparty/fidelityfx/bin/x64/amd_fidelityfx_upscaler_dx12.dll"
    "-DDST=$<TARGET_FILE_DIR:acfa>/fidelityfx/amd_fidelityfx_upscaler_dx12.dll"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/copy_if_different_if_exists.cmake"
  COMMAND ${CMAKE_COMMAND}
    "-DSRC=${CMAKE_CURRENT_SOURCE_DIR}/thirdparty/xess/bin/x64/libxess.dll"
    "-DDST=$<TARGET_FILE_DIR:acfa>/xess/libxess.dll"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/copy_if_different_if_exists.cmake"
  COMMAND ${CMAKE_COMMAND}
    "-DSRC=${CMAKE_CURRENT_SOURCE_DIR}/thirdparty/xess/bin/x64/libxell.dll"
    "-DDST=$<TARGET_FILE_DIR:acfa>/xess/libxell.dll"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/copy_if_different_if_exists.cmake"
  COMMAND ${CMAKE_COMMAND}
    "-DSRC=${CMAKE_CURRENT_SOURCE_DIR}/config/acfa_materials.ini"
    "-DDST=$<TARGET_FILE_DIR:acfa>/config/acfa_materials.ini"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/copy_if_different_if_exists.cmake"
  COMMAND ${CMAKE_COMMAND} -E copy_directory
    "${CMAKE_CURRENT_SOURCE_DIR}/config/presets"
    "$<TARGET_FILE_DIR:acfa>/config/presets"
  COMMAND ${CMAKE_COMMAND} -E copy_directory
    "${CMAKE_CURRENT_SOURCE_DIR}/config/pointlights"
    "$<TARGET_FILE_DIR:acfa>/config/pointlights"
  COMMAND ${CMAKE_COMMAND} -E copy_directory
    "${CMAKE_CURRENT_SOURCE_DIR}/config/space_sky"
    "$<TARGET_FILE_DIR:acfa>/config/space_sky"
  COMMENT "Deploying runtime config files for acfa"
  VERBATIM
)

# Offline D3D12 full shader & terrain-tessellation PSO precompiler CLI (deployed next to acfa.exe).
if (WIN32 AND TARGET rexgpu-xenos-d3d12)
  add_executable(acfa_shader_compiler
    src/acfa_shader_compiler_main.cpp
    src/acfa_shader_precompiler.cpp
    src/acfa_save_paths.cpp
  )
  set_target_properties(acfa_shader_compiler PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "$<TARGET_FILE_DIR:acfa>"
  )
  set(_acfa_sdk_inc "${CMAKE_CURRENT_SOURCE_DIR}/thirdparty/rexglue-sdk")
  if (REXSDK_DIR)
    set(_acfa_sdk_inc "${REXSDK_DIR}")
  endif ()
  target_include_directories(acfa_shader_compiler PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${_acfa_sdk_inc}/include"
    "${_acfa_sdk_inc}/thirdparty/stb"
  )
  target_link_libraries(acfa_shader_compiler PRIVATE
    rex::gpu-xenos-d3d12
    tomlplusplus
    shell32
    ole32
  )
  add_custom_command(TARGET acfa_shader_compiler POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
      "${CMAKE_CURRENT_SOURCE_DIR}/config/acfa_pso_catalog.xpso"
      "$<TARGET_FILE_DIR:acfa_shader_compiler>/acfa_pso_catalog.xpso"
    COMMENT "Deploying acfa_pso_catalog.xpso for acfa_shader_compiler"
    VERBATIM
  )
endif ()
