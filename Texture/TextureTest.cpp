#include "Texture.h"
#include <gtest/gtest.h>
#include <fstream>
#include <limits>
#include <algorithm>
#include <iterator>
#include <chrono>
#include <thread>
#include "../Math/Noise/PerlinNoise.h"
#include "../Graphics/Core/ImageCodec.h"
#include "../Graphics/Core/ImageFileReader.h"
using namespace Phantom::Texture;
TEST(TextureOutput, ScalarTerminalsRequireVersionFourAndUseLinearRed) {
    for (auto type : {NodeType::HeightOutput, NodeType::OcclusionOutput, NodeType::RoughnessOutput, NodeType::MetallicOutput}) {
        auto r=example(); r.nodes[0].type=NodeType::Solid;
        r.nodes[0].first={0.25f,0.75f,0.9f,0.1f}; r.nodes.back().type=type;
        std::string d,json; Image image;
        for (unsigned version=1;version<=3;++version) { r.formatVersion=r.evaluatorVersion=version; EXPECT_FALSE(validate(r,d)); }
        r.formatVersion=r.evaluatorVersion=4;
        ASSERT_TRUE(evaluate(r,image,d))<<d; EXPECT_EQ(image.pixels[0],(Color{0.25f,0.25f,0.25f,1}));
        ASSERT_TRUE(serialize(r,json,d)); Recipe loaded; ASSERT_TRUE(deserialize(json,loaded,d));
        EXPECT_EQ(loaded.formatVersion,4u); EXPECT_EQ(loaded.evaluatorVersion,4u);
        Image replay; ASSERT_TRUE(evaluate(loaded,replay,d)); EXPECT_EQ(image.pixels,replay.pixels);
        PreviewEvaluator cache; ByteImage cached,full;
        ASSERT_TRUE(cache.evaluate(r,cached,d)); ASSERT_TRUE(evaluateSrgb8(r,full,d,true)); EXPECT_EQ(cached.pixels,full.pixels);
        r.nodes[0].first[0]=0.5f;
        ASSERT_TRUE(cache.evaluate(r,cached,d)); ASSERT_TRUE(evaluateSrgb8(r,full,d,true)); EXPECT_EQ(cached.pixels,full.pixels);
        // A terminal cannot become another node's color source.
        r.connections.push_back({r.output,r.nodes[0].id,0}); EXPECT_FALSE(validate(r,d));
    }
}
TEST(TextureOutput, VersionFourPreservesLegacyColorAndRejectsMismatchedEvaluator) {
    auto r=example(); std::string d; Image oldImage,current;
    ASSERT_TRUE(evaluate(r,oldImage,d)); r.formatVersion=r.evaluatorVersion=4;
    ASSERT_TRUE(evaluate(r,current,d)); EXPECT_EQ(oldImage.pixels,current.pixels);
    r.evaluatorVersion=3; EXPECT_FALSE(validate(r,d));
}
TEST(TextureProcedural, RoundTripPreviewAndCacheInvalidation) {
    std::string d, json, again;
    for (auto type : {NodeType::Perlin,NodeType::Mandelbrot,NodeType::Julia}) {
        auto r=example(); r.formatVersion=r.evaluatorVersion=3;
        auto& node=r.nodes[0]; node.type=type; node.first={0,0,0,1}; node.second={1,1,1,1};
        if (type==NodeType::Julia) node.escape.centerReal=0;
        ASSERT_TRUE(serialize(r,json,d))<<d;
        Recipe loaded; ASSERT_TRUE(deserialize(json,loaded,d))<<d;
        ASSERT_TRUE(serialize(loaded,again,d)); EXPECT_EQ(json,again);
        Image image, replay; ASSERT_TRUE(evaluate(r,image,d))<<d; ASSERT_TRUE(evaluate(loaded,replay,d));
        EXPECT_EQ(image.pixels,replay.pixels);
        PreviewEvaluator evaluator; ByteImage cached, full;
        ASSERT_TRUE(evaluator.evaluate(r,cached,d)); ASSERT_TRUE(evaluateSrgb8(r,full,d,true)); EXPECT_EQ(cached.pixels,full.pixels);
        const auto path=std::filesystem::temp_directory_path()/"texture-procedural-parity.png";
        ASSERT_TRUE(writePng(path,image,d));
        auto decoded=Phantom::Graphics::readRgba8(path);
        ASSERT_TRUE(decoded); ASSERT_EQ(decoded->width,512); ASSERT_EQ(decoded->height,512);
        bool same=true;
        for(size_t i=0;i<image.pixels.size();++i) {
            for(size_t k=0;k<4;++k) {
                const size_t source=k==0 ? 2 : k==2 ? 0 : k;
                if(cached.pixels[i*4+k]!=decoded->pixels[i*4+source]) same=false;
            }
        }
        EXPECT_TRUE(same); std::filesystem::remove(path);
        auto compare=[&] {
            ASSERT_TRUE(evaluator.evaluate(r,cached,d))<<d;
            ASSERT_TRUE(evaluateSrgb8(r,full,d,true))<<d; EXPECT_EQ(cached.pixels,full.pixels);
        };
        if (type==NodeType::Perlin) {
            for (unsigned mode=0;mode<=4;++mode) { node.noise.mode=mode; compare(); }
            ++node.seed; compare(); node.noise.octaves=2; compare(); node.noise.lacunarity=3; compare();
            node.noise.gain=0.7f; compare(); node.noise.ridgeOffset=0.8f; compare(); node.noise.ridgeFeedback=1; compare();
        } else {
            node.escape.centerReal+=0.25; compare(); node.escape.centerImaginary+=0.25; compare();
            node.escape.width=2; compare(); node.escape.iterations=32; compare();
            node.escape.constantReal=-0.5; compare(); node.escape.constantImaginary=0.5; compare();
        }
        const auto previous=cached.pixels; std::atomic_bool cancel=true;
        EXPECT_FALSE(evaluator.evaluate(r,cached,d,&cancel)); EXPECT_EQ(previous,cached.pixels);
        r.evaluatorVersion=r.formatVersion=2; EXPECT_FALSE(validate(r,d));
    }
}
TEST(TextureProcedural, SamplingAndValidation) {
    auto r=example(); r.formatVersion=r.evaluatorVersion=3;
    auto& n=r.nodes[0]; n.type=NodeType::Perlin; n.first={0,0,0,1}; n.second={1,1,1,1};
    Image image; std::string d; ASSERT_TRUE(evaluate(r,image,d));
    const auto value=Phantom::Math::Noise::PerlinNoise(n.seed).sample2D(0.5f/512*n.scale,0.5f/512*n.scale);
    ASSERT_TRUE(value); EXPECT_FLOAT_EQ(image.pixels[0][0],0.5f*(*value)+0.5f);
    n.noise.octaves=0; EXPECT_FALSE(validate(r,d)); n.noise.octaves=5;
    n.noise.mode=5; EXPECT_FALSE(validate(r,d)); n.noise.mode=1;
    n.noise.lacunarity=1e20f; EXPECT_FALSE(validate(r,d));
    n.type=NodeType::Mandelbrot; n.escape.width=0; EXPECT_FALSE(validate(r,d));
    n.escape.width=3.5; n.escape.iterations=4097; EXPECT_FALSE(validate(r,d));
    n.escape.iterations=256; n.escape.centerReal=1e7; EXPECT_FALSE(validate(r,d));
}
TEST(TextureProcedural, LegacyPixelsAndSerializationRemainUnchanged) {
    std::string a,b,d;
    auto legacy=example(); legacy.nodes[0].type=NodeType::Noise;
    Image oldImage,newImage;
    ASSERT_TRUE(serialize(legacy,a,d)); EXPECT_EQ(a.find("\"escape\""),std::string::npos); EXPECT_EQ(a.find("\"noise\" :"),std::string::npos);
    ASSERT_TRUE(evaluate(legacy,oldImage,d));
    legacy.formatVersion=legacy.evaluatorVersion=3;
    ASSERT_TRUE(evaluate(legacy,newImage,d)); EXPECT_EQ(oldImage.pixels,newImage.pixels);
    legacy.formatVersion=legacy.evaluatorVersion=1;
    ASSERT_TRUE(serialize(legacy,b,d)); EXPECT_EQ(a,b);
}
TEST(TextureStripe, BandsFollowTheAngleAndRequireVersionFive) {
    auto r=example(); std::string d; Image image;
    auto& n=r.nodes[0]; n.type=NodeType::Stripe; n.first={0,0,0,1}; n.second={1,1,1,1}; n.scale=8; n.angle=0;
    EXPECT_FALSE(validate(r,d)); EXPECT_NE(d.find("version 5"),std::string::npos);
    r.formatVersion=r.evaluatorVersion=5; ASSERT_TRUE(evaluate(r,image,d))<<d;
    const unsigned size=r.resolution;
    EXPECT_EQ(image.pixels[0],n.first); EXPECT_EQ(image.pixels[size/8],n.second);   // bands vary along U
    EXPECT_EQ(image.pixels[100*size],n.first);                                          // and are constant along V
    n.angle=90; ASSERT_TRUE(evaluate(r,image,d))<<d;
    EXPECT_EQ(image.pixels[0],n.first); EXPECT_EQ(image.pixels[size/8*size],n.second);   // bands vary along V
    EXPECT_EQ(image.pixels[100],n.first);
    n.angle=30; std::string a,b; ASSERT_TRUE(serialize(r,a,d))<<d;
    Recipe loaded; ASSERT_TRUE(deserialize(a,loaded,d))<<d; ASSERT_TRUE(serialize(loaded,b,d)); EXPECT_EQ(a,b);
    EXPECT_EQ(std::find_if(loaded.nodes.begin(),loaded.nodes.end(),[](const Node& x){return x.type==NodeType::Stripe;})->angle,30.0f);
    n.angle=std::numeric_limits<float>::infinity(); EXPECT_FALSE(validate(r,d));
}
TEST(TextureRecipe, StableRoundTrip) {
    auto r=example(); std::string a,b,d; ASSERT_TRUE(serialize(r,a,d))<<d;
    Recipe loaded; ASSERT_TRUE(deserialize(a,loaded,d))<<d;
    std::reverse(loaded.nodes.begin(),loaded.nodes.end());
    ASSERT_TRUE(serialize(loaded,b,d)); EXPECT_EQ(a,b);
    Image first,second; ASSERT_TRUE(evaluate(r,first,d)); ASSERT_TRUE(evaluate(loaded,second,d)); EXPECT_EQ(first.pixels,second.pixels);
}
TEST(TextureRecipe, VersionAndFieldDiagnosticsNameTheProblem) {
    std::string json,d; Recipe loaded;
    auto r=example(); r.formatVersion=r.evaluatorVersion=6; r.height=r.resolution;
    ASSERT_TRUE(serialize(r,json,d))<<d;
    auto with=[&](const std::string& from,const std::string& to) {
        std::string text=json; const auto at=text.find(from);
        EXPECT_NE(at,std::string::npos)<<from;
        if (at!=std::string::npos) text.replace(at,from.size(),to);
        EXPECT_FALSE(deserialize(text,loaded,d));
        return d;
    };
    EXPECT_NE(with("\"width\"","\"resolution\"").find("width and height in place of resolution"),std::string::npos)<<d;
    EXPECT_NE(with("\"evaluator_version\": 6","\"evaluator_version\": 2").find("format_version=6, evaluator_version=2"),std::string::npos)<<d;
    EXPECT_NE(with("\"output\"","\"outptu\"").find("'output'"),std::string::npos)<<d;
    const std::string message=with("\"seed\"","\"sead\"");
    EXPECT_NE(message.find("in node '"),std::string::npos)<<message;
    EXPECT_NE(message.find("'seed'"),std::string::npos)<<message;
}
TEST(TextureRecipe, RejectsInvalidGraphsAndPreservesState) {
    std::string d; auto r=example(); auto original=r.output;
    EXPECT_FALSE(deserialize("{}",r,d)); EXPECT_EQ(r.output,original);
    r.formatVersion=2; EXPECT_FALSE(validate(r,d)); r=example();
    r.connections.push_back({"base","pattern",0}); EXPECT_FALSE(validate(r,d));
    r=example(); r.nodes[0].type=NodeType::BaseColor; r.connections.push_back({"base","pattern",0}); EXPECT_FALSE(validate(r,d));
    r=example(); r.nodes.push_back(r.nodes[0]); EXPECT_FALSE(validate(r,d));
    r=example(); r.connections.clear(); EXPECT_FALSE(validate(r,d));
    r=example(); r.nodes[0].type=NodeType::Blend;
    r.connections={{"pattern","pattern",0},{"pattern","pattern",1},{"pattern","pattern",2},{"pattern","base",0}};
    EXPECT_FALSE(validate(r,d)); EXPECT_NE(d.find("cycle"),std::string::npos);
}
TEST(TextureEvaluator, SeedAndCancellation) {
    auto r=example(); r.nodes[0].type=NodeType::Noise; r.nodes[0].seed=42;
    Image a,b; std::string d; ASSERT_TRUE(evaluate(r,a,d)); ASSERT_TRUE(evaluate(r,b,d)); EXPECT_EQ(a.pixels,b.pixels);
    r.nodes[0].seed=43; ASSERT_TRUE(evaluate(r,b,d)); EXPECT_NE(a.pixels,b.pixels);
    std::atomic_bool cancel=true; auto old=b.pixels; EXPECT_FALSE(evaluate(r,b,d,&cancel)); EXPECT_EQ(old,b.pixels);
}
TEST(TextureEvaluator, LinearAlphaComposite) {
    Recipe r=example(); Node a,b,mask,blend,out;
    a.id="a"; a.first={0,0,0,1}; b.id="b"; b.first={1,1,1,0.5f};
    mask.id="mask"; mask.first={1,1,1,1}; blend.id="blend"; blend.type=NodeType::Blend;
    out.id="out"; out.type=NodeType::BaseColor;
    r.nodes={a,b,mask,blend,out}; r.output="out";
    r.connections={{"a","blend",0},{"b","blend",1},{"mask","blend",2},{"blend","out",0}};
    Image image; std::string d; ASSERT_TRUE(evaluate(r,image,d))<<d;
    EXPECT_FLOAT_EQ(image.pixels[0][0],0.5f); EXPECT_FLOAT_EQ(image.pixels[0][3],1);
}
TEST(TextureRecipe, DiskRoundTripWithoutCache) {
    auto dir=std::filesystem::temp_directory_path()/"cglib-texture-test";
    std::filesystem::create_directories(dir); auto path=dir/"test.texture.json";
    std::string d; auto r=example(); ASSERT_TRUE(save(path,r,d)); ASSERT_TRUE(save(path,r,d));
    Image a,b; ASSERT_TRUE(evaluate(r,a,d)); ASSERT_TRUE(writePng(dir/"test.png",a,d));
    std::filesystem::remove(dir/"test.png"); Recipe loaded; ASSERT_TRUE(load(path,loaded,d)); ASSERT_TRUE(evaluate(loaded,b,d)); EXPECT_EQ(a.pixels,b.pixels);
    std::filesystem::remove(path); std::filesystem::remove(dir);
}

