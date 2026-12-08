#include "MediumScene.h"
#include "CGLib/ThirdParty/glm/glm/gtc/matrix_transform.hpp"
#include <limits>
namespace Phantom::Volume {
namespace {
using V3 = Math::Vector3df;
using V4 = Math::Vector4df;
using M4 = Math::Matrix4df;
bool finite(const V3& v) { return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z); }
bool finite(const V4& v) { return finite(V3(v)) && std::isfinite(v.w); }
bool matrixValid(const M4& m) {
    for (int i=0;i<4;++i) if (!finite(m[i])) return false;
    return m[0].w==0 && m[1].w==0 && m[2].w==0 && m[3].w==1 && std::abs(glm::determinant(m))>1e-20f;
}
bool opticalValid(const V4& p) { return finite(p)&&p.x>=0&&p.y>=0&&p.z>=0&&p.z<=1&&std::abs(p.w)<1; }
float sample(const MediumScene& s,const MediumPlacement& m,const V3& world) {
    V3 p=V3(m.worldToGrid*V4(world,1));
    V3 dim(m.dimensions);
    if (p.x<0||p.y<0||p.z<0||p.x>dim.x||p.y>dim.y||p.z>dim.z) return 0;
    p=glm::clamp(p-V3(.5f),V3(0),dim-V3(1));
    V3 f=glm::floor(p), a=p-f;
    uint32_t nx=uint32_t(dim.x),ny=uint32_t(dim.y),offset=uint32_t(m.dimensions.w);
    auto value=[&](int x,int y,int z) {return s.density[offset+(size_t(z)*ny+y)*nx+x];};
    float rho=0;
    for(int z=0;z<2;++z)for(int y=0;y<2;++y)for(int x=0;x<2;++x)
        rho+=value(std::min(int(f.x)+x,int(dim.x)-1),std::min(int(f.y)+y,int(dim.y)-1),std::min(int(f.z)+z,int(dim.z)-1))
            *(x?a.x:1-a.x)*(y?a.y:1-a.y)*(z?a.z:1-a.z);
    return rho*m.optical.x*m.optical.y;
}
bool interval(const MediumScene& s,const V3& o,const V3& d,float distance,float& start,float& end) {
    start=distance;end=0;
    for(const auto& m:s.media) {
        float a,b;
        if(VolumeScattering::intersectBox(V3(m.worldToGrid*V4(o,1)),V3(m.worldToGrid*V4(d,0)),V3(0),V3(m.dimensions),a,b)) {
            start=std::min(start,a);end=std::max(end,std::min(b,distance));
        }
    }
    return start<end;
}
bool blocked(const MediumScene& s,const V3& o,const V3& d,float distance) {
    for(const auto& tri:s.opaque) {
        V3 a(tri.a),e1=V3(tri.b)-a,e2=V3(tri.c)-a,p=glm::cross(d,e2);
        float det=glm::dot(e1,p);if(std::abs(det)<1e-8f)continue;
        V3 t=o-a;float u=glm::dot(t,p)/det;if(u<0||u>1)continue;
        V3 q=glm::cross(t,e1);float v=glm::dot(d,q)/det;if(v<0||u+v>1)continue;
        float hit=glm::dot(e2,q)/det;if(hit>1e-4f&&hit<distance-1e-4f)return true;
    }
    return false;
}
float transmittance(const MediumScene& s,const V3& o,const V3& d,float distance,const MediumMarch& p,bool& cap,bool opaqueShadow,const std::atomic<bool>* cancel=nullptr) {
    if(opaqueShadow&&blocked(s,o,d,distance))return 0;
    float start,end;if(!interval(s,o,d,distance,start,end))return 1;
    float tau=0,t=start;
    for(uint32_t i=0;i<p.maxSteps&&t<end;++i) {
        if(cancel&&cancel->load()){cap=true;return 1;}
        float ds=std::min(p.shadowStep,end-t);if(t+ds<=t){cap=true;return 1;}
        V3 x=o+d*(t+ds*.5f);float sigma=0;for(const auto& m:s.media)sigma+=sample(s,m,x);
        tau+=sigma*ds;t+=ds;
    }
    if(t<end)cap=true;
    return std::exp(-tau);
}
}
bool MediumScene::add(const ScalarGrid3d& grid,const M4& transform,const V4& optical,std::string& error) {
    const auto& d=grid.desc();
    const double estimatedCount=double(d.nx)*d.ny*d.nz;
    const uint64_t count=estimatedCount<=33554432 ? uint64_t(estimatedCount) : 0;
    if(!count||count>256ull*1024*1024/8||grid.data().size()!=count||!finite(d.origin)||!std::isfinite(d.cellSize)||d.cellSize<=0) {error="Invalid density dimensions or 256 MiB resource budget exceeded";return false;}
    for(float v:grid.data())if(!std::isfinite(v)||v<0){error="Invalid density";return false;}
    if(!matrixValid(transform)||!opticalValid(optical)||density.size()+count>33554432) {error="Invalid placement/settings or packed scene exceeds 32M samples";return false;}
    // Map unit cell coordinates to source geometry, then to world. No half-cell correction here.
    M4 local=glm::translate(M4(1),d.origin)*glm::scale(M4(1),V3(d.cellSize));
    auto inverse=glm::inverse(transform*local);
    if(!matrixValid(inverse)){error="Invalid inverse placement";return false;}
    media.push_back({inverse,Math::Vector4du(d.nx,d.ny,d.nz,uint32_t(density.size())),optical});
    density.insert(density.end(),grid.data().begin(),grid.data().end());error.clear();return true;
}
bool MediumScene::addShared(size_t source,const M4& transform,const V4& optical,std::string& error) {
    if(source>=media.size()||!matrixValid(transform)||!opticalValid(optical)) {error="Invalid shared placement";return false;}
    auto m=media[source];m.worldToGrid=glm::inverse(transform);m.optical=optical;
    if(!matrixValid(m.worldToGrid)){error="Invalid inverse placement";return false;}
    media.push_back(m);error.clear();return true;
}
bool MediumScene::validate(const MediumMarch& p,std::string& error) const {
    if(!std::isfinite(p.step)||p.step<=0||!std::isfinite(p.shadowStep)||p.shadowStep<=0||!std::isfinite(p.ambient)||p.ambient<0||p.maxSteps==0||p.maxSteps>1000000) {error="Invalid march settings";return false;}
    if(media.size()>64||lights.size()>64||opaque.size()>1000000||density.size()>33554432){error="Medium scene budget exceeded";return false;}
    for(float v:density)if(!std::isfinite(v)||v<0){error="Invalid density";return false;}
    for(const auto& m:media) {
        const auto& d=m.dimensions;
        if(d.x<1||d.y<1||d.z<1||d.x>33554432||d.y>33554432||d.z>33554432||double(d.x)*d.y*d.z+d.w>density.size()||!matrixValid(m.worldToGrid)||!opticalValid(m.optical)) {error="Invalid medium";return false;}
    }
    for(const auto& l:lights) {
        float kind=l.positionKind.w;
        if(!finite(l.positionKind)||!finite(l.directionRange)||!finite(l.colorIntensity)||!finite(l.cone)||kind<0||kind>2||kind!=std::floor(kind)||l.directionRange.w<0||
            l.colorIntensity.x<0||l.colorIntensity.y<0||l.colorIntensity.z<0||l.colorIntensity.w<0||
            ((kind==0||kind==2)&&glm::length(V3(l.directionRange))<1e-10f)||l.cone.x<l.cone.y||l.cone.x>1||l.cone.y< -1) {error="Invalid light";return false;}
    }
    for(const auto& t:opaque)if(!finite(t.a)||!finite(t.b)||!finite(t.c)){error="Invalid opaque triangle";return false;}
    error.clear();return true;
}
MediumRay MediumScene::rayFromDepth(const M4& inverse,const V3& eye,float u,float v,float depth) {
    V4 q=inverse*V4(u*2-1,v*2-1,depth,1);V3 delta=V3(q)/q.w-eye;
    return {V4(eye,glm::length(delta)),V4(glm::normalize(delta),0)};
}
float MediumScene::transmission(const MediumRay& ray,const MediumMarch& p,bool& incomplete,const std::atomic<bool>* cancel) const {
    return transmittance(*this,V3(ray.originDistance),V3(ray.direction),ray.originDistance.w,p,incomplete,false,cancel);
}
MediumSample MediumScene::integrate(const MediumRay& ray,const MediumMarch& p,const Occluded& occluded,const std::atomic<bool>* cancel) const {
    MediumSample out;bool cap=false;
    V3 o(ray.originDistance),d(ray.direction);
    if(!finite(ray.originDistance)||ray.originDistance.w<0||!finite(d)||std::abs(glm::length(d)-1)>1e-4f){out.status.y=1;return out;}
    float start,end;if(!interval(*this,o,d,ray.originDistance.w,start,end))return out;
    V3 radiance(0);float T=1,t=start;
    uint32_t steps=0;
    std::vector<float> sigmas(media.size());
    for(;steps<p.maxSteps&&t<end;++steps) {
        if(cancel&&cancel->load()){cap=true;break;}
        float ds=std::min(p.step,end-t);if(t+ds<=t){cap=true;break;}
        V3 x=o+d*(t+ds*.5f),source(0);float sigma=0;
        for(size_t i=0;i<media.size();++i){const auto& m=media[i];float s=sample(*this,m,x);sigmas[i]=s;sigma+=s;source+=V3(s*m.optical.z*p.ambient);}
        if(sigma>0) for(const auto& light:lights) {
            V3 toLight;float distance=1e30f,attenuation=1;
            if(light.positionKind.w==0)toLight=-glm::normalize(V3(light.directionRange));
            else {
                toLight=V3(light.positionKind)-x;distance=glm::length(toLight);if(distance<1e-5f)continue;toLight/=distance;
                attenuation=1/(distance*distance);
                if(light.directionRange.w>0){float f=distance/light.directionRange.w;float cutoff=std::max(0.f,1-f*f*f*f);attenuation*=cutoff*cutoff;}
                if(light.positionKind.w==2){float c=glm::dot(-toLight,glm::normalize(V3(light.directionRange)));float width=light.cone.x-light.cone.y;
                    attenuation*=width>0?std::clamp((c-light.cone.y)/width,0.f,1.f):(c>=light.cone.x?1.f:0.f);}
            }
            if(attenuation<=0)continue;
            if(light.cone.z==0&&occluded&&occluded(x,toLight,distance))continue;
            float visibility=transmittance(*this,x,toLight,distance,p,cap,light.cone.z==0,cancel);
            V3 Li=V3(light.colorIntensity)*(light.colorIntensity.w*attenuation*visibility);
            for(size_t i=0;i<media.size();++i)source+=Li*(sigmas[i]*media[i].optical.z*VolumeScattering::henyeyGreenstein(glm::dot(toLight,d),media[i].optical.w));
        }
        if(sigma>0){float a=-std::expm1(-sigma*ds);radiance+=T*a*source/sigma;T*=1-a;}
        t+=ds;
    }
    out.radianceTransmittance=V4(radiance,T);out.status=V4(float(steps),cap||t<end?1.f:0.f,0,0);return out;
}
}
