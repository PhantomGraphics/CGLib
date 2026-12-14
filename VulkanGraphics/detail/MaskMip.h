#pragma once
#include "MipLevel.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>

namespace Phantom::VKG::detail {
// Color mips for cutout surfaces. Keep uncorrected premultiplied linear means between
// levels: alpha coverage corrections must never feed back into later filtering.
inline bool buildMaskMipChain(const uint8_t* pixels, uint32_t width, uint32_t height,
                              float cutoff, std::vector<ImageMipLevel>& output) {
    if (!pixels || !width || !height || !std::isfinite(cutoff) || cutoff < 0 ||
        uint64_t(width)*height > std::numeric_limits<size_t>::max()/4) return false;
    const size_t count=size_t(width)*height;
    std::vector<ImageMipLevel> levels{{width,height,std::vector<uint8_t>(pixels,pixels+count*4)}};
    using Pixel=std::array<double,4>;
    auto linear=[](double x) { return x<=.04045 ? x/12.92 : std::pow((x+.055)/1.055,2.4); };
    auto encoded=[](double x) { return x<=.0031308 ? 12.92*x : 1.055*std::pow(x,1/2.4)-.055; };
    auto byte=[](double x) { return uint8_t(std::lround(std::clamp(x,0.,1.)*255)); };
    std::vector<Pixel> previous(count);
    size_t covered=0;
    for(size_t i=0;i<count;++i) {
        const double a=pixels[i*4+3]/255.;
        previous[i]={linear(pixels[i*4]/255.)*a,linear(pixels[i*4+1]/255.)*a,linear(pixels[i*4+2]/255.)*a,a};
        covered+=a>=cutoff;
    }
    const double target=double(covered)/count;
    while(width>1 || height>1) {
        const uint32_t nw=std::max(width/2,1u),nh=std::max(height/2,1u);
        const size_t n=size_t(nw)*nh;
        std::vector<Pixel> next(n);
        ImageMipLevel level{nw,nh,std::vector<uint8_t>(n*4)};
        double minimum=1;
        for(uint32_t y=0;y<nh;++y) for(uint32_t x=0;x<nw;++x) {
            const double left=double(x)*width/nw,right=double(x+1)*width/nw;
            const double top=double(y)*height/nh,bottom=double(y+1)*height/nh;
            Pixel sum{};
            for(uint32_t sy=uint32_t(top);sy<std::min(uint32_t(std::ceil(bottom)),height);++sy)
                for(uint32_t sx=uint32_t(left);sx<std::min(uint32_t(std::ceil(right)),width);++sx) {
                    const double w=(std::min(right,double(sx+1))-std::max(left,double(sx))) *
                        (std::min(bottom,double(sy+1))-std::max(top,double(sy)));
                    for(size_t c=0;c<4;++c) sum[c]+=previous[size_t(sy)*width+sx][c]*w;
                }
            for(auto& c:sum) c/=(right-left)*(bottom-top);
            const size_t i=size_t(y)*nw+x; next[i]=sum;
            if(sum[3]>0) minimum=std::min(minimum,sum[3]);
            // Transparent source RGB never contaminates a visible edge.
            for(size_t c=0;c<3;++c) level.pixels[i*4+c]=byte(sum[3]>0 ? encoded(sum[c]/sum[3]) : 0);
        }
        // Extend visible RGB into empty footprints so bilinear filtering does not add
        // a black fringe. Alpha stays unchanged. The authored level zero is untouched.
        std::vector<size_t> owner(n,std::numeric_limits<size_t>::max()),queue;
        queue.reserve(n);
        for(size_t i=0;i<n;++i) if(next[i][3]>0) { owner[i]=i; queue.push_back(i); }
        for(size_t head=0;head<queue.size();++head) {
            const size_t i=queue[head]; const uint32_t x=uint32_t(i%nw),y=uint32_t(i/nw);
            auto visit=[&](size_t j) {
                if(owner[j]!=std::numeric_limits<size_t>::max()) return;
                owner[j]=owner[i]; queue.push_back(j);
                for(size_t c=0;c<3;++c) level.pixels[j*4+c]=level.pixels[owner[i]*4+c];
            };
            if(x>0) visit(i-1); if(x+1<nw) visit(i+1);
            if(y>0) visit(i-nw); if(y+1<nh) visit(i+nw);
        }
        double scale=1;
        if(cutoff>0 && cutoff<=1) {
            auto coverage=[&](double s) {
                size_t hits=0;
                for(const auto& p:next) hits+=byte(p[3]*s)/255.>=cutoff;
                return double(hits)/n;
            };
            double low=0,high=2/minimum;
            double error=std::abs(coverage(scale)-target);
            auto consider=[&](double s) {
                const double e=std::abs(coverage(s)-target);
                if(e<error || (e==error && std::abs(s-1)<std::abs(scale-1))) { scale=s; error=e; }
            };
            for(int i=0;i<24;++i) {
                const double mid=(low+high)*.5;
                if(coverage(mid)<target) low=mid; else high=mid;
            }
            consider(low); consider(high);
        }
        for(size_t i=0;i<n;++i) level.pixels[i*4+3]=byte(next[i][3]*scale);
        levels.push_back(std::move(level)); previous=std::move(next); width=nw; height=nh;
    }
    output=std::move(levels); return true;
}
}