TEST(TextureEvaluator, GradientCheckerAndSrgbPng) {
    auto r=example(); std::string d; Image image;
    r.nodes[0].type=NodeType::Gradient; r.nodes[0].first={0,0,0,1}; r.nodes[0].second={1,1,1,1};
    ASSERT_TRUE(evaluate(r,image,d)); EXPECT_NEAR(image.pixels[0][0],0.5f/512,1e-6f);
    EXPECT_NEAR(image.pixels[511][0],511.5f/512,1e-6f);
    r.nodes[0].type=NodeType::Checker; ASSERT_TRUE(evaluate(r,image,d));
    EXPECT_EQ(image.pixels[0],r.nodes[0].first); EXPECT_EQ(image.pixels[64],r.nodes[0].second);
    Image gray; gray.width=gray.height=1; gray.pixels={{0.5f,0.5f,0.5f,0.5f}};
    auto path=std::filesystem::temp_directory_path()/"cglib-texture-srgb.png";
    ASSERT_TRUE(writePng(path,gray,d));
    auto decoded=Phantom::Graphics::readRgba8(path);
    ASSERT_TRUE(decoded); EXPECT_EQ(decoded->width,1); EXPECT_EQ(decoded->height,1);
    EXPECT_EQ(decoded->pixels[0],188); EXPECT_EQ(decoded->pixels[3],128);
    std::filesystem::remove(path);
    Recipe loaded; std::string json; ASSERT_TRUE(serialize(r,json,d));
    auto pos=json.find("\"resolution\": 512"); ASSERT_NE(pos,std::string::npos);
    json.replace(pos,17,"\"resolution\": 512.5"); EXPECT_FALSE(deserialize(json,loaded,d));
}

