#include "Texture.h"
#include "TextRaster.h"
#include "../Math/Noise/PerlinNoise.h"
#include "../Math/Fractal/EscapeTime.h"
#include <algorithm>
#include <cmath>
#include <fstream>
#include <functional>
#include <map>
#include <numbers>
#include <sstream>
#include <tuple>
#include <thread>
#include <nlohmann/json.hpp>
#include "../Graphics/Core/ImageCodec.h"
#include <limits>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace Phantom::Texture {
using Json = nlohmann::json;
// RGBE stores the binary exponent plus 128 in one byte.
static constexpr float rgbeLimit = 0x1p127f;
static bool validHdrChannel(float value) { return value >= 0 && value < rgbeLimit; }
static unsigned integer(const Json& v) {
    // Reject fractional, negative and overflowing integers before conversion.
    if ((!v.is_number_unsigned() && !v.is_number_integer()) ||
        (v.is_number_integer() && v.get<int64_t>() < 0) || v.get<uint64_t>() > UINT32_MAX)
        return UINT32_MAX;
    return v.get<unsigned>();
}
const std::vector<NodeInfo>& catalog() {
    static const std::vector<NodeInfo> items{{NodeType::Solid,"solid",0},{NodeType::Noise,"noise",0},
        {NodeType::Gradient,"gradient",0},{NodeType::Checker,"checker",0},
        {NodeType::Blend,"blend",3},{NodeType::BaseColor,"base_color",1},{NodeType::Paint,"paint",0},{NodeType::Perlin,"perlin",0},
        {NodeType::Mandelbrot,"mandelbrot",0},{NodeType::Julia,"julia",0},
        {NodeType::HeightOutput,"height_output",1},{NodeType::OcclusionOutput,"occlusion_output",1},
        {NodeType::RoughnessOutput,"roughness_output",1},{NodeType::MetallicOutput,"metallic_output",1},
        {NodeType::Stripe,"stripe",0},{NodeType::Sun,"sun",1},{NodeType::Stars,"stars",1},
        {NodeType::Image,"image",0},{NodeType::Noise3D,"noise3d",1},{NodeType::Cells3D,"cells3d",1},
        {NodeType::Remap,"remap",1},{NodeType::Ramp,"ramp",1},{NodeType::Ellipsoid,"ellipsoid",1},
        {NodeType::Tiles,"tiles",0},{NodeType::Wood,"wood",0},{NodeType::Stencil,"stencil",1},
        {NodeType::Text,"text",0},{NodeType::Dots,"dots",0},{NodeType::Streaks,"streaks",0}};
    return items;
}
static const NodeInfo* info(NodeType type) {
    for (const auto& i : catalog()) if (i.type == type) return &i;
    return nullptr;
}
static bool fail(std::string& d, const char* message) { d = message; return false; }
static Math::Noise::FractalSettings fractalSettings(const NoiseSettings& s) {
    return {static_cast<Math::Noise::FractalMode>(s.mode),s.octaves,s.lacunarity,s.gain,s.ridgeOffset,s.ridgeFeedback};
}
static bool bounded(double v) { return std::isfinite(v) && std::abs(v)<=1000000; }
static bool procedural(NodeType t) { return t==NodeType::Perlin || t==NodeType::Mandelbrot || t==NodeType::Julia; }
static bool scalarOutput(NodeType t) { return t==NodeType::HeightOutput || t==NodeType::OcclusionOutput || t==NodeType::RoughnessOutput || t==NodeType::MetallicOutput; }
static bool terminal(NodeType t) { return t==NodeType::BaseColor || scalarOutput(t); }
static bool spatial(NodeType t) { return t>=NodeType::Image && t<=NodeType::Ellipsoid; }
// A portable path inside the recipe's directory: relative, forward slashes, no drive and no "..".
static bool containedPath(const std::string& path) {
    if (path.empty() || path.size()>512 || path.front()=='/' || path.find('\\')!=std::string::npos || path.find(':')!=std::string::npos) return false;
    std::istringstream parts(path);
    for (std::string part; std::getline(parts,part,'/');) if (part.empty() || part=="." || part=="..") return false;
    return path.back()!='/';
}
static const char* spatialProblem(const Node& node) {
    const auto& s=node.spatial;
    switch (node.type) {
    case NodeType::Image:
        if (!containedPath(s.path)) return "Image path must be relative to the recipe, with forward slashes and no '..'";
        if (!(s.range>=0 && bounded(s.range))) return "Invalid image range";
        break;
    case NodeType::Noise3D:
        if (!(s.frequency>0 && bounded(s.frequency))) return "Invalid frequency";
        if (!Math::Noise::validateFractalSettings(fractalSettings(node.noise))) return "Invalid noise3d settings";
        break;
    case NodeType::Cells3D:
        if (!(s.frequency>0 && bounded(s.frequency)) || s.cellMode>2 || !(s.jitter>=0 && s.jitter<=1)) return "Invalid cells3d settings";
        break;
    case NodeType::Remap:
        if (s.channel>2 || !bounded(s.low) || !bounded(s.high) || s.low==s.high || !(s.exponent>0 && bounded(s.exponent))) return "Invalid remap settings";
        break;
    case NodeType::Ramp:
        if (s.channel>2 || s.stops.size()<2 || s.stops.size()>16) return "A ramp needs 2..16 stops";
        for (size_t i=0;i<s.stops.size();++i) {
            if (!bounded(s.stops[i].position) || (i && !(s.stops[i].position>s.stops[i-1].position))) return "Ramp positions must ascend";
            for (size_t k=0;k<3;++k) if (!validHdrChannel(s.stops[i].color[k])) return "Invalid ramp colour";
            if (!(s.stops[i].color[3]>=0 && s.stops[i].color[3]<=1)) return "Invalid ramp alpha";
        }
        break;
    case NodeType::Ellipsoid:
        for (size_t k=0;k<3;++k) if (!bounded(s.center[k]) || !(s.radius[k]>0 && bounded(s.radius[k]))) return "Invalid ellipsoid";
        if (!(s.softness>=0 && s.softness<=1)) return "Invalid ellipsoid softness";
        break;
    default: break;
    }
    return nullptr;
}
struct Graph {
    std::map<std::string, size_t> ids;
    std::vector<std::vector<size_t>> inputs;
    std::vector<size_t> order;
};
static bool prepare(const Recipe& r, Graph& g, std::string& d) {
    if (r.formatVersion < 1 || r.formatVersion > 15 || r.evaluatorVersion != r.formatVersion) {
        d = "Unsupported recipe/evaluator version: format_version=" + std::to_string(r.formatVersion) + ", evaluator_version=" + std::to_string(r.evaluatorVersion)
            + " (both must be the same number from 1 to 15)";
        return false;
    }
    if (r.formatVersion < 6 && (r.height || (r.resolution != 512 && r.resolution != 1024 && r.resolution != 2048 && r.resolution != 4096)))
        return fail(d,"Legacy resolution must be square: 512, 1024, 2048 or 4096");
    if (!r.resolution || r.resolution > 4096 || r.imageHeight() > 4096)
        return fail(d,"Image width and height must be in [1,4096]");
    if (r.nodes.empty() || r.nodes.size() > 256) return fail(d,"Graph must contain 1..256 nodes");
    g.inputs.resize(r.nodes.size());
    size_t sampleCount = 0, strokeCount = 0;
    for (size_t n = 0; n < r.nodes.size(); ++n) {
        const auto& node = r.nodes[n]; const auto* i = info(node.type);
        if (!i || node.id.empty() || !g.ids.emplace(node.id,n).second) return fail(d,"Unknown type, empty or duplicate node ID");
        if (!node.scale || node.scale > 4096 || !std::isfinite(node.x) || !std::isfinite(node.y)) return fail(d,"Invalid node parameters");
        for (const auto& color : {node.first,node.second}) {
            for (size_t k=0;k<3;++k)
                if (!validHdrChannel(color[k])) return fail(d,"Node RGB must be nonnegative linear values below 2^127");
            if (!std::isfinite(color[3]) || color[3]<0 || color[3]>1)
                return fail(d,"Node alpha must be in [0,1]");
        }
        if (node.type == NodeType::Paint && r.formatVersion < 2) return fail(d,"Paint requires recipe version 2");
        if (scalarOutput(node.type) && r.formatVersion < 4) return fail(d,"Scalar output nodes require recipe version 4");
        if (node.type == NodeType::Stripe && r.formatVersion < 5) return fail(d,"Stripe requires recipe version 5");
        if (node.type == NodeType::Tiles) {
            if (r.formatVersion < 11) return fail(d,"Tiles requires recipe version 11");
            const auto& t=node.tiles;
            if (t.rows>4096 || !(t.gap>=0 && t.gap<=0.9f) || !(t.shift>=0 && t.shift<=1)) return fail(d,"Invalid tile rows, gap or shift");
            for (size_t k=0;k<3;++k) if (!validHdrChannel(t.gapColor[k])) return fail(d,"Node RGB must be nonnegative linear values below 2^127");
            if (!std::isfinite(t.gapColor[3]) || t.gapColor[3]<0 || t.gapColor[3]>1) return fail(d,"Node alpha must be in [0,1]");
        }
        if (node.type == NodeType::Stencil && r.formatVersion < 13) return fail(d,"Stencil requires recipe version 13");
        if (node.type == NodeType::Text) {
            if (r.formatVersion < 14) return fail(d,"Text requires recipe version 14");
            if (const char* problem=textProblem(node.text)) return fail(d,problem);
        }
        if (node.type == NodeType::Dots) {
            if (r.formatVersion < 15) return fail(d,"Dots requires recipe version 15");
            const auto& s=node.dots;
            if (s.rows>4096 || !(s.radius>0 && s.radius<=1) || !(s.softness>=0 && s.softness<=1) || !(s.shift>=0 && s.shift<=1) ||
                !(std::abs(s.offset[0])<=1) || !(std::abs(s.offset[1])<=1))
                return fail(d,"Invalid dot rows, radius, softness, shift or offset");
        }
        if (node.type == NodeType::Streaks) {
            if (r.formatVersion < 15) return fail(d,"Streaks requires recipe version 15");
            const auto& s=node.streaks;
            if (node.scale>512 || !(s.length>0 && s.length<=1) || !(s.width>0 && s.width*float(node.scale)<=2) ||
                !(s.taper>=0 && s.taper<=1) || !(s.start>=0 && s.start<=1) || !(s.spread>=0 && s.spread<=1))
                return fail(d,"Invalid streak count (1..512), length, width (at most 2 columns), taper, start or spread");
        }
        if (node.type == NodeType::Wood) {
            if (r.formatVersion < 12) return fail(d,"Wood requires recipe version 12");
            const auto& w=node.wood;
            if (!w.waves || w.waves>256 || !(w.warp>=0 && w.warp<=8) || !(w.sharpness>=1 && w.sharpness<=32) || !(w.fibers>=0 && w.fibers<=1))
                return fail(d,"Invalid wood waves, warp, sharpness or fibers");
            if (node.angle != 0 && node.angle != 90) return fail(d,"The wood angle must be 0 or 90");
        }
        if (!std::isfinite(node.angle) || std::abs(node.angle) > 3600 ||
            (node.angle != 0 && node.type != NodeType::Stripe && node.type != NodeType::Gradient && node.type != NodeType::Wood)) return fail(d,"Invalid node angle");
        if (r.formatVersion < 6 && (node.type == NodeType::Sun || (node.type == NodeType::Gradient && node.angle != 0)
            || node.mapping != NoiseMapping::Plane)) return fail(d,"Panorama nodes and settings require recipe version 6");
        if (node.mapping > NoiseMapping::Tile || (node.mapping != NoiseMapping::Plane && node.type != NodeType::Perlin))
            return fail(d,"Invalid Perlin mapping");
        if (node.mapping == NoiseMapping::Tile) {
            if (r.formatVersion < 10) return fail(d,"A tiling Perlin mapping requires recipe version 10");
            // Every octave must repeat a whole number of times across the image.
            if (node.noise.mode!=0 && node.noise.lacunarity!=std::floor(node.noise.lacunarity))
                return fail(d,"A tiling Perlin mapping requires a whole-number lacunarity");
        }
        if (node.type == NodeType::Sun) {
            const auto& s=node.sun;
            if (!std::isfinite(s.longitude) || std::abs(s.longitude)>3600 || !std::isfinite(s.latitude) || std::abs(s.latitude)>90 ||
                !(s.radius>0 && s.radius<=90) || !(s.glow>=0 && s.radius+s.glow<=180) || !validHdrChannel(s.intensity))
                return fail(d,"Invalid sun longitude, latitude, radius, glow or intensity");
        }
        if (node.type == NodeType::Stars) {
            const auto& s=node.stars;
            if (r.formatVersion < 7) return fail(d,"Stars require recipe version 7");
            if (s.count>200000 || !(s.radius>0 && s.radius<=5) || !validHdrChannel(s.intensity) || !(s.falloff>=0 && s.falloff<=4) ||
                !(s.color>=0 && s.color<=1) || !(s.bandFraction>=0 && s.bandFraction<=1) || !validHdrChannel(s.bandGlow) ||
                !(s.bandWidth>0 && s.bandWidth<=90) || !std::isfinite(s.bandLongitude) || std::abs(s.bandLongitude)>3600 ||
                !std::isfinite(s.bandLatitude) || std::abs(s.bandLatitude)>90)
                return fail(d,"Invalid star field settings");
        }
        if (spatial(node.type)) {
            if (r.formatVersion<8) return fail(d,"Image and spatial nodes require recipe version 8");
            if (const char* problem=spatialProblem(node)) return fail(d,problem);
            if (node.type==NodeType::Remap && node.spatial.exponent!=1 && r.formatVersion<9) return fail(d,"A remap exponent requires recipe version 9");
        }
        if (node.type != NodeType::Paint && !node.strokes.empty()) return fail(d,"Strokes require a paint node");
        if (procedural(node.type) && r.formatVersion<3) return fail(d,"Procedural nodes require recipe version 3");
        if (node.type==NodeType::Perlin) {
            const auto settings=fractalSettings(node.noise);
            if (!Math::Noise::validateFractalSettings(settings)) return fail(d,"Invalid Perlin settings");
            // Reject settings that cannot evaluate the entire canvas safely.
            const auto probe=Math::Noise::evaluateFractal([&](float frequency)->std::optional<float> {
                if (!Math::Noise::PerlinNoise::validCoordinate(node.scale*frequency)) return std::nullopt;
                return 0.0f;
            },settings);
            if (!probe) return fail(d,"Perlin frequency or ridge settings overflow");
        }
        if (node.type==NodeType::Mandelbrot || node.type==NodeType::Julia) {
            const auto& s=node.escape;
            if (!bounded(s.centerReal) || !bounded(s.centerImaginary) || !bounded(s.constantReal) || !bounded(s.constantImaginary) ||
                !std::isfinite(s.width) || s.width<1e-9 || s.width>1e6 || s.iterations<1 || s.iterations>4096)
                return fail(d,"Invalid escape-time settings");
        }
        strokeCount += node.strokes.size();
        for (const auto& s : node.strokes) {
            if (!std::isfinite(s.radius) || s.radius < 0.00025f || s.radius > 1 ||
                !std::isfinite(s.strength) || s.strength < 0 || s.strength > 1 ||
                !std::isfinite(s.hardness) || s.hardness < 0 || s.hardness > 1 || s.samples.empty()) return fail(d,"Invalid brush parameters");
            if (!std::isfinite(s.radiusV) || (s.radiusV != 0 && (s.radiusV < 0.00025f || s.radiusV > 1))) return fail(d,"Invalid brush parameters");
            if ((s.radiusV != 0 || s.wrapU || s.wrapV) && r.formatVersion < 5) return fail(d,"Elliptical or wrapping brushes require recipe version 5");
            for (float v : s.color) if (!std::isfinite(v) || v < 0 || v > 1) return fail(d,"Invalid brush color");
            sampleCount += s.samples.size();
            for (const auto& uv : s.samples) for (float v : uv)
                if (!std::isfinite(v) || v < -1 || v > 2) return fail(d,"Invalid stroke sample");
        }
        if (strokeCount > 10000 || sampleCount > 100000) return fail(d,"Stroke/sample limit exceeded");
        g.inputs[n].assign(i->inputs, r.nodes.size());
    }
    auto out = g.ids.find(r.output);
    if (out == g.ids.end() || !terminal(r.nodes[out->second].type)) return fail(d,"Output must reference a terminal node");
    for (const auto& c : r.connections) {
        auto s = g.ids.find(c.source), t = g.ids.find(c.target);
        if (s == g.ids.end() || t == g.ids.end() || c.input >= g.inputs[t->second].size()) return fail(d,"Unknown node or input socket");
        if (terminal(r.nodes[s->second].type)) return fail(d,"Output is a terminal socket, not a color source");
        auto& slot = g.inputs[t->second][c.input];
        if (slot != r.nodes.size()) return fail(d,"Input has multiple connections");
        slot = s->second;
    }
    std::vector<int> state(r.nodes.size());
    std::function<bool(size_t)> visit = [&](size_t n) {
        if (state[n] == 1) return fail(d,"Graph contains a cycle");
        if (state[n] == 2) return true;
        state[n] = 1;
        for (size_t s : g.inputs[n]) {
            if (s == r.nodes.size()) return fail(d,"Required input is disconnected");
            if (!visit(s)) return false;
        }
        state[n] = 2; g.order.push_back(n); return true;
    };
    for (size_t n=0; n<r.nodes.size(); ++n) if (!visit(n)) return false;
    d.clear(); return true;
}
bool validate(const Recipe& r, std::string& d) { Graph g; return prepare(r,g,d); }
static Color mix(Color a, Color b, float t) {
    for (size_t i=0;i<4;++i) a[i] += (b[i]-a[i])*t;
    return a;
}
static uint32_t hash(uint32_t v) { v ^= v>>16; v *= 0x7feb352du; v ^= v>>15; v *= 0x846ca68bu; return v^(v>>16); }
static Color over(Color base, Color paint, float alpha) {
    float a = alpha + base[3] * (1-alpha);
    Color c{0,0,0,a};
    if (a > 0) for (size_t k=0;k<3;++k) c[k]=(paint[k]*alpha+base[k]*base[3]*(1-alpha))/a;
    return c;
}
template<class F> static void parallelBands(unsigned rows, F work) {
    const unsigned count=rows<64 ? 1u : std::clamp(std::thread::hardware_concurrency(),1u,8u);
    std::vector<std::thread> workers;
    for (unsigned i=1;i<count;++i) workers.emplace_back([&,i]{work(rows*i/count,rows*(i+1)/count);});
    work(0,rows/count);
    for (auto& worker:workers) worker.join();
}
static uint8_t encode(float value,bool rgb) {
    value=std::clamp(value,0.0f,1.0f);
    if (rgb) value=value<=0.0031308f ? value*12.92f : 1.055f*std::pow(value,1.0f/2.4f)-0.055f;
    return static_cast<uint8_t>(std::lround(value*255));
}
static bool rasterPaint(const Node& node, unsigned width, unsigned height, Image& image, std::string& d, const std::atomic_bool* cancel,
    size_t firstStroke=0,bool keep=false,unsigned top=0,unsigned bottom=0) {
    image.width=width; image.height=height;
    if (!keep) image.pixels.assign(size_t(width)*height, Color{0,0,0,0});
    if (!bottom) bottom=height;
    parallelBands(bottom-top,[&](unsigned begin,unsigned end) {
      begin+=top; end+=top;
      for (size_t index=firstStroke;index<node.strokes.size();++index) {
        const auto& s=node.strokes[index];
        const float radiusU=s.radius*width, radiusVPx=(s.radiusV>0 ? s.radiusV : s.radius)*height;
        auto stamp = [&](float u, float v) {
            if (cancel && cancel->load()) return false;
            float cx=u*width, cy=v*height;
            int left=std::max(0,int(std::floor(cx-radiusU))), right=std::min(int(width)-1,int(std::ceil(cx+radiusU)));
            int top=std::max(int(begin),int(std::floor(cy-radiusVPx))), bottom=std::min(int(end)-1,int(std::ceil(cy+radiusVPx)));
            for (int y=top;y<=bottom;++y) {
                if (cancel && cancel->load()) return false;
                for (int x=left;x<=right;++x) {
                    float dx=(x+0.5f-cx)/radiusU, dy=(y+0.5f-cy)/radiusVPx;
                    float distance=std::sqrt(dx*dx+dy*dy);
                    if (distance >= 1) continue;
                    float coverage=distance <= s.hardness ? 1 : (1-distance)/(1-s.hardness);
                    float alpha=coverage*s.strength*s.color[3];
                    auto& pixel=image.pixels[size_t(y)*width+x];
                    if (s.erase) { pixel[3]*=1-alpha; if (pixel[3]==0) pixel={0,0,0,0}; }
                    else pixel=over(pixel,s.color,alpha);
                }
            }
            return true;
        };
        // A wrapping stroke also stamps the copies shifted by one image, so a dab crossing an edge continues on the other side.
        auto dab = [&](float u, float v) {
            for (int shiftV=s.wrapV ? -1 : 0; shiftV<=(s.wrapV ? 1 : 0); ++shiftV)
                for (int shiftU=s.wrapU ? -1 : 0; shiftU<=(s.wrapU ? 1 : 0); ++shiftU)
                    if (!stamp(u+float(shiftU),v+float(shiftV))) return false;
            return true;
        };
        const float step=std::max(std::min(s.radius,s.radiusV>0 ? s.radiusV : s.radius)*0.25f,0.5f/std::max(width,height));
        if (!dab(s.samples.front()[0],s.samples.front()[1])) return;
        // Carry arc length across samples, so adding collinear mouse samples does
        // not increase opacity. The last point is stamped exactly once.
        float until=step;
        auto last=s.samples.front();
        for (size_t i=1;i<s.samples.size();++i) {
            auto from=s.samples[i-1], to=s.samples[i];
            float dx=to[0]-from[0], dy=to[1]-from[1], length=std::sqrt(dx*dx+dy*dy);
            for (float offset=until; offset<=length; offset+=step) {
                float t=offset/length; last={from[0]+dx*t,from[1]+dy*t};
                if (!dab(last[0],last[1])) return;
            }
            if (length >= until) until=step-std::fmod(length-until,step);
            else until-=length;
        }
        auto end=s.samples.back();
        if (std::abs(last[0]-end[0])+std::abs(last[1]-end[1])>1e-6f && !dab(end[0],end[1])) return;
      }
    });
    if (cancel && cancel->load()) return fail(d,"Evaluation cancelled");
    return true;
}
struct Region { unsigned left=0,top=0,right=0,bottom=0; };
constexpr float pi=std::numbers::pi_v<float>;
static std::array<float,3> direction(float longitude,float latitude) {
    const float horizontal=std::cos(latitude);
    return {std::cos(longitude)*horizontal,std::sin(latitude),std::sin(longitude)*horizontal};
}
static float smoothRamp(float low,float high,float value) {
    if (high<=low) return value>=high ? 1.0f : 0.0f;
    const float t=std::clamp((value-low)/(high-low),0.0f,1.0f);
    return t*t*(3-2*t);
}
// The starlight of one node as an image of radiance (alpha: coverage), independent of the node's input.
static bool rasterStars(const Node& node, unsigned width, unsigned height, Image& image, std::string& d, const std::atomic_bool* cancel) {
    const auto& s=node.stars;
    image.width=width; image.height=height;
    image.pixels.assign(size_t(width)*height, Color{0,0,0,0});
    uint32_t state=hash(node.seed+0x51a75u);
    auto random=[&] { state+=0x9e3779b9u; return (float(hash(state)>>8)+0.5f)/16777216.0f; }; // (0,1)
    auto add=[&](Color& pixel, const std::array<float,3>& light, float coverage) {
        for (size_t k=0;k<3;++k) pixel[k]=static_cast<float>(std::min(double(pixel[k])+double(light[k]),double(std::nextafter(rgbeLimit,0.0f))));
        pixel[3]=std::max(pixel[3],std::min(coverage,1.0f));
    };
    const auto pole=direction(s.bandLongitude*(pi/180),s.bandLatitude*(pi/180));
    // Two axes spanning the band's plane.
    const std::array<float,3> helper=std::abs(pole[1])<0.9f ? std::array<float,3>{0,1,0} : std::array<float,3>{1,0,0};
    auto cross=[](const std::array<float,3>& a,const std::array<float,3>& b) {
        return std::array<float,3>{a[1]*b[2]-a[2]*b[1],a[2]*b[0]-a[0]*b[2],a[0]*b[1]-a[1]*b[0]};
    };
    auto unit=[](std::array<float,3> a) {
        const float length=std::sqrt(a[0]*a[0]+a[1]*a[1]+a[2]*a[2]);
        for (auto& v:a) v/=length;
        return a;
    };
    const auto axisA=unit(cross(helper,pole)), axisB=cross(pole,axisA);
    const float bandSigma=s.bandWidth*(pi/180);

    if (s.bandGlow>0) {
        const Math::Noise::PerlinNoise clouds(node.seed+1), dust(node.seed+2);
        auto fbm=[](const Math::Noise::PerlinNoise& noise,const std::array<float,3>& p,float frequency) {
            float sum=0, weight=0.5f;
            for (int octave=0;octave<5;++octave,frequency*=2.1f,weight*=0.55f)
                sum+=weight*noise.sample3D(p[0]*frequency,p[1]*frequency,p[2]*frequency).value_or(0.0f);
            return sum;
        };
        parallelBands(height,[&](unsigned begin,unsigned end) {
            for (unsigned y=begin;y<end;++y) {
                if (cancel && cancel->load()) return;
                const float latitude=(0.5f-(float(y)+0.5f)/height)*pi;
                for (unsigned x=0;x<width;++x) {
                    const auto p=direction(((float(x)+0.5f)/width-0.5f)*(2*pi),latitude);
                    const float off=std::asin(std::clamp(p[0]*pole[0]+p[1]*pole[1]+p[2]*pole[2],-1.0f,1.0f));
                    if (std::abs(off)>4*bandSigma) continue;
                    const float profile=std::exp(-0.5f*off*off/(bandSigma*bandSigma));
                    const float cloud=std::clamp(0.55f+1.4f*fbm(clouds,p,5),0.0f,1.4f);
                    // Dark lanes of dust run along the middle of the band.
                    const float lane=std::exp(-2.5f*off*off/(bandSigma*bandSigma));
                    const float dark=1-0.8f*lane*smoothRamp(-0.02f,0.22f,fbm(dust,p,8));
                    const float light=s.bandGlow*profile*cloud*cloud*dark;
                    add(image.pixels[size_t(y)*width+x],{node.first[0]*light,node.first[1]*light,node.first[2]*light},light);
                }
            }
        });
    }

    const float sigma=s.radius*(pi/180);
    // A star narrower than a pixel is drawn one half pixel wide and dimmer, keeping its total light.
    const float drawn=std::max(sigma,0.5f*pi/height);
    const float dimming=(sigma/drawn)*(sigma/drawn);
    for (unsigned i=0;i<s.count;++i) {
        if ((i&255)==0 && cancel && cancel->load()) return fail(d,"Evaluation cancelled");
        std::array<float,3> star;
        if (random()<s.bandFraction) {
            const float around=random()*2*pi;
            const float off=bandSigma*std::sqrt(-2*std::log(random()))*std::cos(2*pi*random());
            for (size_t k=0;k<3;++k)
                star[k]=(axisA[k]*std::cos(around)+axisB[k]*std::sin(around))*std::cos(off)+pole[k]*std::sin(off);
        } else {
            const float up=random()*2-1, around=random()*2*pi, flat=std::sqrt(std::max(0.0f,1-up*up));
            star={flat*std::cos(around),up,flat*std::sin(around)};
        }
        // Brightness by rank: a few bright stars, many faint ones.
        const float rank=1+random()*float(s.count);
        const float peak=s.intensity*std::pow(rank,-s.falloff)*dimming;
        // Warmth from blue-white (0) over white to orange (1).
        const float warmth=random();
        const std::array<float,3> tint=warmth<0.5f
            ? std::array<float,3>{0.62f+0.76f*warmth,0.74f+0.52f*warmth,1}
            : std::array<float,3>{1,1-0.64f*(warmth-0.5f),1-1.2f*(warmth-0.5f)};
        std::array<float,3> light{};
        for (size_t k=0;k<3;++k) light[k]=node.first[k]*peak*(1+(tint[k]-1)*s.color);

        const float latitude=std::asin(std::clamp(star[1],-1.0f,1.0f)), longitude=std::atan2(star[2],star[0]);
        const float reach=3.5f*drawn;
        const int top=std::max(0,int(std::floor((0.5f-(latitude+reach)/pi)*height)));
        const int bottom=std::min(int(height)-1,int(std::ceil((0.5f-(latitude-reach)/pi)*height)));
        for (int y=top;y<=bottom;++y) {
            const float rowLatitude=(0.5f-(float(y)+0.5f)/height)*pi;
            const float flat=std::cos(rowLatitude);
            // Rows near a pole are squeezed, so the star covers more of their longitude.
            const float spread=reach<pi*flat ? reach/flat : pi;
            const int left=int(std::floor((longitude-spread)/(2*pi)*width+0.5f*width));
            const int columns=std::min(int(width),int(std::ceil(2*spread/(2*pi)*width))+1);
            for (int n=0;n<columns;++n) {
                const unsigned x=unsigned(((left+n)%int(width)+int(width))%int(width));
                const auto p=direction(((float(x)+0.5f)/width-0.5f)*(2*pi),rowLatitude);
                const float dx=p[0]-star[0], dy=p[1]-star[1], dz=p[2]-star[2];
                const float falloff=std::exp(-0.5f*(dx*dx+dy*dy+dz*dz)/(drawn*drawn));
                if (falloff<0.002f) continue;
                add(image.pixels[size_t(y)*width+x],{light[0]*falloff,light[1]*falloff,light[2]*falloff},falloff*std::min(peak,1.0f));
            }
        }
    }
    return true;
}
struct Source { unsigned width=0, height=0; std::vector<Color> pixels; };
static bool loadSource(const Node& node, const std::filesystem::path& base, Source& out, std::string& d) {
    const auto file=base/std::filesystem::path(std::u8string(node.spatial.path.begin(),node.spatial.path.end()));
    const auto image=Graphics::readRgba16(file);
    if (!image) { d="Cannot read image: "+node.spatial.path; return false; }
    if (image->width>8192 || image->height>8192) return fail(d,"Images may be at most 8192 pixels wide and high");
    out.width=unsigned(image->width); out.height=unsigned(image->height);
    out.pixels.resize(size_t(out.width)*out.height);
    const float range=node.spatial.range;
    for (size_t i=0;i<out.pixels.size();++i) for (size_t k=0;k<4;++k) {
        float v=image->pixels[i*4+k]/65535.0f;
        if (k<3 && node.spatial.srgb) v=v<=0.04045f ? v/12.92f : std::pow((v+0.055f)/1.055f,2.4f);
        if (k<3 && range>0) v=(v*2-1)*range;
        out.pixels[i][k]=v;
    }
    return true;
}
static Color sampleSource(const Source& s, float u, float v) {
    const float x=std::clamp(u*s.width-0.5f,0.0f,float(s.width-1)), y=std::clamp(v*s.height-0.5f,0.0f,float(s.height-1));
    const unsigned x0=unsigned(x), y0=unsigned(y), x1=std::min(x0+1,s.width-1), y1=std::min(y0+1,s.height-1);
    const auto at=[&](unsigned a,unsigned b) { return s.pixels[size_t(b)*s.width+a]; };
    return mix(mix(at(x0,y0),at(x1,y0),x-x0),mix(at(x0,y1),at(x1,y1),x-x0),y-y0);
}
// Worley cells over the unit lattice: returns the two nearest distances and a value of the nearest cell.
static void cells(const std::array<float,3>& p, uint32_t seed, float jitter, float& first, float& second, float& value) {
    const int cx=int(std::floor(p[0])), cy=int(std::floor(p[1])), cz=int(std::floor(p[2]));
    first=second=std::numeric_limits<float>::max(); value=0;
    for (int z=cz-1;z<=cz+1;++z) for (int y=cy-1;y<=cy+1;++y) for (int x=cx-1;x<=cx+1;++x) {
        uint32_t h=hash(seed ^ hash(uint32_t(x)) ^ hash(hash(uint32_t(y))+0x9e3779b9u) ^ hash(hash(uint32_t(z))+0x85ebca6bu));
        auto next=[&] { h=hash(h+0x9e3779b9u); return float(h>>8)/16777216.0f; };
        const float dx=x+0.5f+(next()-0.5f)*jitter-p[0], dy=y+0.5f+(next()-0.5f)*jitter-p[1], dz=z+0.5f+(next()-0.5f)*jitter-p[2];
        const float distance=std::sqrt(dx*dx+dy*dy+dz*dz);
        if (distance<first) { second=first; first=distance; value=next(); }
        else if (distance<second) second=distance;
    }
}
static bool evaluateInto(const Recipe& r, Image* image, ByteImage* bytes, bool blueFirst, std::string& d, const std::atomic_bool* cancel,
    const std::vector<Image>* prepared=nullptr,const Region* region=nullptr,std::vector<Image>* retain=nullptr) {
    Graph g; if (!prepare(r,g,d)) return false;
    if (cancel && cancel->load()) return fail(d,"Evaluation cancelled");
    const unsigned width=r.resolution, height=r.imageHeight();
    std::vector<Image> generated;
    if (!prepared) {
        generated.resize(r.nodes.size());
        for (size_t n=0;n<r.nodes.size();++n) if (r.nodes[n].type==NodeType::Paint)
            if (!rasterPaint(r.nodes[n],width,height,generated[n],d,cancel)) return false;
        for (size_t n=0;n<r.nodes.size();++n) if (r.nodes[n].type==NodeType::Stars)
            if (!rasterStars(r.nodes[n],width,height,generated[n],d,cancel)) return false;
        for (size_t n=0;n<r.nodes.size();++n) if (r.nodes[n].type==NodeType::Text)
            if (!rasterText(r.nodes[n],width,height,generated[n],d,cancel)) return false;
    }
    std::vector<std::optional<Math::Noise::PerlinNoise>> noises(r.nodes.size());
    for (size_t n=0;n<r.nodes.size();++n) if (r.nodes[n].type==NodeType::Perlin || r.nodes[n].type==NodeType::Noise3D || r.nodes[n].type==NodeType::Wood) noises[n].emplace(r.nodes[n].seed);
    std::vector<Source> sources(r.nodes.size());
    for (size_t n=0;n<r.nodes.size();++n) if (r.nodes[n].type==NodeType::Image) {
        if (cancel && cancel->load()) return fail(d,"Evaluation cancelled");
        if (!loadSource(r.nodes[n],r.baseDirectory,sources[n],d)) return false;
    }
    std::atomic_bool failed=false;
    const auto& paint=prepared ? *prepared : generated;
    struct Projection {
        float gradientU=1, gradientV=0;
        std::array<float,3> sunDirection{};
        float diskOuter=0, diskInner=0, glowOuter=0;
    };
    std::vector<Projection> projections(r.nodes.size());
    bool spherical=false, wrapU=false;
    for (size_t n=0;n<r.nodes.size();++n) {
        const auto& node=r.nodes[n];
        auto& p=projections[n];
        spherical |= node.type==NodeType::Sun || node.mapping==NoiseMapping::Sphere;
        wrapU |= node.mapping==NoiseMapping::WrapU;
        if (node.type==NodeType::Gradient && node.angle!=0) {
            const float angle=node.angle*(pi/180);
            const float x=std::cos(angle), y=std::sin(angle);
            const float extent=std::abs(x)+std::abs(y);
            p.gradientU=x/extent; p.gradientV=y/extent;
        }
        if (node.type==NodeType::Sun) {
            const auto& s=node.sun;
            p.sunDirection=direction(s.longitude*(pi/180),s.latitude*(pi/180));
            const float radius=s.radius*(pi/180);
            const float halfPixel=0.5f*std::max(2*pi/width,pi/height);
            p.diskOuter=std::cos(std::min(pi,radius+halfPixel));
            p.diskInner=std::cos(std::max(0.0f,radius-halfPixel));
            p.glowOuter=std::cos(std::min(pi,radius+halfPixel+s.glow*(pi/180)));
        }
    }
    if (image) { image->width=width; image->height=height; image->pixels.resize(size_t(width)*height); }
    if (bytes && !region) { bytes->width=width; bytes->height=height; bytes->pixels.resize(size_t(width)*height*4); }
    const size_t output=g.ids.find(r.output)->second;
    const Region area=region ? *region : Region{0,0,width,height};
    parallelBands(area.bottom-area.top,[&](unsigned begin,unsigned end) {
      begin+=area.top; end+=area.top;
      std::vector<Color> values(r.nodes.size());
      for (unsigned y=begin;y<end;++y) {
        if (cancel && cancel->load()) return;
        for (unsigned x=area.left;x<area.right;++x) {
            const float u=(float(x)+0.5f)/width, v=(float(y)+0.5f)/height;
            const float longitude=(u-0.5f)*(2*pi);
            const auto sphere=spherical ? direction(longitude,(0.5f-v)*pi) : std::array<float,3>{};
            const auto cylinder=wrapU ? std::array<float,3>{std::cos(longitude)/(2*pi),v,std::sin(longitude)/(2*pi)}
                                      : std::array<float,3>{};
            for (size_t n : g.order) {
                const auto& node=r.nodes[n]; const auto& in=g.inputs[n]; Color c=node.first;
                switch (node.type) {
                case NodeType::Solid: break;
                case NodeType::Gradient: {
                    const auto& p=projections[n];
                    const float t=node.angle==0 ? u : 0.5f+(u-0.5f)*p.gradientU+(v-0.5f)*p.gradientV;
                    c=mix(node.first,node.second,t); break;
                }
                case NodeType::Checker: c=((uint64_t(x)*node.scale/width+uint64_t(y)*node.scale/height)&1) ? node.second:node.first; break;
                case NodeType::Tiles: {
                    const auto& t=node.tiles;
                    const unsigned rows=t.rows ? t.rows : node.scale;
                    const float down=v*float(rows), row=std::floor(down);
                    const float across=u*float(node.scale)-((int64_t(row)&1) ? t.shift : 0.f);
                    const float column=std::floor(across);
                    // Distances to the nearest border in pixels; the grout is centred on the border.
                    const float cellWidth=float(width)/float(node.scale), cellHeight=float(height)/float(rows);
                    const float fx=across-column, fy=down-row;
                    const float half=t.gap*cellWidth*0.5f;
                    if (std::min(fx,1-fx)*cellWidth<half || std::min(fy,1-fy)*cellHeight<half) { c=t.gapColor; break; }
                    const int64_t wrapped=(int64_t(column)+node.scale)%node.scale;
                    c=((wrapped+int64_t(row))&1) ? node.second:node.first; break;
                }
                case NodeType::Dots: {
                    const auto& s=node.dots;
                    const unsigned rows=s.rows ? s.rows : node.scale;
                    const float cellWidth=float(width)/float(node.scale), cellHeight=float(height)/float(rows);
                    const float across=(u-s.offset[0])*float(node.scale), down=(v-s.offset[1])*float(rows);
                    const int64_t row=int64_t(std::floor(down));
                    const float radius=s.radius*cellWidth;
                    // Dots taller than their cell overlap the rows above and below, so those are measured too.
                    float nearest=std::numeric_limits<float>::max();
                    const int64_t reach=int64_t(std::min(float(rows),std::ceil(radius/cellHeight)))+1;
                    for (int64_t k=row-reach;k<=row+reach;++k) {
                        const float x0=across-((k&1) ? s.shift : 0.f);
                        const float dx=(x0-std::floor(x0)-0.5f)*cellWidth, dy=(down-float(k)-0.5f)*cellHeight;
                        nearest=std::min(nearest,dx*dx+dy*dy);
                    }
                    const float inner=radius-std::max(0.5f,s.softness*radius);
                    c=mix(node.first,node.second,1-smoothRamp(inner,radius+0.5f,std::sqrt(nearest))); break;
                }
                case NodeType::Streaks: {
                    const auto& s=node.streaks;
                    const int64_t count=node.scale;
                    const int64_t column=int64_t(std::floor(u*float(count)));
                    float amount=0;
                    // A streak is at most two columns wide and jitters inside its column.
                    for (int64_t k=column-2;k<=column+2;++k) {
                        const uint32_t key=node.seed ^ hash(uint32_t((k%count+count)%count)+0x9e3779b9u);
                        auto random=[key](uint32_t salt) { return float(hash(key+salt*0x85ebca6bu)>>8)/16777215.0f; };
                        const float centre=(float(k)+random(1))/float(count);
                        const float length=s.length*(0.5f+0.5f*random(2));
                        const float from=s.start+s.spread*random(3);
                        const float below=(v-from)-std::floor(v-from);
                        if (below>=length) continue;
                        const float t=below/length;
                        const float half=s.width*float(width)*(1-s.taper*t)*0.5f;
                        const float cover=1-smoothRamp(half-0.5f,half+0.5f,std::abs(u-centre)*float(width));
                        // The head starts over one pixel, and the streak fades towards its tip.
                        const float head=std::min(1.0f,below*float(height));
                        amount=std::max(amount,cover*head*(1-t)*(0.5f+0.5f*random(4)));
                    }
                    c=mix(node.first,node.second,amount); break;
                }
                case NodeType::Wood: {
                    const auto& w=node.wood;
                    const bool upright=node.angle==90;
                    const float along=upright ? v : u, across=upright ? u : v;
                    const float rings=float(node.scale);
                    // Every noise period is a whole number, so the pattern joins itself at both pairs of edges.
                    const unsigned bands=(node.scale+3)/4;
                    const auto bend=noises[n]->samplePeriodic2D(along*w.waves,across*bands,w.waves,bands);
                    const auto streak=noises[n]->samplePeriodic2D(along*w.waves*2,across*rings*8,(long long)w.waves*2,(long long)node.scale*8);
                    if (!bend || !streak) { failed=true; return; }
                    const float position=across*rings+w.warp*(*bend);
                    const float phase=position-std::floor(position);
                    // Late wood darkens gradually; the step back to early wood is one pixel wide so it does not alias.
                    const float edge=std::min(0.5f,rings/float(upright ? width : height));
                    const float late=std::pow(phase,w.sharpness)*(1-smoothRamp(1-edge,1,phase));
                    c=mix(node.first,node.second,std::clamp(late+w.fibers*(*streak),0.0f,1.0f)); break;
                }
                case NodeType::Stripe: {
                    // `scale` bands across the image width at angle 0; rotated stripes tile seamlessly only for multiples of 90 degrees.
                    const float radians=node.angle*3.14159265358979f/180.0f;
                    const float p=(u*std::cos(radians)+v*std::sin(radians))*float(node.scale);
                    c=(int64_t(std::floor(p))&1) ? node.second:node.first; break;
                }
                case NodeType::Noise: {
                    auto a=uint32_t(uint64_t(x)*node.scale/width), b=uint32_t(uint64_t(y)*node.scale/height);
                    c=mix(node.first,node.second,float(hash(node.seed ^ hash(a) ^ hash(b+0x9e3779b9u))>>8)/16777215.0f); break;
                }
                case NodeType::Perlin: {
                    auto value=Math::Noise::evaluateFractal([&](float f) {
                        if (node.mapping==NoiseMapping::Plane) return noises[n]->sample2D(u*node.scale*f,v*node.scale*f);
                        if (node.mapping==NoiseMapping::Tile) {
                            const long long period=std::llround(double(node.scale)*f);
                            return noises[n]->samplePeriodic2D(u*node.scale*f,v*node.scale*f,period,period);
                        }
                        const auto& xyz=node.mapping==NoiseMapping::Sphere ? sphere : cylinder;
                        return noises[n]->sample3D(xyz[0]*node.scale*f,xyz[1]*node.scale*f,xyz[2]*node.scale*f);
                    },fractalSettings(node.noise));
                    if (!value) { failed=true; return; }
                    float t=*value;
                    if (node.noise.mode<=1) t=0.5f*t+0.5f;
                    c=mix(node.first,node.second,std::clamp(t,0.0f,1.0f)); break;
                }
                case NodeType::Mandelbrot:
                case NodeType::Julia: {
                    const auto& s=node.escape;
                    const double real=s.centerReal+((double(x)+0.5)/width-0.5)*s.width;
                    const double imaginary=s.centerImaginary+(0.5-(double(y)+0.5)/height)*(s.width*(double(height)/width));
                    const bool julia=node.type==NodeType::Julia;
                    const auto value=Math::Fractal::evaluate(julia ? real : 0,julia ? imaginary : 0,
                        julia ? s.constantReal : real,julia ? s.constantImaginary : imaginary,s.iterations,
                        [&] { return !cancel || !cancel->load(); });
                    if (!value) { failed=true; return; }
                    const float t=value->escaped ? float(value->iterations)/s.iterations : 0;
                    c=mix(node.first,node.second,t); break;
                }
                case NodeType::Blend: {
                    auto base=values[in[0]], over=values[in[1]];
                    float alpha=over[3]*std::clamp(values[in[2]][0],0.0f,1.0f), resultAlpha=alpha+base[3]*(1-alpha);
                    c={0,0,0,resultAlpha};
                    if (resultAlpha>0) for (size_t k=0;k<3;++k) c[k]=(over[k]*alpha+base[k]*base[3]*(1-alpha))/resultAlpha;
                    break;
                }
                // The coverage of a paint node is in its alpha (its colour is not darkened), that of an opaque pattern in its red.
                case NodeType::Stencil: c=mix(node.first,node.second,std::clamp(values[in[0]][0]*values[in[0]][3],0.0f,1.0f)); break;
                case NodeType::BaseColor: c=values[in[0]]; break;
                case NodeType::HeightOutput: case NodeType::OcclusionOutput:
                case NodeType::RoughnessOutput: case NodeType::MetallicOutput:
                    c={values[in[0]][0],values[in[0]][0],values[in[0]][0],1}; break;
                case NodeType::Paint: c=paint[n].pixels[size_t(y)*width+x]; break;
                case NodeType::Text: {
                    // Premultiplied, so that letters over a transparent background keep their colour at the edges.
                    const float t=paint[n].pixels[size_t(y)*width+x][0];
                    const float a=node.first[3]*(1-t)+node.second[3]*t;
                    c=mix(node.first,node.second,t);
                    if (a>0) for (size_t k=0;k<3;++k) c[k]=(node.first[k]*node.first[3]*(1-t)+node.second[k]*node.second[3]*t)/a;
                    c[3]=a; break;
                }
                case NodeType::Stars: {
                    const auto& light=paint[n].pixels[size_t(y)*width+x];
                    c=values[in[0]];
                    for (size_t k=0;k<3;++k)
                        c[k]=static_cast<float>(std::min(double(c[k])+double(light[k]),double(std::nextafter(rgbeLimit,0.0f))));
                    c[3]=std::max(c[3],light[3]);
                    break;
                }
                case NodeType::Sun: {
                    const auto& p=projections[n];
                    const float cosine=sphere[0]*p.sunDirection[0]+sphere[1]*p.sunDirection[1]+sphere[2]*p.sunDirection[2];
                    const float disk=smoothRamp(p.diskOuter,p.diskInner,cosine);
                    const float glow=node.sun.glow>0 ? smoothRamp(p.glowOuter,p.diskOuter,cosine) : 0;
                    const float coverage=disk+(1-disk)*0.15f*glow;
                    c=values[in[0]];
                    for (size_t k=0;k<3;++k) {
                        const double radiance=double(c[k])+double(node.first[k])*node.sun.intensity*coverage;
                        c[k]=static_cast<float>(std::min(radiance,double(std::nextafter(rgbeLimit,0.0f))));
                    }
                    c[3]=std::max(c[3],coverage);
                    break;
                }
                case NodeType::Image: c=sampleSource(sources[n],u,v); break;
                case NodeType::Noise3D: {
                    const auto& p=values[in[0]];
                    const float frequency=node.spatial.frequency;
                    auto value=Math::Noise::evaluateFractal([&](float f) {
                        return noises[n]->sample3D(p[0]*frequency*f,p[1]*frequency*f,p[2]*frequency*f);
                    },fractalSettings(node.noise));
                    if (!value) { failed=true; return; }
                    float t=*value;
                    if (node.noise.mode<=1) t=0.5f*t+0.5f;
                    c=mix(node.first,node.second,std::clamp(t,0.0f,1.0f)); break;
                }
                case NodeType::Cells3D: {
                    const auto& s=node.spatial;
                    const auto& p=values[in[0]];
                    float nearest, next, value;
                    cells({p[0]*s.frequency,p[1]*s.frequency,p[2]*s.frequency},node.seed,s.jitter,nearest,next,value);
                    const float t=s.cellMode==0 ? nearest : s.cellMode==1 ? next-nearest : value;
                    c=mix(node.first,node.second,std::clamp(t,0.0f,1.0f)); break;
                }
                case NodeType::Remap: {
                    const auto& s=node.spatial;
                    float t=std::clamp((values[in[0]][s.channel]-s.low)/(s.high-s.low),0.0f,1.0f);
                    if (s.smooth) t=t*t*(3-2*t);
                    if (s.exponent!=1) t=std::pow(t,s.exponent);
                    c=mix(node.first,node.second,t); break;
                }
                case NodeType::Ramp: {
                    const auto& s=node.spatial;
                    const float t=values[in[0]][s.channel];
                    size_t i=0;
                    while (i+2<s.stops.size() && t>s.stops[i+1].position) ++i;
                    const float span=s.stops[i+1].position-s.stops[i].position;
                    c=mix(s.stops[i].color,s.stops[i+1].color,std::clamp((t-s.stops[i].position)/span,0.0f,1.0f)); break;
                }
                case NodeType::Ellipsoid: {
                    const auto& s=node.spatial;
                    auto p=values[in[0]];
                    auto center=s.center;
                    if (s.mirrorZ) { p[2]=std::abs(p[2]); center[2]=std::abs(center[2]); }
                    float sum=0;
                    for (size_t k=0;k<3;++k) { const float q=(p[k]-center[k])/s.radius[k]; sum+=q*q; }
                    // 1 inside, 0 outside: the first colour is the outside.
                    c=mix(node.first,node.second,1-smoothRamp(1-s.softness*0.5f,1+s.softness*0.5f,std::sqrt(sum))); break;
                }
                }
                values[n]=c;
            }
            const size_t at=size_t(y)*width+x;
            const auto color=values[output];
            if (image) image->pixels[at]=color;
            else {
                auto* pixel=bytes->pixels.data()+at*4;
                pixel[0]=encode(color[blueFirst ? 2:0],true); pixel[1]=encode(color[1],true);
                pixel[2]=encode(color[blueFirst ? 0:2],true); pixel[3]=encode(color[3],false);
            }
        }
      }
    });
    if (cancel && cancel->load()) return fail(d,"Evaluation cancelled");
    if (failed) return fail(d,"Procedural evaluation failed");
    if (retain) *retain=std::move(generated);
    d.clear(); return true;
}
bool evaluate(const Recipe& r, Image& destination, std::string& d, const std::atomic_bool* cancel) {
    Image image;
    if (!evaluateInto(r,&image,nullptr,false,d,cancel)) return false;
    destination=std::move(image); d.clear(); return true;
}
bool evaluateSrgb8(const Recipe& r, ByteImage& destination, std::string& d, bool blueFirst, const std::atomic_bool* cancel) {
    ByteImage image;
    if (!evaluateInto(r,nullptr,&image,blueFirst,d,cancel)) return false;
    destination=std::move(image); d.clear(); return true;
}
struct PreviewEvaluator::State { Recipe recipe; std::vector<Image> paint; ByteImage bytes; };
PreviewEvaluator::PreviewEvaluator()=default;
PreviewEvaluator::~PreviewEvaluator()=default;
static bool sameStroke(const Stroke& a,const Stroke& b) {
    return a.color==b.color && a.radius==b.radius && a.strength==b.strength && a.hardness==b.hardness && a.erase==b.erase && a.radiusV==b.radiusV && a.wrapU==b.wrapU && a.wrapV==b.wrapV && a.samples==b.samples;
}
static bool appendOnly(const Recipe& a,const Recipe& b) {
    if (a.formatVersion!=b.formatVersion || a.evaluatorVersion!=b.evaluatorVersion || a.resolution!=b.resolution || a.imageHeight()!=b.imageHeight() || a.output!=b.output || a.baseDirectory!=b.baseDirectory ||
        a.nodes.size()!=b.nodes.size() || a.connections.size()!=b.connections.size()) return false;
    for (size_t i=0;i<a.connections.size();++i) {
        const auto& x=a.connections[i]; const auto& y=b.connections[i];
        if (x.source!=y.source || x.target!=y.target || x.input!=y.input) return false;
    }
    for (size_t i=0;i<a.nodes.size();++i) {
        const auto& x=a.nodes[i]; const auto& y=b.nodes[i];
        if (x.id!=y.id || x.type!=y.type || x.first!=y.first || x.second!=y.second || x.seed!=y.seed || x.scale!=y.scale || x.angle!=y.angle ||
            x.mapping!=y.mapping || x.sun!=y.sun || x.stars!=y.stars || x.noise!=y.noise || x.escape!=y.escape || x.spatial!=y.spatial || x.tiles!=y.tiles || x.wood!=y.wood || x.text!=y.text || x.dots!=y.dots || x.streaks!=y.streaks || x.strokes.size()>y.strokes.size()) return false;
        for (size_t k=0;k<x.strokes.size();++k) if (!sameStroke(x.strokes[k],y.strokes[k])) return false;
    }
    return true;
}
static Region strokeBounds(const Node& node,size_t first,unsigned width,unsigned height) {
    float left=1,top=1,right=0,bottom=0;
    for (size_t i=first;i<node.strokes.size();++i) {
        const auto& s=node.strokes[i];
        const float radiusV=s.radiusV>0 ? s.radiusV : s.radius;
        for (const auto& uv:s.samples) {
            left=std::min(left,uv[0]-s.radius); right=std::max(right,uv[0]+s.radius);
            top=std::min(top,uv[1]-radiusV); bottom=std::max(bottom,uv[1]+radiusV);
        }
        if (s.wrapU) { left=0; right=1; }   // the wrapped copies may land anywhere along the axis
        if (s.wrapV) { top=0; bottom=1; }
    }
    auto lower=[](float v,unsigned extent){return unsigned(std::clamp(std::floor(v*extent),0.0f,float(extent)));};
    auto upper=[](float v,unsigned extent){return unsigned(std::clamp(std::ceil(v*extent)+1,0.0f,float(extent)));};
    return {lower(left,width),lower(top,height),upper(right,width),upper(bottom,height)};
}
bool PreviewEvaluator::evaluate(const Recipe& recipe,ByteImage& destination,std::string& d,const std::atomic_bool* cancel) {
    if (!validate(recipe,d)) return false;
    if (cancel && cancel->load()) return fail(d,"Evaluation cancelled");
    if (state_ && appendOnly(state_->recipe,recipe)) {
        struct Backup { size_t node; Region area; std::vector<Color> pixels; };
        std::vector<Backup> backups;
        Region dirty{recipe.resolution,recipe.imageHeight(),0,0};
        for (size_t n=0;n<recipe.nodes.size();++n) {
            const size_t first=state_->recipe.nodes[n].strokes.size();
            if (first==recipe.nodes[n].strokes.size()) continue;
            const auto area=strokeBounds(recipe.nodes[n],first,recipe.resolution,recipe.imageHeight());
            if (area.left>=area.right || area.top>=area.bottom) continue;
            Backup backup{n,area,{}};
            const size_t width=area.right-area.left;
            backup.pixels.reserve(width*(area.bottom-area.top));
            for (unsigned y=area.top;y<area.bottom;++y) {
                const auto* row=state_->paint[n].pixels.data()+size_t(y)*recipe.resolution+area.left;
                backup.pixels.insert(backup.pixels.end(),row,row+width);
            }
            backups.push_back(std::move(backup));
            dirty.left=std::min(dirty.left,area.left); dirty.top=std::min(dirty.top,area.top);
            dirty.right=std::max(dirty.right,area.right); dirty.bottom=std::max(dirty.bottom,area.bottom);
        }
        const bool changed=dirty.left<dirty.right && dirty.top<dirty.bottom;
        std::vector<uint8_t> oldBytes;
        const size_t rowBytes=changed ? size_t(dirty.right-dirty.left)*4 : 0;
        if (changed) {
            oldBytes.reserve(rowBytes*(dirty.bottom-dirty.top));
            for (unsigned y=dirty.top;y<dirty.bottom;++y) {
                const auto* row=state_->bytes.pixels.data()+(size_t(y)*recipe.resolution+dirty.left)*4;
                oldBytes.insert(oldBytes.end(),row,row+rowBytes);
            }
        }
        auto restore=[&] {
            for (const auto& backup:backups) {
                const size_t width=backup.area.right-backup.area.left;
                for (unsigned y=backup.area.top;y<backup.area.bottom;++y)
                    std::copy_n(backup.pixels.data()+size_t(y-backup.area.top)*width,width,
                        state_->paint[backup.node].pixels.data()+size_t(y)*recipe.resolution+backup.area.left);
            }
            if (changed) for (unsigned y=dirty.top;y<dirty.bottom;++y)
                std::copy_n(oldBytes.data()+size_t(y-dirty.top)*rowBytes,rowBytes,
                    state_->bytes.pixels.data()+(size_t(y)*recipe.resolution+dirty.left)*4);
        };
        for (const auto& backup:backups) {
            const size_t first=state_->recipe.nodes[backup.node].strokes.size();
            if (!rasterPaint(recipe.nodes[backup.node],recipe.resolution,recipe.imageHeight(),state_->paint[backup.node],d,cancel,first,true,backup.area.top,backup.area.bottom)) { restore(); return false; }
        }
        if (changed && !evaluateInto(recipe,nullptr,&state_->bytes,true,d,cancel,&state_->paint,&dirty)) { restore(); return false; }
        ByteImage result=state_->bytes;
        if (cancel && cancel->load()) { restore(); return fail(d,"Evaluation cancelled"); }
        state_->recipe=recipe; destination=std::move(result); d.clear(); return true;
    }
    auto next=std::make_unique<State>();
    if (!evaluateInto(recipe,nullptr,&next->bytes,true,d,cancel,nullptr,nullptr,&next->paint)) return false;
    if (cancel && cancel->load()) return fail(d,"Evaluation cancelled");
    next->recipe=recipe;
    destination=next->bytes;
    state_=std::move(next); d.clear(); return true;
}
bool serialize(const Recipe& r, std::string& result, std::string& d) {
    if (!validate(r,d)) return false;
    Json j={{"format_version",r.formatVersion},{"evaluator_version",r.evaluatorVersion},{"output",r.output},
        {"nodes",Json::array()},{"connections",Json::array()},{"external_dependencies",Json::array()}};
    if (r.formatVersion>=6) {
        j["width"]=r.resolution; j["height"]=r.imageHeight();
    } else j["resolution"]=r.resolution;
    auto nodes=r.nodes; std::sort(nodes.begin(),nodes.end(),[](const Node& a,const Node& b){return a.id<b.id;});
    for (const auto& n:nodes) {
        Json v={{"id",n.id},{"type",info(n.type)->name},{"first",n.first},{"second",n.second},
            {"seed",n.seed},{"scale",n.scale},{"position",{n.x,n.y}}};
        if (n.type==NodeType::Stripe) v["angle"]=n.angle;
        if (n.type==NodeType::Gradient && n.angle!=0) v["angle"]=n.angle;
        if (n.type==NodeType::Wood) {
            if (n.angle!=0) v["angle"]=n.angle;
            const auto& s=n.wood;
            v["wood"]={{"waves",s.waves},{"warp",s.warp},{"sharpness",s.sharpness},{"fibers",s.fibers}};
        }
        if (n.type==NodeType::Text) {
            const auto& s=n.text;
            v["text"]={{"text",s.text},{"font",s.font},{"size",s.size},{"center",s.center},{"align",s.align},{"line_spacing",s.lineSpacing}};
        }
        if (n.mapping!=NoiseMapping::Plane) v["mapping"]=static_cast<unsigned>(n.mapping);
        if (n.type==NodeType::Tiles) {
            const auto& s=n.tiles;
            v["tiles"]={{"rows",s.rows},{"gap",s.gap},{"gap_color",s.gapColor},{"shift",s.shift}};
        }
        if (n.type==NodeType::Dots) {
            const auto& s=n.dots;
            v["dots"]={{"rows",s.rows},{"radius",s.radius},{"softness",s.softness},{"shift",s.shift},{"offset",s.offset}};
        }
        if (n.type==NodeType::Streaks) {
            const auto& s=n.streaks;
            v["streaks"]={{"length",s.length},{"width",s.width},{"taper",s.taper},{"start",s.start},{"spread",s.spread}};
        }
        if (n.type==NodeType::Sun) {
            const auto& s=n.sun;
            v["sun"]={{"longitude",s.longitude},{"latitude",s.latitude},{"radius",s.radius},{"glow",s.glow},{"intensity",s.intensity}};
        }
        if (n.type==NodeType::Stars) {
            const auto& s=n.stars;
            v["stars"]={{"count",s.count},{"radius",s.radius},{"intensity",s.intensity},{"falloff",s.falloff},{"color",s.color},
                {"band_fraction",s.bandFraction},{"band_glow",s.bandGlow},{"band_width",s.bandWidth},
                {"band_longitude",s.bandLongitude},{"band_latitude",s.bandLatitude}};
        }
        if (n.type==NodeType::Perlin) {
            const auto& s=n.noise;
            v["noise"]={{"mode",s.mode},{"octaves",s.octaves},{"lacunarity",s.lacunarity},{"gain",s.gain},
                {"ridge_offset",s.ridgeOffset},{"ridge_feedback",s.ridgeFeedback}};
        }
        if (n.type==NodeType::Mandelbrot || n.type==NodeType::Julia) {
            const auto& s=n.escape;
            v["escape"]={{"center_real",s.centerReal},{"center_imaginary",s.centerImaginary},{"width",s.width},{"iterations",s.iterations},
                {"constant_real",s.constantReal},{"constant_imaginary",s.constantImaginary}};
        }
        if (spatial(n.type)) {
            const auto& s=n.spatial;
            auto& out=v[info(n.type)->name];
            switch (n.type) {
            case NodeType::Image: out={{"path",s.path},{"range",s.range},{"srgb",s.srgb}}; break;
            case NodeType::Noise3D: {
                const auto& f=n.noise;
                out={{"frequency",s.frequency},{"mode",f.mode},{"octaves",f.octaves},{"lacunarity",f.lacunarity},{"gain",f.gain},
                    {"ridge_offset",f.ridgeOffset},{"ridge_feedback",f.ridgeFeedback}};
                break;
            }
            case NodeType::Cells3D: out={{"frequency",s.frequency},{"mode",s.cellMode},{"jitter",s.jitter}}; break;
            case NodeType::Remap:
                out={{"channel",s.channel},{"low",s.low},{"high",s.high},{"smooth",s.smooth}};
                if (s.exponent!=1) out["exponent"]=s.exponent;
                break;
            case NodeType::Ramp: {
                out={{"channel",s.channel},{"stops",Json::array()}};
                for (const auto& stop:s.stops) out["stops"].push_back({{"position",stop.position},{"color",stop.color}});
                break;
            }
            default: out={{"center",s.center},{"radius",s.radius},{"softness",s.softness},{"mirror_z",s.mirrorZ}}; break;
            }
        }
        if (n.type==NodeType::Paint) {
            v["strokes"]=Json::array();
            for (const auto& s:n.strokes) v["strokes"].push_back({{"color",s.color},{"radius",s.radius},{"strength",s.strength},
                {"hardness",s.hardness},{"erase",s.erase},{"samples",s.samples}});
            // Written only when used, so recipes without them keep their exact bytes.
            for (size_t k=0;k<n.strokes.size();++k) {
                const auto& s=n.strokes[k]; auto& out=v["strokes"][k];
                if (s.radiusV!=0) out["radius_v"]=s.radiusV;
                if (s.wrapU) out["wrap_u"]=true;
                if (s.wrapV) out["wrap_v"]=true;
            }
        }
        j["nodes"].push_back(std::move(v));
    }
    auto edges=r.connections; std::sort(edges.begin(),edges.end(),[](const Connection& a,const Connection& b){return std::tie(a.target,a.input,a.source)<std::tie(b.target,b.input,b.source);});
    for (const auto& c:edges) j["connections"].push_back({{"source",c.source},{"target",c.target},{"input",c.input}});
    result=j.dump(2)+'\n'; d.clear(); return true;
}
bool deserialize(const std::string& text, Recipe& destination, std::string& d) {
    auto j=Json::parse(text,nullptr,false);
    if (j.is_discarded()) return fail(d,"Invalid JSON");
    // nlohmann conversions are confined to this external-library boundary.
    std::string nodeId;   // the node being read, named in the diagnostic
    try {
        Recipe r;
        r.formatVersion=integer(j.at("format_version")); r.evaluatorVersion=integer(j.at("evaluator_version"));
        if (r.formatVersion>=6) {
            if (j.contains("resolution") || !j.contains("width") || !j.contains("height"))
                return fail(d,"Version 6 and later requires width and height in place of resolution");
            r.resolution=integer(j.at("width")); r.height=integer(j.at("height"));
            if (!r.height) return fail(d,"Version 6 and later requires width and height in place of resolution");
        } else {
            if (j.contains("width") || j.contains("height")) return fail(d,"Width and height require recipe version 6 or later (format_version and evaluator_version)");
            r.resolution=integer(j.at("resolution"));
        }
        r.output=j.at("output").get<std::string>();
        if (!j.at("nodes").is_array() || !j.at("connections").is_array() || !j.at("external_dependencies").is_array() || !j.at("external_dependencies").empty()) return fail(d,"Unsupported recipe structure/dependencies");
        for (const auto& v:j.at("nodes")) {
            nodeId.clear();
            Node n; n.id=v.at("id").get<std::string>(); nodeId=n.id; auto name=v.at("type").get<std::string>();
            auto it=std::find_if(catalog().begin(),catalog().end(),[&](const NodeInfo& i){return name==i.name;});
            if (it==catalog().end()) return fail(d,"Unknown node type");
            n.type=it->type;
            if (v.at("first").size()!=4 || v.at("second").size()!=4 || v.at("position").size()!=2) return fail(d,"Invalid parameter dimensions");
            n.first=v.at("first").get<Color>(); n.second=v.at("second").get<Color>();
            if (!v.at("seed").is_number_unsigned() && (!v.at("seed").is_number_integer() || v.at("seed").get<int64_t>()<0)) return fail(d,"Invalid seed");
            if (v.at("seed").get<uint64_t>()>UINT32_MAX) return fail(d,"Invalid seed");
            n.seed=integer(v.at("seed")); n.scale=integer(v.at("scale"));
            n.x=v.at("position").at(0).get<float>(); n.y=v.at("position").at(1).get<float>();
            n.angle=v.value("angle",0.0f);
            if (v.contains("mapping")) n.mapping=static_cast<NoiseMapping>(integer(v.at("mapping")));
            if (n.type==NodeType::Tiles) {
                const auto& s=v.at("tiles");
                if (s.at("gap_color").size()!=4) return fail(d,"Invalid parameter dimensions");
                n.tiles={integer(s.at("rows")),s.at("gap").get<float>(),s.at("gap_color").get<Color>(),s.at("shift").get<float>()};
            }
            if (n.type==NodeType::Text) {
                const auto& s=v.at("text");
                if (s.at("center").size()!=2) return fail(d,"Invalid parameter dimensions");
                n.text={s.at("text").get<std::string>(),s.at("font").get<std::string>(),s.at("size").get<float>(),
                    s.at("center").get<std::array<float,2>>(),integer(s.at("align")),s.at("line_spacing").get<float>()};
            }
            if (n.type==NodeType::Dots) {
                const auto& s=v.at("dots");
                if (s.at("offset").size()!=2) return fail(d,"Invalid parameter dimensions");
                n.dots={integer(s.at("rows")),s.at("radius").get<float>(),s.at("softness").get<float>(),s.at("shift").get<float>(),
                    s.at("offset").get<std::array<float,2>>()};
            }
            if (n.type==NodeType::Streaks) {
                const auto& s=v.at("streaks");
                n.streaks={s.at("length").get<float>(),s.at("width").get<float>(),s.at("taper").get<float>(),
                    s.at("start").get<float>(),s.at("spread").get<float>()};
            }
            if (n.type==NodeType::Wood) {
                const auto& s=v.at("wood");
                n.wood={integer(s.at("waves")),s.at("warp").get<float>(),s.at("sharpness").get<float>(),s.at("fibers").get<float>()};
            }
            if (n.type==NodeType::Sun) {
                const auto& s=v.at("sun");
                n.sun={s.at("longitude").get<float>(),s.at("latitude").get<float>(),s.at("radius").get<float>(),
                    s.at("glow").get<float>(),s.at("intensity").get<float>()};
            }
            if (n.type==NodeType::Stars) {
                const auto& s=v.at("stars");
                n.stars={integer(s.at("count")),s.at("radius").get<float>(),s.at("intensity").get<float>(),s.at("falloff").get<float>(),
                    s.at("color").get<float>(),s.at("band_fraction").get<float>(),s.at("band_glow").get<float>(),s.at("band_width").get<float>(),
                    s.at("band_longitude").get<float>(),s.at("band_latitude").get<float>()};
            }
            if (n.type==NodeType::Perlin) {
                const auto& s=v.at("noise");
                n.noise={integer(s.at("mode")),integer(s.at("octaves")),s.at("lacunarity").get<float>(),s.at("gain").get<float>(),
                    s.at("ridge_offset").get<float>(),s.at("ridge_feedback").get<float>()};
            }
            if (n.type==NodeType::Mandelbrot || n.type==NodeType::Julia) {
                const auto& s=v.at("escape");
                n.escape={s.at("center_real").get<double>(),s.at("center_imaginary").get<double>(),s.at("width").get<double>(),
                    integer(s.at("iterations")),s.at("constant_real").get<double>(),s.at("constant_imaginary").get<double>()};
            }
            if (spatial(n.type)) {
                const auto& in=v.at(name);
                auto& s=n.spatial;
                switch (n.type) {
                case NodeType::Image:
                    s.path=in.at("path").get<std::string>(); s.range=in.at("range").get<float>(); s.srgb=in.at("srgb").get<bool>(); break;
                case NodeType::Noise3D:
                    s.frequency=in.at("frequency").get<float>();
                    n.noise={integer(in.at("mode")),integer(in.at("octaves")),in.at("lacunarity").get<float>(),in.at("gain").get<float>(),
                        in.at("ridge_offset").get<float>(),in.at("ridge_feedback").get<float>()};
                    break;
                case NodeType::Cells3D:
                    s.frequency=in.at("frequency").get<float>(); s.cellMode=integer(in.at("mode")); s.jitter=in.at("jitter").get<float>(); break;
                case NodeType::Remap:
                    s.channel=integer(in.at("channel")); s.low=in.at("low").get<float>(); s.high=in.at("high").get<float>();
                    s.smooth=in.at("smooth").get<bool>(); s.exponent=in.value("exponent",1.0f); break;
                case NodeType::Ramp:
                    s.channel=integer(in.at("channel"));
                    if (!in.at("stops").is_array() || in.at("stops").size()>16) return fail(d,"A ramp needs 2..16 stops");
                    for (const auto& stop:in.at("stops")) s.stops.push_back({stop.at("position").get<float>(),stop.at("color").get<Color>()});
                    break;
                default:
                    s.center=in.at("center").get<std::array<float,3>>(); s.radius=in.at("radius").get<std::array<float,3>>();
                    s.softness=in.at("softness").get<float>(); s.mirrorZ=in.at("mirror_z").get<bool>(); break;
                }
            }
            if (v.contains("strokes")) {
                if (!v.at("strokes").is_array()) return fail(d,"Invalid strokes");
                for (const auto& item:v.at("strokes")) {
                    Stroke s; s.color=item.at("color").get<Color>(); s.radius=item.at("radius").get<float>();
                    s.strength=item.at("strength").get<float>(); s.hardness=item.at("hardness").get<float>(); s.erase=item.at("erase").get<bool>();
                    s.samples=item.at("samples").get<std::vector<std::array<float,2>>>();
                    s.radiusV=item.value("radius_v",0.0f); s.wrapU=item.value("wrap_u",false); s.wrapV=item.value("wrap_v",false);
                    n.strokes.push_back(std::move(s));
                }
            }
            r.nodes.push_back(std::move(n));
        }
        nodeId.clear();
        for (const auto& c:j.at("connections")) r.connections.push_back({c.at("source").get<std::string>(),c.at("target").get<std::string>(),integer(c.at("input"))});
        if (!validate(r,d)) return false;
        destination=std::move(r); d.clear(); return true;
    } catch (const Json::exception& e) {
        // The library's text names the missing key or the expected type.
        d = "Invalid recipe field type or missing field" + (nodeId.empty() ? std::string() : " in node '" + nodeId + "'") + ": " + e.what();
        return false;
    }
}
bool save(const std::filesystem::path& path, const Recipe& r, std::string& d) {
    std::string text; if (!serialize(r,text,d)) return false;
    auto temp=path; temp += ".tmp";
    { std::ofstream f(temp,std::ios::binary|std::ios::trunc); if (!f) return fail(d,"Cannot open temporary recipe");
      f.write(text.data(),std::streamsize(text.size())); f.close(); if (!f) return fail(d,"Cannot write recipe"); }
#ifdef _WIN32
    bool ok=MoveFileExW(temp.c_str(),path.c_str(),MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH)!=0;
#else
    std::error_code ec; std::filesystem::rename(temp,path,ec); bool ok=!ec;
#endif
    if (!ok) { std::error_code ignored; std::filesystem::remove(temp,ignored); return fail(d,"Cannot replace recipe"); }
    d.clear(); return true;
}
bool load(const std::filesystem::path& path, Recipe& r, std::string& d) {
    std::ifstream f(path,std::ios::binary); if (!f) return fail(d,"Cannot open recipe");
    std::ostringstream text; text<<f.rdbuf(); if (f.bad()) return fail(d,"Cannot read recipe");
    if (!deserialize(text.str(),r,d)) return false;
    r.baseDirectory=path.parent_path();
    return true;
}
bool writePng(const std::filesystem::path& path, const Image& image, std::string& d) {
    if (!image.width || image.width>4096 || !image.height || image.height>4096 || image.pixels.size()!=size_t(image.width)*image.height) return fail(d,"Invalid image");
    std::vector<unsigned char> bytes; bytes.reserve(image.pixels.size()*4);
    for (auto c:image.pixels) for (size_t k=0;k<4;++k) {
        if (!std::isfinite(c[k])) return fail(d,"Non-finite image color");
        bytes.push_back(encode(c[k],k<3));
    }
    std::ofstream f(path,std::ios::binary); if (!f) return fail(d,"Cannot open PNG");
    const bool ok=Graphics::writePngRgba8(f, bytes, static_cast<int>(image.width), static_cast<int>(image.height));
    f.close(); if (!ok || !f) return fail(d,"Cannot write PNG"); d.clear(); return true;
}
bool writeHdr(const std::filesystem::path& path, const Image& image, std::string& d) {
    if (!image.width || image.width>4096 || !image.height || image.height>4096 || image.pixels.size()!=size_t(image.width)*image.height)
        return fail(d,"Invalid image");
    std::vector<float> rgb;
    rgb.reserve(image.pixels.size()*3);
    for (const auto& color : image.pixels) {
        for (size_t k=0;k<3;++k) {
            if (!validHdrChannel(color[k])) return fail(d,"Image RGB is outside the HDR range");
            rgb.push_back(color[k]);
        }
    }
    std::ofstream output(path,std::ios::binary);
    if (!output) return fail(d,"Cannot open HDR");
    const bool ok=Graphics::writeHdrRgb32f(output,rgb,static_cast<int>(image.width),static_cast<int>(image.height));
    output.close();
    if (!ok || !output) return fail(d,"Cannot write HDR");
    d.clear();
    return true;
}
Recipe example() {
    Recipe r; r.resolution=512;
    Node checker; checker.id="pattern"; checker.type=NodeType::Checker; checker.first={0.03f,0.1f,0.3f,1}; checker.second={0.8f,0.5f,0.1f,1};
    Node out; out.id="base"; out.type=NodeType::BaseColor;
    r.nodes={checker,out}; r.connections={{"pattern","base",0}}; r.output="base"; return r;
}
}
