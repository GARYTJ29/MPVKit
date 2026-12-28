#pragma once
// The compute shaders in this folder, compiled into the DLL by CMakeLists.txt.
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace sfg::shaders {

struct Blob {
    const uint8_t* data = nullptr;
    size_t size = 0;
};

Blob find(std::string_view name);  // "FlowRefine.dxil"; empty if there is none

}  // namespace sfg::shaders