TEST(TextureEvaluator, HdrExportPreservesLinearRgb) {
    auto recipe=example();
    recipe.nodes[0].first={8,4,2,0.5f};
    recipe.nodes[0].second={0.5f,0.25f,0.125f,0};
    Image image;
    std::string diagnostic;
    ASSERT_TRUE(evaluate(recipe,image,diagnostic)) << diagnostic;
    const auto path=std::filesystem::temp_directory_path()/"cglib-texture-rgbe.hdr";
    ASSERT_TRUE(writeHdr(path,image,diagnostic)) << diagnostic;
    Phantom::Graphics::HDRImageFileReader reader;
    const bool decoded=reader.read(path.string());
    std::filesystem::remove(path);
    ASSERT_TRUE(decoded);
    const auto hdr=reader.toImage();
    ASSERT_EQ(hdr.getWidth(),image.width);
    ASSERT_EQ(hdr.getHeight(),image.height);
    const auto pixels=hdr.getValues();
    EXPECT_EQ((Color{pixels[0],pixels[1],pixels[2],pixels[3]}),(Color{8,4,2,1}));
    const auto lowerRow=size_t(64)*image.width*4;
    EXPECT_EQ((Color{pixels[lowerRow],pixels[lowerRow+1],pixels[lowerRow+2],pixels[lowerRow+3]}),
        (Color{0.5f,0.25f,0.125f,1}));
}

TEST(TexturePanorama, RoundTripsDimensionsGradientAndSun) {
    auto recipe=example();
    recipe.formatVersion=recipe.evaluatorVersion=6;
    recipe.height=256;
    auto& gradient=recipe.nodes[0];
    gradient.type=NodeType::Gradient;
    gradient.first={0,0,0,1}; gradient.second={1,1,1,1}; gradient.angle=90;
    Node sun;
    sun.id="sun"; sun.type=NodeType::Sun; sun.first={1,0.5f,0.25f,1};
    sun.sun={90,0,2,4,24};
    recipe.nodes.push_back(sun);
    recipe.connections={{"pattern","sun",0},{"sun","base",0}};
    std::string text,d;
    ASSERT_TRUE(serialize(recipe,text,d)) << d;
    Recipe loaded;
    ASSERT_TRUE(deserialize(text,loaded,d)) << d;
    Image image;
    ASSERT_TRUE(evaluate(loaded,image,d)) << d;
    ASSERT_EQ(image.width,512u); ASSERT_EQ(image.height,256u);
    const auto at=[&](unsigned x,unsigned y){return image.pixels[size_t(y)*image.width+x][0];};
    EXPECT_NEAR(at(0,0),0.5f/256,1e-6f);
    EXPECT_NEAR(at(0,255),255.5f/256,1e-6f);
    EXPECT_GT(at(384,128),24);
    EXPECT_GT(at(390,128),1);
    EXPECT_NEAR(at(256,128),128.5f/256,1e-6f);
    recipe.nodes.back().sun.longitude=180;
    ASSERT_TRUE(evaluate(recipe,image,d)) << d;
    EXPECT_NEAR(at(0,128),at(511,128),1e-4f);
    EXPECT_GT(at(0,128),24);
}

TEST(TexturePanorama, StarFieldAddsRoundStarsAndAGlowingBand) {
    auto recipe=example();
    recipe.formatVersion=recipe.evaluatorVersion=7;
    recipe.resolution=512; recipe.height=256;
    recipe.nodes[0].type=NodeType::Solid; recipe.nodes[0].first={0.01f,0.01f,0.01f,1};
    Node stars;
    stars.id="stars"; stars.type=NodeType::Stars; stars.first={1,1,1,1}; stars.seed=7;
    stars.stars.count=500; stars.stars.radius=0.5f; stars.stars.color=0; stars.stars.bandFraction=0;
    recipe.nodes.push_back(stars);
    recipe.connections={{"pattern","stars",0},{"stars","base",0}};
    std::string text,d;
    ASSERT_TRUE(serialize(recipe,text,d)) << d;
    Recipe loaded;
    ASSERT_TRUE(deserialize(text,loaded,d)) << d;
    EXPECT_EQ(loaded.nodes.size(),recipe.nodes.size());
    Image first,second;
    ASSERT_TRUE(evaluate(loaded,first,d)) << d;
    ASSERT_TRUE(evaluate(recipe,second,d)) << d;
    EXPECT_EQ(first.pixels,second.pixels);
    size_t lit=0; float brightest=0;
    for (const auto& p:first.pixels) {
        ASSERT_GE(p[0],0.01f);
        lit+=p[0]>0.02f; brightest=std::max(brightest,p[0]);
    }
    EXPECT_GT(brightest,0.5f);
    EXPECT_GT(lit,100u);
    EXPECT_LT(lit,first.pixels.size()/20);

    // Without stars, the glow alone lights the great circle around the pole (here the horizon) and not the zenith.
    recipe.nodes.back().stars.count=0;
    recipe.nodes.back().stars.bandGlow=1;
    recipe.nodes.back().stars.bandLatitude=90;
    ASSERT_TRUE(evaluate(recipe,first,d)) << d;
    float horizon=0;
    for (unsigned x=0;x<512;++x) horizon=std::max(horizon,first.pixels[size_t(128)*512+x][0]);
    EXPECT_GT(horizon,0.1f);
    EXPECT_FLOAT_EQ(first.pixels[0][0],0.01f);

    recipe.formatVersion=recipe.evaluatorVersion=6;
    EXPECT_FALSE(validate(recipe,d));
}

