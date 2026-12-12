#pragma once
#include <cstdint>
#include <map>
#include <span>
#include <string_view>
#include <vector>
namespace Phantom::Text {
struct Glyph { uint32_t codepoint{}; int width{},height{},offsetX{},offsetY{}; float advance{}; std::vector<unsigned char> coverage; };
class FontFace {
public:
    bool load(std::span<const unsigned char> bytes);
    bool rasterize(uint32_t codepoint, float pixels, Glyph& result) const;
    bool isValid() const { return !data_.empty(); }
    float lineHeight(float pixels) const;
private:
    std::vector<unsigned char> data_;
    int offset_{};
};
struct PositionedGlyph { Glyph glyph; float x{},y{}; };
enum class Alignment { Left, Center, Right };
struct Layout { std::vector<PositionedGlyph> glyphs; float width{},height{}; uint32_t lines{}; };
class TextLayout {
public:
    static bool layout(const FontFace& font, std::string_view utf8, float pixels, Alignment alignment, Layout& result);
};
}
