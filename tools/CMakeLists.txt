# Developer and preparation tools. Executables stay at the build root, where
# scripts and the launcher's side-by-side lookup expect them.
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}")

foreach(xenon_tool recomp-driver ppc-disasm ir-dump module-inspector)
  add_executable(${xenon_tool} recomp_tools.cpp)
  target_compile_definitions(${xenon_tool} PRIVATE XENON_TOOL_NAME="${xenon_tool}")
  target_link_libraries(${xenon_tool} PRIVATE xenon_recomp)
  xenon_enable_warnings(${xenon_tool})
endforeach()

# hint-port: translates a module's hint set to another executable revision
# of the same title (see xenon/recomp/revision_mapping.hpp).
add_executable(hint-port hint_port.cpp)
target_link_libraries(hint-port PRIVATE xenon_recomp)
xenon_enable_warnings(hint-port)

# import-scanner additionally links xenon_core: for Project Gracemeria import
# auditing (see docs/xam/XAM_V1.md), it cross-references every import against a
# real, minimally-initialized XenonSession export_registry_ - the exact same
# production registry XamSession::register_exports() populates - so its
# "implemented/not implemented" verdicts reflect production resolution, not
# a second, hand-maintained list. Deliberately game-agnostic: it inspects
# whatever XEX is passed on the command line, never a hard-coded title.
add_executable(import-scanner recomp_tools.cpp)
target_compile_definitions(import-scanner PRIVATE XENON_TOOL_NAME="import-scanner" XENON_TOOL_HAS_CORE=1)
target_link_libraries(import-scanner PRIVATE xenon_recomp xenon_core)
xenon_enable_warnings(import-scanner)

# xenon-extract: extracts a game disc image (GDFX .iso or .dvd) to a host
# folder through Xenon's own filesystem layer (GdfxImageSource +
# materialize_content_source).
add_executable(xenon-extract xenon_extract/main.cpp)
target_link_libraries(xenon-extract PRIVATE xenon_filesystem)
xenon_enable_warnings(xenon-extract)

# xenon-prepare: the out-of-process automatic game preparation worker (see
# docs/development/GAME_PREPARATION.md). Reads default.xex directly out of a disc image/
# directory (xenon_filesystem, transitively linked via xenon_recomp ->
# xenon_xbox_kernel_io -> xenon_kernel -> xenon_filesystem), analyzes and
# generates native source (xenon_recomp), then drives a nested CMake build
# and promotes the result through the artifact cache. It finds the source tree
# and build tools when it runs (xenon/recomp/build_toolchain.hpp).
add_executable(xenon-prepare
  xenon_prepare/feedback.cpp
  xenon_prepare/main.cpp
  xenon_prepare/module_build.cpp
  xenon_prepare/options.cpp
  xenon_prepare/process.cpp
  xenon_prepare/support.cpp
  xenon_prepare/prepare_internal.hpp)
target_link_libraries(xenon-prepare PRIVATE xenon_recomp)
target_include_directories(xenon-prepare PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")

if(NOT WIN32)
  target_link_libraries(xenon-prepare PRIVATE ${CMAKE_DL_LIBS})
endif()
xenon_enable_warnings(xenon-prepare)

# shader-bench: times DXC on the shaders a Xenon shader cache holds, per
# compile setting (development: tuning compile options on real game shaders).
if(TARGET xenon_graphics_dxc)
  add_executable(shader-bench shader_bench.cpp)
  target_link_libraries(shader-bench PRIVATE xenon_graphics_dxc)
  xenon_enable_warnings(shader-bench)
endif()

# draw-bench: a deterministic, mission-shaped draw stream through a real
# native backend - host cost per draw, and a host profile with --profile
# (development: renderer performance without running a game).
if(TARGET xenon_graphics_dxc AND (TARGET xenon_graphics_d3d12 OR TARGET xenon_graphics_vulkan))
  add_executable(draw-bench draw_bench.cpp)
  target_link_libraries(draw-bench PRIVATE xenon_graphics xenon_logging)
  if(WIN32 AND TARGET xenon_graphics_d3d12)
    target_link_libraries(draw-bench PRIVATE xenon_graphics_d3d12)
    target_compile_definitions(draw-bench PRIVATE XENON_DRAW_BENCH_D3D12=1)
  endif()
  if(TARGET xenon_graphics_vulkan)
    target_link_libraries(draw-bench PRIVATE xenon_graphics_vulkan)
    target_compile_definitions(draw-bench PRIVATE XENON_DRAW_BENCH_VULKAN=1)
  endif()
  xenon_stage_runtime_dependencies(draw-bench)
  xenon_enable_warnings(draw-bench)
endif()

# gpu-replay: replays a portable GPU capture (XENON_GPU_CAPTURE=1 records one
# from a running title) through a real native backend and times it - a
# deterministic renderer benchmark of a real workload; --verify checks the
# replay produces the same bytes every time.
if(TARGET xenon_graphics_dxc AND (TARGET xenon_graphics_d3d12 OR TARGET xenon_graphics_vulkan))
  add_executable(gpu-replay gpu_replay.cpp)
  target_link_libraries(gpu-replay PRIVATE xenon_graphics xenon_logging)
  if(WIN32 AND TARGET xenon_graphics_d3d12)
    target_link_libraries(gpu-replay PRIVATE xenon_graphics_d3d12)
    target_compile_definitions(gpu-replay PRIVATE XENON_GPU_REPLAY_D3D12=1)
  endif()
  if(TARGET xenon_graphics_vulkan)
    target_link_libraries(gpu-replay PRIVATE xenon_graphics_vulkan)
    target_compile_definitions(gpu-replay PRIVATE XENON_GPU_REPLAY_VULKAN=1)
  endif()
  xenon_stage_runtime_dependencies(gpu-replay)
  xenon_enable_warnings(gpu-replay)
endif()

# Packaged games. miniz comes with the launcher, which a generated game
# project's copy of this tree does not have.
if(PROJECT_IS_TOP_LEVEL AND EXISTS "${XENON_SOURCE_DIR}/launcher-next/native/third_party/miniz/miniz.h")
  add_subdirectory(xenon_package)
endif()