TEST(Texture, TiledPerlinJoinsItsEdgesInBothDirections) {
    auto recipe=example();
    recipe.formatVersion=recipe.evaluatorVersion=10;
    recipe.resolution=recipe.height=512;
    auto& node=recipe.nodes[0];
    node.type=NodeType::Perlin;
    node.scale=5; node.seed=57;
    node.first={0,0,0,1}; node.second={1,1,1,1};
    node.noise.octaves=3;
    // The largest step between neighbouring pixels inside the image, and across the two seams.
    auto steps=[](const Image& image,float& inside,float& seam) {
        inside=seam=0;
        const size_t w=image.width;
        auto at=[&](size_t x,size_t y) { return image.pixels[y*w+x][0]; };
        for (size_t y=0;y<w;++y) for (size_t x=0;x+1<w;++x)
            inside=std::max({inside,std::abs(at(x,y)-at(x+1,y)),std::abs(at(y,x)-at(y,x+1))});
        for (size_t i=0;i<w;++i) seam=std::max({seam,std::abs(at(0,i)-at(w-1,i)),std::abs(at(i,0)-at(i,w-1))});
    };
    std::string d;
    for (unsigned mode : {1u,2u,4u}) {
        node.noise.mode=mode;
        Image tiled, plane;
        node.mapping=NoiseMapping::Tile;
        ASSERT_TRUE(evaluate(recipe,tiled,d)) << d;
        node.mapping=NoiseMapping::Plane;
        ASSERT_TRUE(evaluate(recipe,plane,d)) << d;
        float inside=0, seam=0;
        steps(tiled,inside,seam);
        EXPECT_GT(inside,0.f);
        EXPECT_LE(seam,inside*1.5f) << "mode " << mode;
        steps(plane,inside,seam);
        EXPECT_GT(seam,inside*3) << "mode " << mode;
    }
    node.mapping=NoiseMapping::Tile; node.noise.mode=1;
    std::string text;
    ASSERT_TRUE(serialize(recipe,text,d)) << d;
    Recipe loaded;
    ASSERT_TRUE(deserialize(text,loaded,d)) << d;
    EXPECT_TRUE(std::any_of(loaded.nodes.begin(),loaded.nodes.end(),[](const Node& n){return n.mapping==NoiseMapping::Tile;}));
    node.noise.lacunarity=2.5f;
    EXPECT_FALSE(validate(recipe,d));
    EXPECT_NE(d.find("lacunarity"),std::string::npos) << d;
    node.noise.lacunarity=3;
    EXPECT_TRUE(validate(recipe,d)) << d;
    recipe.formatVersion=recipe.evaluatorVersion=9;
    EXPECT_FALSE(validate(recipe,d));
    EXPECT_NE(d.find("version 10"),std::string::npos) << d;
}

TEST(Texture, TilesPaintACheckerWithGroutAndShiftedRows) {
    auto recipe=example();
    recipe.formatVersion=recipe.evaluatorVersion=11;
    recipe.resolution=recipe.height=512;
    auto& node=recipe.nodes[0];
    const std::string id=node.id;
    node.type=NodeType::Tiles;
    node.scale=4;
    node.first={1,0,0,1}; node.second={0,1,0,1};
    node.tiles.gap=0.125f; node.tiles.gapColor={0,0,1,1};
    std::string d;
    Image image;
    ASSERT_TRUE(evaluate(recipe,image,d)) << d;
    auto at=[&](unsigned x,unsigned y) { return image.pixels[size_t(y)*512+x]; };
    // Cells are 128 px and the grout 16 px, half of it on each side of a border (also across the image edge).
    EXPECT_EQ(at(64,64),node.first);
    EXPECT_EQ(at(192,64),node.second);
    EXPECT_EQ(at(64,192),node.second);
    EXPECT_EQ(at(192,192),node.first);
    for (unsigned x : {0u,7u,120u,135u,504u,511u}) EXPECT_EQ(at(x,64),node.tiles.gapColor) << x;
    for (unsigned y : {0u,7u,120u,135u,504u,511u}) EXPECT_EQ(at(64,y),node.tiles.gapColor) << y;
    EXPECT_EQ(at(8,64),node.first);
    EXPECT_EQ(at(119,64),node.first);
    // Running bond: the odd rows move half a tile along U, and the tiles still wrap around the image edge.
    node.tiles.shift=0.5f;
    ASSERT_TRUE(evaluate(recipe,image,d)) << d;
    EXPECT_EQ(at(64,64),node.first);
    EXPECT_EQ(at(64,192),node.tiles.gapColor);
    EXPECT_EQ(at(128,192),node.second);
    EXPECT_EQ(at(0,192),at(511,192));
    EXPECT_EQ(at(0,192),node.first);
    // Rows of their own, with the same grout thickness in both directions.
    node.tiles.shift=0; node.tiles.rows=8;
    ASSERT_TRUE(evaluate(recipe,image,d)) << d;
    EXPECT_EQ(at(64,32),node.first);
    EXPECT_EQ(at(64,96),node.second);
    EXPECT_EQ(at(64,7),node.tiles.gapColor);
    EXPECT_EQ(at(64,8),node.first);
    std::string text;
    ASSERT_TRUE(serialize(recipe,text,d)) << d;
    Recipe loaded;
    ASSERT_TRUE(deserialize(text,loaded,d)) << d;
    const auto found=std::find_if(loaded.nodes.begin(),loaded.nodes.end(),[&](const Node& n){return n.id==id;});
    ASSERT_NE(found,loaded.nodes.end());
    EXPECT_EQ(found->tiles,node.tiles);
    // A settings change is seen by the preview cache.
    PreviewEvaluator preview;
    ByteImage before, after;
    ASSERT_TRUE(preview.evaluate(recipe,before,d)) << d;
    node.tiles.gap=0.25f;
    ASSERT_TRUE(preview.evaluate(recipe,after,d)) << d;
    EXPECT_NE(before.pixels,after.pixels);
    node.tiles.gap=0.95f;
    EXPECT_FALSE(validate(recipe,d));
    node.tiles.gap=0; node.tiles.shift=1.5f;
    EXPECT_FALSE(validate(recipe,d));
    node.tiles.shift=0; node.tiles.rows=5000;
    EXPECT_FALSE(validate(recipe,d));
    node.tiles.rows=0;
    EXPECT_TRUE(validate(recipe,d)) << d;
    recipe.formatVersion=recipe.evaluatorVersion=10;
    EXPECT_FALSE(validate(recipe,d));
    EXPECT_NE(d.find("version 11"),std::string::npos) << d;
}

TEST(Texture, WoodDrawsSeamlessRingsAlongEitherAxis) {
    auto recipe=example();
    recipe.formatVersion=recipe.evaluatorVersion=12;
    recipe.resolution=recipe.height=512;
    auto& node=recipe.nodes[0];
    const std::string id=node.id;
    node.type=NodeType::Wood;
    node.scale=8;
    node.seed=7;
    node.first={1,1,1,1}; node.second={0,0,0,1};
    std::string d;
    Image image;
    ASSERT_TRUE(evaluate(recipe,image,d)) << d;
    auto red=[&](unsigned x,unsigned y) { return image.pixels[size_t(y)*512+x][0]; };
    // The step across an edge is no larger than the steps inside the image.
    float inside=0, seamU=0, seamV=0;
    for (unsigned y=0;y<512;++y) for (unsigned x=0;x<512;++x) {
        if (x+1<512) inside=std::max(inside,std::abs(red(x+1,y)-red(x,y)));
        if (y+1<512) inside=std::max(inside,std::abs(red(x,y+1)-red(x,y)));
    }
    for (unsigned i=0;i<512;++i) {
        seamU=std::max(seamU,std::abs(red(0,i)-red(511,i)));
        seamV=std::max(seamV,std::abs(red(i,0)-red(i,511)));
    }
    EXPECT_LE(seamU,inside);
    EXPECT_LE(seamV,inside);
    // Straight rings: eight dark lines across V, constant along U.
    node.wood.warp=0; node.wood.fibers=0;
    ASSERT_TRUE(evaluate(recipe,image,d)) << d;
    unsigned lines=0;
    for (unsigned y=0;y<512;++y) {
        EXPECT_EQ(red(0,y),red(300,y));
        if (red(0,y)<0.5f && red(0,(y+511)%512)>=0.5f) ++lines;
    }
    EXPECT_EQ(lines,8u);
    const Image flat=image;
    node.angle=90;
    ASSERT_TRUE(evaluate(recipe,image,d)) << d;
    for (unsigned i=0;i<512;++i) EXPECT_EQ(red(i,100),flat.pixels[size_t(i)*512+100][0]);
    node.wood.warp=1; node.wood.fibers=0.2f;
    std::string text;
    ASSERT_TRUE(serialize(recipe,text,d)) << d;
    Recipe loaded;
    ASSERT_TRUE(deserialize(text,loaded,d)) << d;
    const auto found=std::find_if(loaded.nodes.begin(),loaded.nodes.end(),[&](const Node& n){return n.id==id;});
    ASSERT_NE(found,loaded.nodes.end());
    EXPECT_EQ(found->wood,node.wood);
    EXPECT_EQ(found->angle,90.0f);
    PreviewEvaluator preview;
    ByteImage before, after;
    ASSERT_TRUE(preview.evaluate(recipe,before,d)) << d;
    node.wood.sharpness=8;
    ASSERT_TRUE(preview.evaluate(recipe,after,d)) << d;
    EXPECT_NE(before.pixels,after.pixels);
    node.angle=45;
    EXPECT_FALSE(validate(recipe,d));
    node.angle=0; node.wood.waves=0;
    EXPECT_FALSE(validate(recipe,d));
    node.wood.waves=1; node.scale=1;
    EXPECT_TRUE(validate(recipe,d)) << d;
    recipe.formatVersion=recipe.evaluatorVersion=11;
    EXPECT_FALSE(validate(recipe,d));
    EXPECT_NE(d.find("version 12"),std::string::npos) << d;
}

