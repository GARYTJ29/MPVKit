# Frame generation bridge loaded by libmpv's vf_dlssfg (see ../README.md).
#
# Needs NVIDIA's public DLSS SDK headers + static library, which are not stored
# in this repository. Fetch them with ../fetch-dlss-sdk.sh (into ../deps/dlss-sdk)
# or point DLSS_SDK_ROOT at an existing checkout.
#
#   cmake -S Windows/FrameGen/bridge -B build-fg -G "Visual Studio 17 2022" -A x64
#   cmake --build build-fg --config Release
cmake_minimum_required(VERSION 3.18)
project(nuvio_fg CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

set(DLSS_SDK_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../deps/dlss-sdk" CACHE PATH "NVIDIA DLSS SDK root (v310.9.16)")
set(SFG_OUTPUT_NAME "nuvio_fg" CACHE STRING "File name of the bridge DLL, without .dll")
set(SFG_NGX_PROJECT_ID "b7e1c5a2-4d93-4f60-8a1e-3c9d27f4e815" CACHE STRING "GUID this app reports to NGX")

if(NOT EXISTS "${DLSS_SDK_ROOT}/include/nvsdk_ngx_helpers_dlssg_d3d.h")
    message(FATAL_ERROR "DLSS SDK not found at ${DLSS_SDK_ROOT}. Run Windows/FrameGen/fetch-dlss-sdk.sh.")
endif()

# The compute shaders are compiled to DXIL and linked into the DLL.
file(GLOB SFG_DXC_DIRS "C:/Program Files (x86)/Windows Kits/10/bin/10.*/x64")
list(SORT SFG_DXC_DIRS COMPARE NATURAL ORDER DESCENDING)
find_program(SFG_DXC dxc HINTS ${SFG_DXC_DIRS} DOC "DirectX shader compiler (part of the Windows SDK)")
if(NOT SFG_DXC)
    message(FATAL_ERROR "dxc.exe not found. Install a Windows 10/11 SDK or set SFG_DXC.")
endif()
set(SFG_SHADERS
    BorderGuardEdgeVel BorderGuardFastFlow BorderGuardFastLuma BorderGuardResolve BorderGuardSplat
    FgAntiFlickerConserve FgAntiFlickerReduceReal FgAntiFlickerUsmReduce
    FlowAdapt FlowFill FlowInput FlowRefine SceneCut)
set(SFG_SHADER_DIR "${CMAKE_CURRENT_BINARY_DIR}/shaders")
file(MAKE_DIRECTORY "${SFG_SHADER_DIR}")
set(SFG_SHADER_HEADERS)
set(SFG_SHADER_INCLUDES "")
set(SFG_SHADER_TABLE "")
foreach(name IN LISTS SFG_SHADERS)
    set(source "${CMAKE_CURRENT_SOURCE_DIR}/shaders/${name}.hlsl")
    set(header "${SFG_SHADER_DIR}/${name}.h")
    add_custom_command(OUTPUT "${header}"
        COMMAND "${SFG_DXC}" -nologo -T cs_6_2 -HV 2021 -E main -O3 -Vn k${name} -Fh "${header}" "${source}"
        DEPENDS "${source}" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/HdrColor.hlsli"
        COMMENT "Compiling ${name}.hlsl" VERBATIM)
    list(APPEND SFG_SHADER_HEADERS "${header}")
    string(APPEND SFG_SHADER_INCLUDES "#include \"${name}.h\"\n")
    string(APPEND SFG_SHADER_TABLE "    {\"${name}.dxil\", k${name}, sizeof(k${name})},\n")
endforeach()
file(CONFIGURE OUTPUT "${SFG_SHADER_DIR}/embedded_shaders.inc" @ONLY CONTENT
"@SFG_SHADER_INCLUDES@
static const struct { std::string_view name; const uint8_t* data; size_t size; } kShaders[] = {
@SFG_SHADER_TABLE@};
")

add_library(stremio_fg SHARED
    stremio_fg.h
    stremio_fg.cpp
    shaders/embedded.h
    shaders/embedded.cpp
    veyra/BorderGuard.cpp
    veyra/FgAntiFlicker.cpp
    veyra/NvOfSession.cpp
    veyra/dlssg.h
    veyra/dlssg.cpp
    veyra/flow.cpp
    veyra/scenecut.cpp
    veyra/vfg.cpp
    ${SFG_SHADER_HEADERS}
)
set_target_properties(stremio_fg PROPERTIES OUTPUT_NAME "${SFG_OUTPUT_NAME}")
target_include_directories(stremio_fg PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}" "${DLSS_SDK_ROOT}/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/third_party" "${CMAKE_CURRENT_SOURCE_DIR}/third_party/nvofapi" "${SFG_SHADER_DIR}")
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

add_executable(fg_quality tests/fg_quality.cpp)
target_include_directories(fg_quality PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
target_compile_definitions(fg_quality PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE)
target_link_libraries(fg_quality PRIVATE stremio_fg d3d11 dxgi)
