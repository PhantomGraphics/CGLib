#pragma once
#include <cstdint>
#include <vector>
namespace Phantom::VKG::detail {
struct ImageMipLevel { uint32_t width, height; std::vector<uint8_t> pixels; };
}
