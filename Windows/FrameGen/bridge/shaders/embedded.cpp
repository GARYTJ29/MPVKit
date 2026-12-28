#include "embedded.h"

#include <iterator>

// Written by dxc at build time, one array per shader.
#include "embedded_shaders.inc"

namespace sfg::shaders {

Blob find(std::string_view name)
{
    for (const auto& s : kShaders)
        if (s.name == name)
            return {s.data, s.size};
    return {};
}

}  // namespace sfg::shaders
