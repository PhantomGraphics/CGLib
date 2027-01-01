#include "TextRaster.h"
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <iterator>
// A private copy of the functions, so that they never clash with the ones inside Dear ImGui.
// stb_truetype does not check offsets inside a font: only installed fonts are opened (see textProblem).
#define STBTT_STATIC
#define STB_TRUETYPE_IMPLEMENTATION
#ifdef _MSC_VER
#pragma warning(push, 0)
#endif
#include "../ThirdParty/imgui/imstb_truetype.h"
#ifdef _MSC_VER
#pragma warning(pop)
#endif

namespace Phantom::Texture {
namespace {
// Splits UTF-8 into lines of code points. False for malformed input and control characters other than '\n'.
bool decode(const std::string& text, std::vector<std::vector<int>>& lines) {
    lines.assign(1, {});
    for (size_t i=0;i<text.size();) {
        const unsigned char lead=static_cast<unsigned char>(text[i]);
        const int length=lead<0x80 ? 1 : (lead>>5)==6 ? 2 : (lead>>4)==14 ? 3 : (lead>>3)==30 ? 4 : 0;
        if (!length || i+length>text.size()) return false;
        int code=length==1 ? lead : lead & (0x7f>>length);
        for (int k=1;k<length;++k) {
            const unsigned char next=static_cast<unsigned char>(text[i+k]);
            if ((next&0xc0)!=0x80) return false;
            code=(code<<6)|(next&0x3f);
        }
        const int minimum[]{0,0,0x80,0x800,0x10000};
        if (code<minimum[length] || code>0x10ffff || (code>=0xd800 && code<=0xdfff)) return false;
        i+=length;
        if (code=='\n') lines.emplace_back();
        else if (code<0x20 || code==0x7f) return false;
        else lines.back().push_back(code);
    }
    return true;
}
std::vector<std::filesystem::path> fontDirectories() {
    std::vector<std::filesystem::path> result;
#ifdef _WIN32
    if (const wchar_t* windows=_wgetenv(L"WINDIR")) result.emplace_back(std::filesystem::path(windows)/"Fonts");
    if (const wchar_t* local=_wgetenv(L"LOCALAPPDATA")) result.emplace_back(std::filesystem::path(local)/"Microsoft/Windows/Fonts");
#else
    result={"/usr/share/fonts","/usr/local/share/fonts"};
    if (const char* home=std::getenv("HOME")) {
        result.emplace_back(std::filesystem::path(home)/".local/share/fonts");
        result.emplace_back(std::filesystem::path(home)/".fonts");
    }
#endif
    return result;
}
std::filesystem::path findFont(const std::string& name) {
    const std::filesystem::path file{std::u8string(name.begin(),name.end())};
    std::error_code ec;
    for (const auto& directory : fontDirectories()) {
        if (std::filesystem::is_regular_file(directory/file,ec)) return directory/file;
        // Linux keeps fonts in folders below the font directory.
        for (std::filesystem::recursive_directory_iterator it(directory,ec), end; !ec && it!=end; it.increment(ec))
            if (it->path().filename()==file && it->is_regular_file(ec)) return it->path();
    }
    return {};
}
}

const char* textProblem(const TextSettings& s) {
    std::vector<std::vector<int>> lines;
    if (s.text.size()>2048 || !decode(s.text,lines)) return "Text must be at most 2048 bytes of UTF-8 without control characters";
    if (!s.font.empty()) {
        const auto ends=[&](const char* suffix) {
            if (s.font.size()<4) return false;
            for (size_t i=0;i<4;++i) {
                char c=s.font[s.font.size()-4+i];
                if (c>='A' && c<='Z') c=static_cast<char>(c-'A'+'a');
                if (c!=suffix[i]) return false;
            }
            return true;
        };
        if (s.font.size()>128 || s.font.find_first_of("/\\:")!=std::string::npos || !(ends(".ttf") || ends(".ttc") || ends(".otf")))
            return "Font must be the file name of an installed font (.ttf, .ttc or .otf), without folders";
    }
    if (!(s.size>=0.005f && s.size<=1)) return "Text size must be 0.005..1 of the image height";
    for (float v : s.center) if (!(v>=-1 && v<=2)) return "Text center must be in [-1,2]";
    if (s.align>2) return "Invalid text alignment";
    if (!(s.lineSpacing>=0.5f && s.lineSpacing<=4)) return "Line spacing must be 0.5..4";
    return nullptr;
}

bool rasterText(const Node& node, unsigned width, unsigned height, Image& image, std::string& d, const std::atomic_bool* cancel) {
    const auto& s=node.text;
    image.width=width; image.height=height;
    image.pixels.assign(size_t(width)*height, Color{0,0,0,0});
    std::vector<std::vector<int>> lines;
    if (!decode(s.text,lines)) { d="Invalid text"; return false; }
    // The default fonts cover Japanese where one is installed.
    const std::vector<std::string> names=!s.font.empty() ? std::vector<std::string>{s.font} : std::vector<std::string>{
        "meiryo.ttc","YuGothM.ttc","msgothic.ttc","arial.ttf","NotoSansCJK-Regular.ttc","DejaVuSans.ttf"};
    std::filesystem::path file;
    for (const auto& name : names) if (file=findFont(name); !file.empty()) break;
    if (file.empty()) { d=s.font.empty() ? "No default font is installed; set the font of the text node" : "Font is not installed: "+s.font; return false; }
    std::ifstream stream(file,std::ios::binary);
    const std::vector<unsigned char> data{std::istreambuf_iterator<char>(stream),std::istreambuf_iterator<char>()};
    stbtt_fontinfo font;
    const int offset=data.size()>64 ? stbtt_GetFontOffsetForIndex(data.data(),0) : -1;
    if (offset<0 || !stbtt_InitFont(&font,data.data(),offset)) { d="Cannot read font: "+(s.font.empty() ? names.front() : s.font); return false; }

    const float pixels=s.size*height, scale=stbtt_ScaleForPixelHeight(&font,pixels);
    int ascent=0, descent=0, gap=0;
    stbtt_GetFontVMetrics(&font,&ascent,&descent,&gap);
    const float advanceY=pixels*s.lineSpacing;
    const float top=s.center[1]*height-(pixels+advanceY*float(lines.size()-1))*0.5f;
    std::vector<unsigned char> bitmap;
    for (size_t line=0;line<lines.size();++line) {
        std::vector<int> glyphs;
        for (int code : lines[line]) {
            const int glyph=stbtt_FindGlyphIndex(&font,code);
            if (!glyph) {
                static const char* digits="0123456789ABCDEF";
                std::string hex;
                for (int value=code;value || hex.size()<4;value>>=4) hex.insert(hex.begin(),digits[value&15]);
                d="The font has no glyph for U+"+hex; return false;
            }
            glyphs.push_back(glyph);
        }
        // Pen positions from the start of the line.
        std::vector<float> pens;
        float pen=0;
        for (size_t i=0;i<glyphs.size();++i) {
            if (i) pen+=scale*stbtt_GetGlyphKernAdvance(&font,glyphs[i-1],glyphs[i]);
            pens.push_back(pen);
            int advance=0, bearing=0;
            stbtt_GetGlyphHMetrics(&font,glyphs[i],&advance,&bearing);
            pen+=scale*advance;
        }
        const float start=s.center[0]*width-pen*0.5f*float(s.align);
        const float baseline=top+advanceY*float(line)+scale*ascent;
        const int row=int(std::floor(baseline));
        for (size_t i=0;i<glyphs.size();++i) {
            if (cancel && cancel->load()) { d="Evaluation cancelled"; return false; }
            const float x=start+pens[i];
            const int column=int(std::floor(x));
            const float shiftX=x-float(column), shiftY=baseline-float(row);
            int left=0, upper=0, right=0, lower=0;
            stbtt_GetGlyphBitmapBoxSubpixel(&font,glyphs[i],scale,scale,shiftX,shiftY,&left,&upper,&right,&lower);
            const int w=right-left, h=lower-upper;
            if (w<=0 || h<=0 || w>16384 || h>16384 || column+right<=0 || column+left>=int(width) || row+lower<=0 || row+upper>=int(height)) continue;
            bitmap.assign(size_t(w)*h,0);
            stbtt_MakeGlyphBitmapSubpixel(&font,bitmap.data(),w,h,w,scale,scale,shiftX,shiftY,glyphs[i]);
            for (int y=std::max(0,-(row+upper));y<std::min(h,int(height)-(row+upper));++y)
                for (int u=std::max(0,-(column+left));u<std::min(w,int(width)-(column+left));++u) {
                    const float coverage=bitmap[size_t(y)*w+u]/255.0f;
                    auto& out=image.pixels[size_t(row+upper+y)*width+(column+left+u)];
                    const float value=std::max(out[0],coverage);
                    out={value,value,value,value};
                }
        }
    }
    return true;
}
}
