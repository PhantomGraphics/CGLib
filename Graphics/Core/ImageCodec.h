#pragma once

#include <cstdint>
#include <filesystem>
#include <iosfwd>
#include <optional>
#include <span>
#include <vector>

namespace Phantom::Graphics {

struct Rgba16Image {
    int width, height;
    std::vector<uint16_t> pixels;
};

struct RgbaImage {
    int width, height;
    std::vector<uint8_t> pixels;
};

// Decoders preserve the encoded row order and return packed, straight-alpha RGBA8.
std::optional<RgbaImage> decodeRgba8(std::span<const uint8_t> encoded);
std::optional<RgbaImage> readRgba8(const std::filesystem::path& path);
// Keeps the 16 bits of a 16-bit source; an 8-bit source is widened.
std::optional<Rgba16Image> readRgba16(const std::filesystem::path& path);
bool canDecodeImage(const std::filesystem::path& path);

// Accepts packed RGBA8 pixels. The caller supplies the desired RGB encoding.
bool writePngRgba8(std::ostream& output, std::span<const uint8_t> pixels, int width, int height);
// Accepts packed, nonnegative linear RGB pixels in the Radiance RGBE range.
bool writeHdrRgb32f(std::ostream& output, std::span<const float> pixels, int width, int height);

}
