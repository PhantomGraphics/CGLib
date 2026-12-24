#include "ImageFileReader.h"
#include "ImageCodec.h"

#include <fstream>
#include <limits>
#include <memory>
#include <vector>

#define STB_IMAGE_IMPLEMENTATION
#define STBI_WINDOWS_UTF8
#include "../../ThirdParty/stb/stb_image.h"

using namespace Phantom::Graphics;

namespace {
// Paths are UTF-8. A caller holding a path in the system code page (argv of a viewer on Windows) is
// still served: when the UTF-8 open fails, the file is opened again through the narrow stream API.
std::vector<stbi_uc> readNarrowPath(const std::string& path)
{
	std::ifstream file(path, std::ios::binary | std::ios::ate);
	if (!file) return {};
	const auto size = file.tellg();
	if (size <= 0 || size > std::numeric_limits<int>::max()) return {};
	std::vector<stbi_uc> bytes(static_cast<size_t>(size));
	file.seekg(0);
	if (!file.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(size))) return {};
	return bytes;
}
}

bool ImageFileReader::read(const std::string& filepath)
{
	unsigned char* pixels;

	const auto str = filepath.c_str();
	pixels = stbi_load(str, &width, &height, &bpp, 0);
	if (pixels == nullptr) {
		const auto bytes = readNarrowPath(filepath);
		if (!bytes.empty()) {
			pixels = stbi_load_from_memory(bytes.data(), static_cast<int>(bytes.size()), &width, &height, &bpp, 0);
		}
	}
	if (pixels == nullptr) {
		return false;
	}

	this->data.resize(width * height * bpp);
	for (int i = 0; i < this->data.size(); ++i) {
		this->data[i] = pixels[i];
	}

	stbi_image_free(pixels);
	return true;
}

Imageuc ImageFileReader::toImage() const
{
	int i = 0;
	Imageuc image(width, height);
	for (int y = 0; y < height; ++y) {
		for (int x = 0; x < width; ++x) {
			const auto r = data[i];
			const auto g = data[i + 1];
			const auto b = data[i + 2];
			if (bpp == 3) {
				image.setColor(x, y, ColorRGBAuc(r, g, b, 255));
			}
			else if (bpp == 4) {
				const auto a = data[i + 3];
				image.setColor(x, y, ColorRGBAuc(r, g, b, a));
			}
			i += bpp;
		}
	}
	return image;
}


bool HDRImageFileReader::read(const std::string& path)
{
	float* d = stbi_loadf(path.c_str(), &width, &height, &bpp, 0);
	if (d == nullptr) {
		const auto bytes = readNarrowPath(path);
		if (!bytes.empty()) {
			d = stbi_loadf_from_memory(bytes.data(), static_cast<int>(bytes.size()), &width, &height, &bpp, 0);
		}
	}
	if (d == nullptr) {
		return false;
	}
	const auto size = static_cast<size_t>(width) * height * bpp;
	this->data.resize(size);
	for (int i = 0; i < size; ++i) {
		this->data[i] = d[i];
	}
	stbi_image_free(d);
	return true;
}


namespace Phantom::Graphics {
namespace {
using Pixels = std::unique_ptr<stbi_uc, decltype(&stbi_image_free)>;

std::vector<uint8_t> readEncodedImage(const std::filesystem::path& path)
{
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) return {};
    const auto size = file.tellg();
    if (size <= 0 || size > std::numeric_limits<int>::max()) return {};
    std::vector<uint8_t> bytes(static_cast<size_t>(size));
    file.seekg(0);
    if (!file.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(size))) return {};
    return bytes;
}

Pixels decodePixels(std::span<const uint8_t> encoded, int& width, int& height)
{
    if (encoded.empty() || encoded.size() > std::numeric_limits<int>::max()) return {nullptr, stbi_image_free};
    return {stbi_load_from_memory(encoded.data(), static_cast<int>(encoded.size()), &width, &height, nullptr, STBI_rgb_alpha),
        stbi_image_free};
}
}

std::optional<RgbaImage> decodeRgba8(std::span<const uint8_t> encoded)
{
    int width = 0, height = 0;
    const auto pixels = decodePixels(encoded, width, height);
    if (!pixels) return std::nullopt;
    const size_t size = static_cast<size_t>(width) * height * 4;
    return RgbaImage{width, height, {pixels.get(), pixels.get() + size}};
}

std::optional<RgbaImage> readRgba8(const std::filesystem::path& path)
{
    return decodeRgba8(readEncodedImage(path));
}

std::optional<Rgba16Image> readRgba16(const std::filesystem::path& path)
{
    const auto encoded = readEncodedImage(path);
    if (encoded.empty()) return std::nullopt;
    int width = 0, height = 0;
    const std::unique_ptr<stbi_us, decltype(&stbi_image_free)> pixels{
        stbi_load_16_from_memory(encoded.data(), static_cast<int>(encoded.size()), &width, &height, nullptr, STBI_rgb_alpha), stbi_image_free};
    if (!pixels) return std::nullopt;
    const size_t size = static_cast<size_t>(width) * height * 4;
    return Rgba16Image{width, height, {pixels.get(), pixels.get() + size}};
}

bool canDecodeImage(const std::filesystem::path& path)
{
    int width = 0, height = 0;
    return static_cast<bool>(decodePixels(readEncodedImage(path), width, height));
}
}