TEST(Texture, StencilColoursByTheCoverageOfItsMask) {
    Recipe recipe;
    recipe.formatVersion=recipe.evaluatorVersion=13;
    recipe.resolution=recipe.height=512;
    Node paint; paint.id="mask"; paint.type=NodeType::Paint;
    Stroke dab; dab.color={1,1,1,1}; dab.radius=0.1f; dab.strength=0.5f; dab.hardness=1; dab.samples={{0.5f,0.5f}};
    paint.strokes={dab};
    Node stencil; stencil.id="two"; stencil.type=NodeType::Stencil; stencil.first={1,0,0,1}; stencil.second={0,0,1,1};
    Node base; base.id="base"; base.type=NodeType::BaseColor;
    recipe.nodes={paint,stencil,base};
    recipe.connections={{"mask","two",0},{"two","base",0}};
    recipe.output="base";
    std::string d;
    Image image;
    ASSERT_TRUE(evaluate(recipe,image,d)) << d;
    const Color outside=image.pixels[0], inside=image.pixels[size_t(256)*512+256];
    EXPECT_EQ(outside,(Color{1,0,0,1}));
    EXPECT_NEAR(inside[0],0.5f,1e-5f);
    EXPECT_NEAR(inside[2],0.5f,1e-5f);
    EXPECT_EQ(inside[3],1.0f);
    // An opaque pattern is read by its red channel.
    recipe.nodes[0]=Node{}; recipe.nodes[0].id="mask"; recipe.nodes[0].first={0.25f,0,0,1};
    ASSERT_TRUE(evaluate(recipe,image,d)) << d;
    EXPECT_NEAR(image.pixels[0][0],0.75f,1e-5f);
    EXPECT_NEAR(image.pixels[0][2],0.25f,1e-5f);
    std::string text;
    ASSERT_TRUE(serialize(recipe,text,d)) << d;
    Recipe loaded;
    ASSERT_TRUE(deserialize(text,loaded,d)) << d;
    recipe.formatVersion=recipe.evaluatorVersion=12;
    EXPECT_FALSE(validate(recipe,d));
    EXPECT_NE(d.find("version 13"),std::string::npos) << d;
}

TEST(TexturePanorama, PerlinMappingsAreContinuousAcrossLongitude) {
    auto recipe=example();
    recipe.formatVersion=recipe.evaluatorVersion=6;
    recipe.resolution=1024; recipe.height=512;
    auto& node=recipe.nodes[0];
    node.type=NodeType::Perlin;
    node.scale=3; node.seed=57;
    node.first={0,0,0,1}; node.second={1,1,1,1};
    node.noise.mode=1; node.noise.lacunarity=2.5f; node.noise.octaves=3;
    PreviewEvaluator preview;
    std::string d;
    ByteImage previous;
    for (const auto mapping : {NoiseMapping::WrapU,NoiseMapping::Sphere}) {
        node.mapping=mapping;
        Image image;
        ASSERT_TRUE(evaluate(recipe,image,d)) << d;
        float contrast=0;
        for (unsigned y : {24u,127u,256u,384u,480u}) {
            const size_t row=size_t(y)*image.width;
            EXPECT_NEAR(image.pixels[row][0],image.pixels[row+image.width-1][0],0.04f);
            contrast=std::max(contrast,std::abs(image.pixels[row][0]-image.pixels[row+image.width/4][0]));
        }
        EXPECT_GT(contrast,0.02f);
        ByteImage cached, uncached;
        ASSERT_TRUE(preview.evaluate(recipe,cached,d)) << d;
        ASSERT_TRUE(evaluateSrgb8(recipe,uncached,d,true)) << d;
        EXPECT_EQ(cached.pixels,uncached.pixels);
        EXPECT_NE(cached.pixels,previous.pixels);
        previous=std::move(cached);
    }
}

TEST(TexturePanorama, RectangularPaintUpdatesPreviewAtWrappedEdges) {
    auto recipe=example();
    recipe.formatVersion=recipe.evaluatorVersion=6; recipe.height=256;
    recipe.nodes[0].type=NodeType::Paint;
    PreviewEvaluator preview;
    ByteImage cached, full;
    std::string d;
    ASSERT_TRUE(preview.evaluate(recipe,cached,d)) << d;
    Stroke stroke;
    stroke.wrapU=true;
    stroke.radius=0.05f; stroke.radiusV=0.1f;
    stroke.samples={{0.99f,0.95f}};
    recipe.nodes[0].strokes.push_back(stroke);
    ASSERT_TRUE(preview.evaluate(recipe,cached,d)) << d;
    ASSERT_TRUE(evaluateSrgb8(recipe,full,d,true)) << d;
    ASSERT_EQ(cached.pixels,full.pixels);
    EXPECT_GT(cached.pixels[(size_t(243)*512)*4+3],0);
    EXPECT_EQ(cached.pixels[3],0);
}

