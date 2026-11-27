# Frame generation bridge loaded by libmpv's vf_dlssfg (see ../README.md).
#
# Needs NVIDIA's public DLSS SDK headers + static library, which are not stored
# in this repository. Fetch them with ../fetch-dlss-sdk.sh (into ../deps/dlss-sdk)
# or point DLSS_SDK_ROOT at an existing checkout.
#
#   cmake -S Windows/FrameGen/bridge -B build-fg -G "Visual Studio 17 2022" -A x64
#   cmake --build build-fg --config Release
cmake_minimum_required(VERSION 3.16)
project(nuvio_fg CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

set(DLSS_SDK_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../deps/dlss-sdk" CACHE PATH "NVIDIA DLSS SDK root (v310.9.16)")
set(SFG_OUTPUT_NAME "nuvio_fg" CACHE STRING "File name of the bridge DLL, without .dll")
set(SFG_NGX_PROJECT_ID "b7e1c5a2-4d93-4f60-8a1e-3c9d27f4e815" CACHE STRING "GUID this app reports to NGX")

if(NOT EXISTS "${DLSS_SDK_ROOT}/include/nvsdk_ngx_helpers_dlssg_d3d.h")
    message(FATAL_ERROR "DLSS SDK not found at ${DLSS_SDK_ROOT}. Run Windows/FrameGen/fetch-dlss-sdk.sh.")
endif()

add_library(stremio_fg SHARED
    stremio_fg.h
    stremio_fg.cpp
    veyra/dlssg.h
    veyra/dlssg.cpp
)
set_target_properties(stremio_fg PROPERTIES OUTPUT_NAME "${SFG_OUTPUT_NAME}")
target_include_directories(stremio_fg PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}" "${DLSS_SDK_ROOT}/include")
target_compile_definitions(stremio_fg PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE
    SFG_NGX_PROJECT_ID="${SFG_NGX_PROJECT_ID}")
target_compile_options(stremio_fg PRIVATE /W3 /EHa /utf-8)
# nvsdk_ngx_s = NGX static loader built for the static CRT (/MT), matching this project.
target_link_libraries(stremio_fg PRIVATE
    "${DLSS_SDK_ROOT}/lib/Windows_x86_64/x64/$<IF:$<CONFIG:Debug>,nvsdk_ngx_s_dbg.lib,nvsdk_ngx_s.lib>"
    d3d11 d3d12 dxgi d3dcompiler advapi32)

add_executable(stremio_fg_smoke tests/fg_smoke.cpp)
target_include_directories(stremio_fg_smoke PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
target_compile_definitions(stremio_fg_smoke PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE)
target_link_libraries(stremio_fg_smoke PRIVATE stremio_fg d3d11 dxgi)
