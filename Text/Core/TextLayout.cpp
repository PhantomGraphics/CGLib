#include "TextLayout.h"
#define STBTT_STATIC
#define STB_TRUETYPE_IMPLEMENTATION
#include "../../ThirdParty/imgui/imstb_truetype.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
namespace Phantom::Text {
bool FontFace::load(std::span<const unsigned char> bytes) {
    if(bytes.size()<12) return false;
    // stb_truetype accepts trusted font data only.
    std::vector<unsigned char> candidate(bytes.begin(),bytes.end());
    int offset=stbtt_GetFontOffsetForIndex(candidate.data(),0);
    stbtt_fontinfo info{};
    if(offset<0 || static_cast<size_t>(offset)>=candidate.size() || !stbtt_InitFont(&info,candidate.data(),offset)) {
        std::fprintf(stderr,"Text: invalid font\n"); return false;
    }
    data_=std::move(candidate); offset_=offset; return true;
}
bool FontFace::rasterize(uint32_t cp,float pixels,Glyph& result) const {
    if(!isValid() || !std::isfinite(pixels) || pixels<=0 || pixels>4096) return false;
    stbtt_fontinfo info{}; if(!stbtt_InitFont(&info,data_.data(),offset_)) return false;
    int index=stbtt_FindGlyphIndex(&info,static_cast<int>(cp));
    if(!index) index=stbtt_FindGlyphIndex(&info,0xfffd);
    float scale=stbtt_ScaleForPixelHeight(&info,pixels);
    Glyph g{}; g.codepoint=cp;
    int advance,bearing; stbtt_GetGlyphHMetrics(&info,index,&advance,&bearing); g.advance=advance*scale;
    int x1,y1; stbtt_GetGlyphBitmapBox(&info,index,scale,scale,&g.offsetX,&g.offsetY,&x1,&y1);
    g.width=x1-g.offsetX; g.height=y1-g.offsetY;
    g.coverage.resize(static_cast<size_t>(g.width)*g.height);
    if(!g.coverage.empty()) stbtt_MakeGlyphBitmap(&info,g.coverage.data(),g.width,g.height,g.width,scale,scale,index);
    result=std::move(g); return true;
}
float FontFace::lineHeight(float pixels) const {
    if(!isValid() || !std::isfinite(pixels) || pixels<=0) return 0;
    stbtt_fontinfo info{}; if(!stbtt_InitFont(&info,data_.data(),offset_)) return 0;
    int a,d,g; stbtt_GetFontVMetrics(&info,&a,&d,&g); return (a-d+g)*stbtt_ScaleForPixelHeight(&info,pixels);
}
float FontFace::ascent(float pixels) const {
    if(!isValid() || !std::isfinite(pixels) || pixels<=0) return 0;
    stbtt_fontinfo info{}; if(!stbtt_InitFont(&info,data_.data(),offset_)) return 0;
    int a,d,g; stbtt_GetFontVMetrics(&info,&a,&d,&g); return a*stbtt_ScaleForPixelHeight(&info,pixels);
}
float FontFace::advance(uint32_t cp,float pixels) const {
    if(!isValid() || !std::isfinite(pixels) || pixels<=0) return 0;
    stbtt_fontinfo info{}; if(!stbtt_InitFont(&info,data_.data(),offset_)) return 0;
    int index=stbtt_FindGlyphIndex(&info,static_cast<int>(cp));
    if(!index) index=stbtt_FindGlyphIndex(&info,0xfffd);
    int width,bearing; stbtt_GetGlyphHMetrics(&info,index,&width,&bearing); return width*stbtt_ScaleForPixelHeight(&info,pixels);
}
static uint32_t next(std::string_view s,size_t& i) {
    unsigned char c=s[i++]; if(c<128) return c;
    int n=c>=0xc2 && c<=0xdf?1:c>=0xe0 && c<=0xef?2:c>=0xf0 && c<=0xf4?3:0;
    if(!n) return 0xfffd;
    uint32_t cp=c&((1u<<(6-n))-1);
    size_t start=i;
    for(int k=0;k<n;++k) { if(i>=s.size() || (static_cast<unsigned char>(s[i])&0xc0)!=0x80) return 0xfffd; cp=(cp<<6)|(static_cast<unsigned char>(s[i++])&63); }
    if(cp<(n==1?128u:n==2?2048u:65536u) || cp>0x10ffff || (cp>=0xd800 && cp<=0xdfff)) { i=start; return 0xfffd; }
    return cp;
}
bool TextLayout::layout(const FontFace& font,std::string_view s,float pixels,Alignment align,Layout& result) {
    float step=font.lineHeight(pixels); if(step<=0 || pixels>4096) return false;
    Layout out{}; if(s.empty()) {result=std::move(out); return true;}
    float x=0,y=0; size_t first=0; out.lines=1;
    auto finish=[&] { float shift=align==Alignment::Center?-x/2:align==Alignment::Right?-x:0; for(size_t j=first;j<out.glyphs.size();++j) out.glyphs[j].x+=shift; out.width=std::max(out.width,x); first=out.glyphs.size(); x=0; };
    for(size_t i=0;i<s.size();) {
        uint32_t cp=next(s,i);
        if(cp=='\r' || cp=='\n') {if(cp=='\r' && i<s.size() && s[i]=='\n') ++i; finish(); y+=step; ++out.lines; continue;}
        Glyph g; if(!font.rasterize(cp,pixels,g)) return false;
        float advance=g.advance; out.glyphs.push_back({std::move(g),x,y}); x+=advance;
    }
    finish(); out.height=out.lines*step; out.ascent=font.ascent(pixels); result=std::move(out); return true;
}
bool TextLayout::measure(const FontFace& font,std::string_view s,float pixels,Metrics& result) {
    float step=font.lineHeight(pixels); if(step<=0 || pixels>4096) return false;
    Metrics out{}; out.lineHeight=step; out.ascent=font.ascent(pixels);
    if(!s.empty()) {
        float x=0; out.lines=1;
        for(size_t i=0;i<s.size();) {
            uint32_t cp=next(s,i);
            if(cp=='\r' || cp=='\n') {if(cp=='\r' && i<s.size() && s[i]=='\n') ++i; x=0; ++out.lines; continue;}
            x+=font.advance(cp,pixels); out.width=std::max(out.width,x);
        }
        out.height=out.lines*step;
    }
    result=out; return true;
}
}