TEST(TexturePaint, InterpolationEraseAndClip) {
    auto r=example(); r.formatVersion=r.evaluatorVersion=2; r.nodes[0].type=NodeType::Paint;
    Stroke s; s.radius=0.04f; s.hardness=1; s.samples={{0.1f,0.5f},{0.9f,0.5f}};
    r.nodes[0].strokes={s}; Image image; std::string d;
    ASSERT_TRUE(evaluate(r,image,d))<<d;
    for (unsigned x=52;x<460;++x) EXPECT_FLOAT_EQ(image.pixels[256*512+x][3],1);
    EXPECT_EQ(image.pixels[0],(Color{0,0,0,0}));
    Stroke eraser=s; eraser.erase=true; eraser.radius=0.08f; eraser.samples={{0.5f,0.5f}};
    r.nodes[0].strokes.push_back(eraser); ASSERT_TRUE(evaluate(r,image,d));
    EXPECT_FLOAT_EQ(image.pixels[256*512+256][3],0);
    EXPECT_FLOAT_EQ(image.pixels[256*512+100][3],1);
    s.samples={{-0.1f,0},{0.5f,0}}; r.nodes[0].strokes={s};
    ASSERT_TRUE(evaluate(r,image,d)); EXPECT_FLOAT_EQ(image.pixels[0][3],1);
    EXPECT_FLOAT_EQ(image.pixels[511*512][3],0);
}
TEST(TexturePaint, EllipticalAndWrappingBrushes) {
    auto r=example(); r.formatVersion=r.evaluatorVersion=5; r.nodes[0].type=NodeType::Paint;
    Stroke s; s.radius=0.05f; s.hardness=1; s.samples={{0.5f,0.5f}}; s.radiusV=0.02f;
    r.nodes[0].strokes={s}; Image image; std::string d;
    ASSERT_TRUE(evaluate(r,image,d))<<d;
    EXPECT_FLOAT_EQ(image.pixels[256*512+256+20][3],1);    // 20 px sideways is inside the wide radius (25.6 px)
    EXPECT_FLOAT_EQ(image.pixels[(256+20)*512+256][3],0);  // 20 px down is outside the short radius (10.2 px)
    EXPECT_FLOAT_EQ(image.pixels[(256+8)*512+256][3],1);
    Stroke edge; edge.radius=0.04f; edge.hardness=1; edge.samples={{0.99f,0.5f}};
    r.nodes[0].strokes={edge}; ASSERT_TRUE(evaluate(r,image,d))<<d;
    EXPECT_FLOAT_EQ(image.pixels[256*512+2][3],0);          // no wrap: the left edge stays empty
    r.nodes[0].strokes[0].wrapU=true; ASSERT_TRUE(evaluate(r,image,d))<<d;
    EXPECT_FLOAT_EQ(image.pixels[256*512+2][3],1);          // wrap: the dab continues on the left
    EXPECT_FLOAT_EQ(image.pixels[2*512+2][3],0);
    Stroke top; top.radius=0.04f; top.hardness=1; top.samples={{0.5f,0.01f}}; top.wrapV=true;
    r.nodes[0].strokes={top}; ASSERT_TRUE(evaluate(r,image,d))<<d;
    EXPECT_FLOAT_EQ(image.pixels[510*512+256][3],1);        // wrapped to the bottom
    std::string text,again; Recipe loaded; ASSERT_TRUE(serialize(r,text,d))<<d; ASSERT_TRUE(deserialize(text,loaded,d))<<d;
    ASSERT_TRUE(serialize(loaded,again,d)); EXPECT_EQ(text,again);
    auto painted=std::find_if(loaded.nodes.begin(),loaded.nodes.end(),[](const Node& n){return n.type==NodeType::Paint;});
    EXPECT_TRUE(painted->strokes[0].wrapV && !painted->strokes[0].wrapU);
    // Plain strokes keep their bytes: the new keys appear only when used.
    r.nodes[0].strokes={s}; r.nodes[0].strokes[0].radiusV=0; ASSERT_TRUE(serialize(r,text,d)); EXPECT_EQ(text.find("radius_v"),std::string::npos);
    EXPECT_EQ(text.find("wrap_"),std::string::npos);
    r.formatVersion=r.evaluatorVersion=2; r.nodes[0].strokes={edge}; r.nodes[0].strokes[0].wrapU=true; EXPECT_FALSE(validate(r,d));
    EXPECT_NE(d.find("version 5"),std::string::npos);
    r.formatVersion=r.evaluatorVersion=5; r.nodes[0].strokes[0].radiusV=2; EXPECT_FALSE(validate(r,d));
}
TEST(TexturePaint, RoundTripResolutionAndInvalidStrokes) {
    auto r=example(); r.formatVersion=r.evaluatorVersion=2; r.nodes[0].type=NodeType::Paint;
    Stroke s; s.radius=0.08f; s.hardness=0; s.strength=0.5f; s.samples={{0.5f,0.5f}};
    r.nodes[0].strokes={s}; std::string text,again,d; Recipe loaded; Image first,second;
    ASSERT_TRUE(serialize(r,text,d)); ASSERT_TRUE(deserialize(text,loaded,d));
    ASSERT_TRUE(serialize(loaded,again,d)); EXPECT_EQ(text,again);
    ASSERT_TRUE(evaluate(r,first,d)); ASSERT_TRUE(evaluate(loaded,second,d)); EXPECT_EQ(first.pixels,second.pixels);
    EXPECT_NEAR(first.pixels[256*512+256][3],0.5f,0.015f);
    EXPECT_GT(first.pixels[256*512+260][3],first.pixels[256*512+285][3]);
    loaded.resolution=1024; ASSERT_TRUE(evaluate(loaded,second,d));
    EXPECT_NEAR(first.pixels[256*512+256][3],second.pixels[512*1024+512][3],0.01f);
    auto painted=std::find_if(loaded.nodes.begin(),loaded.nodes.end(),[](const Node& n){return n.type==NodeType::Paint;});
    ASSERT_NE(painted,loaded.nodes.end()); painted->strokes[0].radius=0; EXPECT_FALSE(validate(loaded,d));
    loaded=r; loaded.nodes[0].strokes[0].samples.clear(); EXPECT_FALSE(validate(loaded,d));
    loaded=r; loaded.formatVersion=loaded.evaluatorVersion=1; EXPECT_FALSE(validate(loaded,d));
    loaded=r; loaded.nodes[0].type=NodeType::Solid; EXPECT_FALSE(validate(loaded,d));
    auto old=second.pixels; std::atomic_bool cancel=true; EXPECT_FALSE(evaluate(r,second,d,&cancel)); EXPECT_EQ(old,second.pixels);
}

TEST(TexturePreview, PackedBytesMatchFloatEvaluationPngAndCancellation) {
    auto r=example(); r.formatVersion=r.evaluatorVersion=2; r.resolution=1024;
    Node paint; paint.id="paint"; paint.type=NodeType::Paint;
    Stroke stroke; stroke.color={0.2f,0.6f,0.9f,0.7f}; stroke.radius=0.08f; stroke.strength=0.6f; stroke.samples={{0.1f,0.2f},{0.9f,0.8f}};
    paint.strokes={stroke};
    Node mask; mask.id="mask"; mask.first={1,1,1,1};
    Node blend; blend.id="blend"; blend.type=NodeType::Blend;
    r.nodes.push_back(paint); r.nodes.push_back(mask); r.nodes.push_back(blend);
    r.connections={{"pattern","blend",0},{"paint","blend",1},{"mask","blend",2},{"blend","base",0}};
    Image linear; ByteImage preview,rgba; std::string d;
    ASSERT_TRUE(evaluate(r,linear,d))<<d;
    ASSERT_TRUE(evaluateSrgb8(r,preview,d,true))<<d;
    ASSERT_TRUE(evaluateSrgb8(r,rgba,d,false))<<d;
    auto path=std::filesystem::temp_directory_path()/"cglib-texture-preview.png";
    ASSERT_TRUE(writePng(path,linear,d));
    auto decoded=Phantom::Graphics::readRgba8(path);
    ASSERT_TRUE(decoded); ASSERT_EQ(decoded->width,1024); ASSERT_EQ(decoded->height,1024);
    auto& expected=decoded->pixels;
    EXPECT_EQ(rgba.pixels,expected);
    for(size_t p=0;p<expected.size();p+=4) std::swap(expected[p],expected[p+2]);
    EXPECT_EQ(preview.pixels,expected);
    auto original=preview.pixels; std::atomic_bool cancel=true;
    EXPECT_FALSE(evaluateSrgb8(r,preview,d,true,&cancel)); EXPECT_EQ(original,preview.pixels);
    r.resolution=17; EXPECT_FALSE(evaluateSrgb8(r,preview,d)); EXPECT_EQ(original,preview.pixels);
    std::filesystem::remove(path);
}

