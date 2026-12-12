#include "Core/FontAtlas.h"
#include <gtest/gtest.h>
using namespace Phantom::Text;
TEST(FontFace, RejectEmpty) { FontFace f; EXPECT_FALSE(f.load({})); EXPECT_FALSE(f.isValid()); }
TEST(FontFace, InvalidSize) { FontFace f; Glyph g; EXPECT_FALSE(f.rasterize(65,0,g)); EXPECT_EQ(f.lineHeight(20),0); }
TEST(TextLayout, FailurePreservesOutput) { FontFace f; Layout l; l.width=123; EXPECT_FALSE(TextLayout::layout(f,"abc",20,Alignment::Left,l)); EXPECT_EQ(l.width,123); }
TEST(FontAtlas, RequiresInitialization) { FontAtlas a; uint32_t cp=65; EXPECT_FALSE(a.prepareGlyphs({&cp,1})); EXPECT_FALSE(a.find(cp)); EXPECT_TRUE(a.pages().empty()); }
TEST(FontAtlas, RejectInvalidFont) { FontAtlas a; FontFace f; EXPECT_FALSE(a.create(f,20)); }

#include <fstream>
#include <iterator>
static FontFace fixture() {
    std::ifstream file(TEXT_FIXTURE,std::ios::binary);
    std::vector<unsigned char> bytes{std::istreambuf_iterator<char>(file),{}};
    FontFace f; EXPECT_TRUE(f.load(bytes)); return f;
}
TEST(TextLayout, JapaneseAndAlignment) {
    auto f=fixture(); Layout a,b;
    ASSERT_TRUE(TextLayout::layout(f,"A\xe6\x97\xa5\xe6\x9c\xac\xe8\xaa\x9e",20,Alignment::Left,a));
    ASSERT_EQ(a.glyphs.size(),4); EXPECT_GT(a.width,0);
    ASSERT_TRUE(TextLayout::layout(f,"A\xe6\x97\xa5\xe6\x9c\xac\xe8\xaa\x9e",20,Alignment::Center,b));
    EXPECT_FLOAT_EQ(a.width,b.width); EXPECT_FLOAT_EQ(b.glyphs[0].x,-a.width/2);
}
TEST(TextLayout, NewlineAndReplacement) {
    auto f=fixture(); Layout l;
    ASSERT_TRUE(TextLayout::layout(f,"A\r\nB\n\xff",20,Alignment::Left,l));
    EXPECT_EQ(l.lines,3); ASSERT_EQ(l.glyphs.size(),3); EXPECT_EQ(l.glyphs.back().glyph.codepoint,0xfffd);
    EXPECT_GT(l.glyphs[1].y,l.glyphs[0].y);
}
TEST(FontAtlas, AppendPreservesCoordinatesAndPixels) {
    auto f=fixture(); FontAtlas a; ASSERT_TRUE(a.create(f,20,32));
    uint32_t first=65; ASSERT_TRUE(a.prepareGlyphs({&first,1})); auto original=a.find(first); ASSERT_TRUE(original);
    auto pixels=a.pages()[0].coverage;
    uint32_t rest[]={66,0x65e5,0x672c,0x8a9e}; ASSERT_TRUE(a.prepareGlyphs(rest));
    EXPECT_GT(a.pages().size(),1); auto after=a.find(first); ASSERT_TRUE(after);
    EXPECT_EQ(after->page,original->page); EXPECT_EQ(after->x,original->x); EXPECT_EQ(after->y,original->y);
    for(uint32_t y=0;y<original->height;++y) for(uint32_t x=0;x<original->width;++x)
        EXPECT_EQ(a.pages()[0].coverage[(original->y+y)*32+original->x+x],pixels[(original->y+y)*32+original->x+x]);
    auto revision=a.pages()[0].revision; ASSERT_TRUE(a.prepareGlyphs({&first,1})); EXPECT_EQ(a.pages()[0].revision,revision);
}
TEST(TextLayout, MeasureMatchesLayout) {
    auto f=fixture(); Layout l; Metrics m;
    const char* text="A\xe6\x97\xa5\r\nBBB\n";
    ASSERT_TRUE(TextLayout::layout(f,text,20,Alignment::Left,l));
    ASSERT_TRUE(TextLayout::measure(f,text,20,m));
    EXPECT_FLOAT_EQ(m.width,l.width); EXPECT_FLOAT_EQ(m.height,l.height); EXPECT_EQ(m.lines,l.lines);
    EXPECT_FLOAT_EQ(m.ascent,l.ascent); EXPECT_GT(m.ascent,0); EXPECT_LT(m.ascent,m.lineHeight+1e-3f);
    ASSERT_TRUE(TextLayout::measure(f,"",20,m)); EXPECT_EQ(m.width,0); EXPECT_EQ(m.height,0);
}
