#pragma once
#include "Texture.h"

namespace Phantom::Texture {
// Null when the settings are valid. Fonts are not opened here; a missing font or glyph is an evaluation error.
const char* textProblem(const TextSettings&);
// Draws the coverage (0..1) of a text node's glyphs into every channel of `image`.
bool rasterText(const Node&, unsigned width, unsigned height, Image&, std::string& diagnostic, const std::atomic_bool* cancel);
}