TEST(TexturePreview, IncrementalCacheMatchesFullReplayAndInvalidates) {
    auto r=example(); r.formatVersion=r.evaluatorVersion=2; r.resolution=1024;
    r.nodes[0].type=NodeType::Paint;
    PreviewEvaluator cache; ByteImage actual,expected; std::string d;
    auto compare=[&] {
        ASSERT_TRUE(cache.evaluate(r,actual,d))<<d;
        ASSERT_TRUE(evaluateSrgb8(r,expected,d,true))<<d;
        EXPECT_EQ(actual.width,expected.width); EXPECT_EQ(actual.pixels,expected.pixels);
    };
    compare();
    Stroke s; s.color={0.1f,0.4f,0.8f,0.7f}; s.strength=0.35f; s.radius=0.035f; s.samples={{-0.02f,0.1f},{0.5f,0.5f},{1.1f,0.9f}};
    r.nodes[0].strokes.push_back(s); compare();
    s.erase=true; s.samples={{0.5f,0.5f}}; r.nodes[0].strokes.push_back(s); compare();
    s.erase=false; s.samples={{-0.9f,-0.9f}}; r.nodes[0].strokes.push_back(s); compare(); // outside, no changed pixels
    auto previous=actual.pixels; std::atomic_bool cancel=true;
    s.samples={{0.6f,0.2f}}; r.nodes[0].strokes.push_back(s);
    EXPECT_FALSE(cache.evaluate(r,actual,d,&cancel)); EXPECT_EQ(previous,actual.pixels);
    compare(); // cancelled work did not advance cache
    r.nodes[0].strokes[0].color={0.9f,0.2f,0.4f,0.5f}; compare(); // edited stroke rebuilds
    r.nodes[0].strokes.pop_back(); compare(); // undo rebuilds
    r.nodes[0].strokes.push_back(s); compare(); // redo / append
    r.nodes[0].x=200; compare(); // placement does not affect evaluation
    r.resolution=512; compare();
    r.nodes[0].strokes.clear(); r.nodes[0].type=NodeType::Noise; compare(); // topology and parameters rebuild
    r.nodes[0].seed=123; compare();
    auto saved=actual.pixels; r.connections.clear(); EXPECT_FALSE(cache.evaluate(r,actual,d)); EXPECT_EQ(saved,actual.pixels);
}

TEST(TexturePreview, CancellationDuringWorkRollsBackCachedPaint) {
    auto r=example(); r.formatVersion=r.evaluatorVersion=2; r.resolution=2048; r.nodes[0].type=NodeType::Paint;
    PreviewEvaluator cache; ByteImage preview,expected; std::string d;
    ASSERT_TRUE(cache.evaluate(r,preview,d)); const auto original=preview.pixels;
    auto heavy=r; Stroke fill; fill.radius=0.4f; fill.strength=0.2f; fill.color={0,1,0,0.8f};
    fill.samples={{0.1f,0.1f},{0.9f,0.9f},{0.1f,0.9f},{0.9f,0.1f}}; heavy.nodes[0].strokes.push_back(fill);
    std::atomic_bool cancel=false;
    std::thread request([&]{std::this_thread::sleep_for(std::chrono::milliseconds(10));cancel.store(true);});
    const bool completed=cache.evaluate(heavy,preview,d,&cancel); request.join();
    EXPECT_FALSE(completed); EXPECT_EQ(original,preview.pixels);
    // A subsequent translucent stroke reveals corruption of the retained paint
    // layer even if cancellation had restored the packed output alone.
    Stroke small; small.color={1,0,0,0.3f}; small.radius=0.05f; small.samples={{0.5f,0.5f}};
    r.nodes[0].strokes.push_back(small);
    ASSERT_TRUE(cache.evaluate(r,preview,d)); ASSERT_TRUE(evaluateSrgb8(r,expected,d,true)); EXPECT_EQ(preview.pixels,expected.pixels);
}

namespace {
Recipe spatialRecipe(Node node, const std::filesystem::path& directory) {
    Recipe r; r.formatVersion=r.evaluatorVersion=8; r.resolution=16; r.baseDirectory=directory;
    Node image; image.id="position"; image.type=NodeType::Image; image.spatial.path="position.png";
    node.id="node";
    Node out; out.id="base"; out.type=NodeType::BaseColor;
    r.nodes={image,node,out}; r.connections={{"position","node",0},{"node","base",0}}; r.output="base";
    return r;
}
// Red runs 0..1 along U, green along V, blue is 0.
std::filesystem::path positionImage() {
    const auto directory=std::filesystem::temp_directory_path()/"phantom-texture-spatial";
    std::filesystem::create_directories(directory);
    Image image; image.width=image.height=16; image.pixels.resize(256);
    for (unsigned y=0;y<16;++y) for (unsigned x=0;x<16;++x) image.pixels[y*16+x]={x/15.0f,y/15.0f,0,1};
    std::vector<uint8_t> bytes;
    for (const auto& c:image.pixels) for (float v:c) bytes.push_back(uint8_t(std::lround(v*255)));
    std::ofstream f(directory/"position.png",std::ios::binary);
    EXPECT_TRUE(Phantom::Graphics::writePngRgba8(f,bytes,16,16));
    return directory;
}
}
TEST(TextureSpatial, RoundTripsAndEvaluatesEveryNode) {
    const auto directory=positionImage();
    for (auto type : {NodeType::Noise3D,NodeType::Cells3D,NodeType::Remap,NodeType::Ramp,NodeType::Ellipsoid}) {
        Node node; node.type=type; node.spatial.frequency=4;
        node.spatial.stops={{0,{0,0,0,1}},{0.5f,{1,0,0,1}},{1,{1,1,1,1}}};
        node.spatial.radius={0.5f,0.5f,0.5f};
        const auto r=spatialRecipe(node,directory);
        std::string d,json,again; Recipe loaded; Image image,replay;
        ASSERT_TRUE(serialize(r,json,d))<<d;
        ASSERT_TRUE(deserialize(json,loaded,d))<<d;
        ASSERT_TRUE(serialize(loaded,again,d)); EXPECT_EQ(json,again);
        loaded.baseDirectory=directory;
        ASSERT_TRUE(evaluate(r,image,d))<<d; ASSERT_TRUE(evaluate(loaded,replay,d))<<d;
        EXPECT_EQ(image.pixels,replay.pixels);
    }
}
TEST(TextureSpatial, RemapRampAndEllipsoidReadTheImageValues) {
    const auto directory=positionImage();
    std::string d; Image image;
    Node remap; remap.type=NodeType::Remap; remap.spatial.channel=1; remap.spatial.low=1; remap.spatial.high=0;
    ASSERT_TRUE(evaluate(spatialRecipe(remap,directory),image,d))<<d;
    EXPECT_NEAR(image.pixels[0][0],1,0.01f); EXPECT_NEAR(image.pixels[15*16][0],0,0.01f);
    Node ramp; ramp.type=NodeType::Ramp; ramp.spatial.stops={{0,{1,0,0,1}},{1,{0,0,1,1}}};
    ASSERT_TRUE(evaluate(spatialRecipe(ramp,directory),image,d))<<d;
    EXPECT_NEAR(image.pixels[0][0],1,0.01f); EXPECT_NEAR(image.pixels[15][2],1,0.01f);
    Node ellipsoid; ellipsoid.type=NodeType::Ellipsoid; ellipsoid.spatial.radius={0.4f,0.4f,0.4f};
    ASSERT_TRUE(evaluate(spatialRecipe(ellipsoid,directory),image,d))<<d;
    EXPECT_NEAR(image.pixels[0][0],1,0.01f); EXPECT_NEAR(image.pixels[255][0],0,0.01f);
}
TEST(TextureSpatial, RemapExponentShapesTheWeightAndNeedsVersion9) {
    const auto directory=positionImage();
    Node node; node.type=NodeType::Remap;
    std::string d,json; Image linear,shaped;
    const auto plain=spatialRecipe(node,directory);
    ASSERT_TRUE(evaluate(plain,linear,d))<<d;
    ASSERT_TRUE(serialize(plain,json,d))<<d;
    EXPECT_EQ(json.find("exponent"),std::string::npos);   // the default leaves older documents unchanged

    node.spatial.exponent=2;
    auto r=spatialRecipe(node,directory);
    EXPECT_FALSE(validate(r,d));
    EXPECT_NE(d.find("version 9"),std::string::npos)<<d;
    r.formatVersion=r.evaluatorVersion=9;
    ASSERT_TRUE(evaluate(r,shaped,d))<<d;
    ASSERT_EQ(linear.pixels.size(),shaped.pixels.size());
    for (size_t i=0;i<linear.pixels.size();++i) EXPECT_NEAR(shaped.pixels[i][0],linear.pixels[i][0]*linear.pixels[i][0],1e-5f);

    Recipe loaded; std::string again;
    ASSERT_TRUE(serialize(r,json,d))<<d;
    ASSERT_TRUE(deserialize(json,loaded,d))<<d;
    ASSERT_TRUE(serialize(loaded,again,d))<<d;
    EXPECT_EQ(json,again);
    for (float bad : {0.0f,-1.0f}) { r.nodes[1].spatial.exponent=bad; EXPECT_FALSE(validate(r,d))<<bad; }
}
TEST(TextureSpatial, RefusesEscapingPathsOldVersionsAndMissingImages) {
    const auto directory=positionImage();
    Node node; node.type=NodeType::Remap;
    auto r=spatialRecipe(node,directory); std::string d;
    for (const char* path : {"../position.png","/position.png","C:/position.png","a\\position.png",""}) {
        r.nodes[0].spatial.path=path; EXPECT_FALSE(validate(r,d))<<path;
    }
    r.nodes[0].spatial.path="missing.png"; Image image;
    EXPECT_TRUE(validate(r,d)); EXPECT_FALSE(evaluate(r,image,d)); EXPECT_NE(d.find("missing.png"),std::string::npos);
    r.formatVersion=r.evaluatorVersion=7; EXPECT_FALSE(validate(r,d));
}

