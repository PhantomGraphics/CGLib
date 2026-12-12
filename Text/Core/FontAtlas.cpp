#include "FontAtlas.h"
#include <algorithm>
#include <cmath>
namespace Phantom::Text {
bool FontAtlas::create(const FontFace& font,float pixels,uint32_t size) {
    if(!font.isValid() || !std::isfinite(pixels) || pixels<=0 || pixels>4096 || size<8 || size>8192) return false;
    font_=font; pixels_=pixels; size_=size; glyphs_.clear(); pages_.clear(); x_=y_=1; rowHeight_=0; return true;
}
bool FontAtlas::prepareGlyphs(std::span<const uint32_t> cps) {
    if(!size_) return false;
    for(auto cp:cps) {
        if(glyphs_.contains(cp)) continue;
        Glyph g; if(!font_.rasterize(cp,pixels_,g)) return false;
        if(g.width+2>static_cast<int>(size_) || g.height+2>static_cast<int>(size_)) return false;
        if(pages_.empty()) pages_.push_back({size_,0,std::vector<unsigned char>(static_cast<size_t>(size_)*size_)});
        if(x_+g.width+1>size_) { x_=1; y_+=rowHeight_+1; rowHeight_=0; }
        if(y_+g.height+1>size_) {pages_.push_back({size_,0,std::vector<unsigned char>(static_cast<size_t>(size_)*size_)}); x_=y_=1; rowHeight_=0;}
        auto& p=pages_.back();
        for(int row=0;row<g.height;++row) std::copy_n(g.coverage.data()+row*g.width,g.width,p.coverage.data()+(y_+row)*size_+x_);
        glyphs_.emplace(cp,AtlasGlyph{static_cast<uint32_t>(pages_.size()-1),x_,y_,static_cast<uint32_t>(g.width),static_cast<uint32_t>(g.height),g.offsetX,g.offsetY,g.advance});
        x_+=g.width+1; rowHeight_=std::max(rowHeight_,static_cast<uint32_t>(g.height)); ++p.revision;
    }
    return true;
}
std::optional<AtlasGlyph> FontAtlas::find(uint32_t cp) const {
    auto it=glyphs_.find(cp); if(it==glyphs_.end()) return std::nullopt; return it->second;
}
}
