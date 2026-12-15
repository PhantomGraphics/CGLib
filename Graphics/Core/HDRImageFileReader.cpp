#include "ImageFileReader.h"

using namespace Phantom::Graphics;

Imagef HDRImageFileReader::toImage() const
{
	int i = 0;
	Imagef image(width, height);
	for (int y = 0; y < height; ++y) {
		for (int x = 0; x < width; ++x) {
			const auto r = data[i];
			const auto g = data[i + 1];
			const auto b = data[i + 2];
			if (bpp == 3) {
				image.setColor(x, y, ColorRGBAf(r, g, b, 1));
			}
			else if (bpp == 4) {
				const auto a = data[i + 3];
				image.setColor(x, y, ColorRGBAf(r, g, b, a));
			}
			i += bpp;
		}
	}
	return image;

}