TEST(TextureText, DrawsLettersOverTheBackgroundAndRoundTrips) {
    Node text; text.id="label"; text.type=NodeType::Text; text.first={0,0,0,0}; text.second={1,0,0,1};
    text.text={"AB\nA","",0.25f,{0.5f,0.5f},1,1.2f};
    Node out; out.id="base"; out.type=NodeType::BaseColor;
    Recipe r; r.resolution=512; r.nodes={text,out}; r.connections={{"label","base",0}}; r.output="base";
    std::string d; Image image;
    EXPECT_FALSE(validate(r,d)); EXPECT_NE(d.find("version 14"),std::string::npos)<<d;
    r.formatVersion=r.evaluatorVersion=14;
    ASSERT_TRUE(evaluate(r,image,d))<<d;
    EXPECT_EQ(image.pixels[0][3],0.0f);
    size_t solid=0, edge=0;
    for (const auto& c:image.pixels) {
        if (c[3]==1) ++solid; else if (c[3]>0) ++edge;
        if (c[3]>0) { EXPECT_NEAR(c[0],1.0f,1e-5f); EXPECT_NEAR(c[1],0.0f,1e-5f); } // no dark fringe
    }
    EXPECT_GT(solid,100u); EXPECT_GT(edge,10u);
    std::string json,again; Recipe loaded;
    ASSERT_TRUE(serialize(r,json,d))<<d; ASSERT_TRUE(deserialize(json,loaded,d))<<d; ASSERT_TRUE(serialize(loaded,again,d))<<d;
    EXPECT_EQ(json,again); EXPECT_EQ(loaded.nodes[1].text,r.nodes[0].text);
    for (const char* font : {"../a.ttf","C:/a.ttf","a\\b.ttf","a.txt"}) { r.nodes[0].text.font=font; EXPECT_FALSE(validate(r,d))<<font; }
    r.nodes[0].text.font="no-such-font.ttf";
    EXPECT_TRUE(validate(r,d)); EXPECT_FALSE(evaluate(r,image,d)); EXPECT_NE(d.find("no-such-font.ttf"),std::string::npos);
    r.nodes[0].text.font=""; r.nodes[0].text.text="\xff"; EXPECT_FALSE(validate(r,d));
}

TEST(Texture, DotsAndStreaksRepeatWithoutSeams) {
    auto recipe=example();
    recipe.formatVersion=recipe.evaluatorVersion=15;
    recipe.resolution=recipe.height=256;
    auto& node=recipe.nodes[0];
    std::string d;
    Image image;
    auto red=[&](unsigned x,unsigned y) { return image.pixels[size_t(y)*256+x][0]; };
    node.first={0,0,0,1}; node.second={1,1,1,1};
    node.type=NodeType::Dots;
    node.scale=8;
    node.dots.rows=1;
    ASSERT_TRUE(evaluate(recipe,image,d)) << d;
    // One row of eight dots across the middle.
    unsigned dots=0;
    for (unsigned x=0;x<256;++x) if (red(x,128)>0.5f && red((x+255)%256,128)<=0.5f) ++dots;
    EXPECT_EQ(dots,8u);
    for (unsigned x=0;x<256;++x) EXPECT_EQ(red(x,0),0.0f);
    // An offset of one whole image is the same picture.
    const Image base=image;
    node.dots.offset={1,0};
    ASSERT_TRUE(evaluate(recipe,image,d)) << d;
    for (size_t i=0;i<base.pixels.size();++i) ASSERT_NEAR(image.pixels[i][0],base.pixels[i][0],1.0e-3f);

    node.type=NodeType::Streaks;
    node.scale=12;
    node.seed=3;
    node.streaks.width=0.03f;
    ASSERT_TRUE(evaluate(recipe,image,d)) << d;
    float inside=0, seamU=0, seamV=0;
    for (unsigned y=0;y<256;++y) for (unsigned x=0;x<256;++x) {
        if (x+1<256) inside=std::max(inside,std::abs(red(x+1,y)-red(x,y)));
        if (y+1<256) inside=std::max(inside,std::abs(red(x,y+1)-red(x,y)));
    }
    for (unsigned i=0;i<256;++i) {
        seamU=std::max(seamU,std::abs(red(0,i)-red(255,i)));
        seamV=std::max(seamV,std::abs(red(i,0)-red(i,255)));
    }
    EXPECT_GT(inside,0.3f);
    EXPECT_LE(seamU,inside);
    EXPECT_LE(seamV,inside);
    // Streaks run down: starting them all at V=0.25 leaves everything above clean.
    node.streaks.start=0.25f; node.streaks.spread=0; node.streaks.length=0.5f;
    ASSERT_TRUE(evaluate(recipe,image,d)) << d;
    for (unsigned y=0;y<63;++y) for (unsigned x=0;x<256;++x) ASSERT_EQ(red(x,y),0.0f);

    std::string json;
    ASSERT_TRUE(serialize(recipe,json,d)) << d;
    Recipe loaded;
    ASSERT_TRUE(deserialize(json,loaded,d)) << d;
    std::string again;
    ASSERT_TRUE(serialize(loaded,again,d)) << d;
    EXPECT_EQ(json,again);
    recipe.formatVersion=recipe.evaluatorVersion=14;
    EXPECT_FALSE(validate(recipe,d));
    EXPECT_NE(d.find("version 15"),std::string::npos) << d;
}
