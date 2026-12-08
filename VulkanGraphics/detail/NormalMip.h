#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <vector>

namespace Phantom::VKG::detail {
struct NormalMipLevel { uint32_t width, height; std::vector<uint8_t> pixels; };

// Preserve the authored base image. Downsample normalized source vectors in linear space;
// retain unnormalized means between levels so cancellation is not lost by renormalization.
// Area weights include odd-size border texels. A cancelling footprint becomes +Z.
inline bool buildNormalMipChain(const uint8_t* pixels, uint32_t width, uint32_t height,
                                std::vector<NormalMipLevel>& output) {
    if (!pixels || !width || !height || uint64_t(width)*height > std::numeric_limits<size_t>::max()/4) return false;
    const size_t count=size_t(width)*height;
    std::vector<NormalMipLevel> levels;
    levels.push_back({width,height,std::vector<uint8_t>(pixels,pixels+count*4)});
    using Vector=std::array<double,3>;
    auto unit=[](Vector v) {
        const double length=std::sqrt(v[0]*v[0]+v[1]*v[1]+v[2]*v[2]);
        if (length<1e-12) return Vector{0,0,1};
        for(auto& c:v) c/=length;
        return v;
    };
    std::vector<Vector> previous(count);
    for(size_t i=0;i<count;++i)
        previous[i]=unit({pixels[i*4]/127.5-1,pixels[i*4+1]/127.5-1,pixels[i*4+2]/127.5-1});
    while(width>1 || height>1) {
        const uint32_t nextW=std::max(width/2,1u),nextH=std::max(height/2,1u);
        NormalMipLevel level{nextW,nextH,std::vector<uint8_t>(size_t(nextW)*nextH*4)};
        std::vector<Vector> next(size_t(nextW)*nextH);
        for(uint32_t y=0;y<nextH;++y) for(uint32_t x=0;x<nextW;++x) {
            const double left=double(x)*width/nextW,right=double(x+1)*width/nextW;
            const double top=double(y)*height/nextH,bottom=double(y+1)*height/nextH;
            Vector sum{};
            for(uint32_t sy=uint32_t(top);sy<std::min(uint32_t(std::ceil(bottom)),height);++sy)
                for(uint32_t sx=uint32_t(left);sx<std::min(uint32_t(std::ceil(right)),width);++sx) {
                    const double weight=(std::min(right,double(sx+1))-std::max(left,double(sx))) *
                        (std::min(bottom,double(sy+1))-std::max(top,double(sy)));
                    for(size_t c=0;c<3;++c) sum[c]+=previous[size_t(sy)*width+sx][c]*weight;
                }
            for(auto& c:sum) c/=(right-left)*(bottom-top);
            const size_t index=size_t(y)*nextW+x; next[index]=sum;
            const auto normal=unit(sum);
            for(size_t c=0;c<3;++c)
                level.pixels[index*4+c]=uint8_t(std::lround(std::clamp(normal[c]*.5+.5,0.0,1.0)*255));
            level.pixels[index*4+3]=255;
        }
        levels.push_back(std::move(level)); previous=std::move(next); width=nextW; height=nextH;
    }
    output=std::move(levels); return true;
}
}
