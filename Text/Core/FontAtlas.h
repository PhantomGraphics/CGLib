#pragma once
#include "TextLayout.h"
#include <optional>
namespace Phantom::Text {
struct AtlasGlyph { uint32_t page{},x{},y{},width{},height{}; int offsetX{},offsetY{}; float advance{}; };
struct AtlasPage { uint32_t size{}; uint64_t revision{}; std::vector<unsigned char> coverage; };
// One atlas belongs to one immutable font face and one pixel size. Entries never move.
class FontAtlas {
public:
    bool create(const FontFace& font, float pixels, uint32_t pageSize=1024);
    bool prepareGlyphs(std::span<const uint32_t> codepoints);
    std::optional<AtlasGlyph> find(uint32_t codepoint) const;
    const std::vector<AtlasPage>& pages() const { return pages_; }
private:
    FontFace font_;
    float pixels_{};
    uint32_t size_{},x_{1},y_{1},rowHeight_{};
    std::map<uint32_t,AtlasGlyph> glyphs_;
    std::vector<AtlasPage> pages_;
};
}
