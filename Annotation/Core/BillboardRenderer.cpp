#include "BillboardRenderer.h"
#include "CGLib/VulkanGraphics/VulkanContext.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
namespace Phantom::Annotation {
bool BillboardRenderer::create(const VKG::VulkanContext& ctx,VkRenderPass pass,uint32_t frames,uint32_t capacity,const std::vector<uint32_t>& vert,const std::vector<uint32_t>& frag,VkSampleCountFlagBits samples) {
    if(!ctx.getDevice() || isValid() || !pass || !frames || frames>64 || !capacity || capacity>1000000 || vert.empty() || frag.empty()) return false;
    context_=&ctx; capacity_=capacity;
    VkDescriptorSetLayoutBinding b{0,VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,1,VK_SHADER_STAGE_FRAGMENT_BIT,nullptr};
    if(!layout_.create(ctx.getDevice(),{b})) { destroy(ctx.getDevice()); return false; }
    for(unsigned i=0;i<4;++i) {
        VKG::PipelineConfig c; c.vertSpv=vert; c.fragSpv=frag; c.samples=samples;
        c.descriptorSetLayout=layout_.get(); c.cullMode=VK_CULL_MODE_NONE;
        c.depthTest=(i&1)!=0; c.depthWrite=false; c.blendEnable=true; c.premultipliedAlphaBlend=true; c.additiveBlend=(i&2)!=0;
        c.bindingDescs={{0,sizeof(Vertex),VK_VERTEX_INPUT_RATE_VERTEX}};
        c.attrDescs={{0,0,VK_FORMAT_R32G32B32A32_SFLOAT,offsetof(Vertex,clip)},{1,0,VK_FORMAT_R32G32B32A32_SFLOAT,offsetof(Vertex,color)},{2,0,VK_FORMAT_R32G32_SFLOAT,offsetof(Vertex,uv)}};
        if(!pipelines_[i].create(ctx,pass,c)) {destroy(ctx.getDevice()); return false;}
    }
    frames_.resize(frames);
    for(auto& f:frames_) {
        f.pool=std::make_unique<VKG::VulkanDescriptorPool>();
        if(!f.vertices.createMapped(ctx,sizeof(Vertex)*6ull*capacity,VK_BUFFER_USAGE_VERTEX_BUFFER_BIT)) {destroy(ctx.getDevice()); return false;}
    }
    return true;
}
bool BillboardRenderer::prepareFrame(uint32_t frame,const Camera& camera,std::span<const Billboard> input) {
    if(!isValid() || frame>=frames_.size()) return false;
    auto& f=frames_[frame]; f.draws.clear();
    auto finite=[](const auto& value) { for(int i=0;i<value.length();++i) if(!std::isfinite(value[i])) return false; return true; };
    if(!finite(camera.viewport)) return false;
    for(int i=0;i<4;++i) if(!finite(camera.view[i]) || !finite(camera.projection[i])) return false;
    if(input.size()>capacity_ || camera.viewport.x<=0 || camera.viewport.y<=0) return false;
    std::vector<Billboard> sorted(input.begin(),input.end());
    for(auto& b:sorted) if(!finite(b.position) || !finite(b.size) || !finite(b.anchor) || !finite(b.color) || !finite(b.uv) || !finite(b.axis) || !b.texture.view || !b.texture.sampler || b.size.x<0 || b.size.y<0 || (b.facing==Facing::Axis && (b.sizeMode==SizeMode::Pixels || glm::dot(b.axis,b.axis)<1e-10f))) return false;
    std::stable_sort(sorted.begin(),sorted.end(),[&](const Billboard& a,const Billboard& b) {
        if(a.screen!=b.screen) return !a.screen;
        if(a.screen || a.layer!=b.layer) return a.layer<b.layer;
        return (camera.view*Math::Vector4df(a.position,1)).z<(camera.view*Math::Vector4df(b.position,1)).z;
    });
    const auto inv=glm::inverse(camera.view);
    const Math::Vector3df right(inv[0]),up(inv[1]),eye(inv[3]);
    std::vector<Vertex> vertices; vertices.reserve(sorted.size()*6);
    std::vector<Billboard> visible;
    constexpr int corners[]={0,1,2,2,3,0};
    for(auto& b:sorted) {
        const auto center=camera.projection*camera.view*Math::Vector4df(b.position,1);
        if(!b.screen && center.w<=0) continue;
        Math::Vector3df r=right,u=up;
        if(b.facing==Facing::Axis) {
            u=glm::normalize(b.axis); auto v=glm::cross(u,eye-b.position);
            if(glm::dot(v,v)<1e-10f) v=glm::cross(u,right);
            if(glm::dot(v,v)<1e-10f) v=glm::cross(u,up);
            r=glm::normalize(v);
        }
        for(int k:corners) {
            const Math::Vector2df q(k==1 || k==2?1.f:0.f,k>=2?1.f:0.f);
            Math::Vector2df offset=(q-b.anchor)*b.size;
            if(b.rotation!=0) { // offsets are x right, y down, so a positive angle turns clockwise
                const float c=std::cos(b.rotation),s=std::sin(b.rotation);
                offset={c*offset.x-s*offset.y,s*offset.x+c*offset.y};
            }
            Math::Vector4df clip;
            if(b.screen) clip=Math::Vector4df((b.position.x+offset.x)/camera.viewport.x*2-1,(b.position.y+offset.y)/camera.viewport.y*2-1,0,1);
            else if(b.sizeMode==SizeMode::Pixels) {clip=center; clip.x+=offset.x/camera.viewport.x*2*clip.w; clip.y+=offset.y/camera.viewport.y*2*clip.w;}
            else clip=camera.projection*camera.view*Math::Vector4df(b.position+r*offset.x-u*offset.y,1);
            vertices.push_back({clip,b.color,Math::Vector2df(b.uv.x+(b.uv.z-b.uv.x)*q.x,b.uv.y+(b.uv.w-b.uv.y)*q.y)});
        }
        visible.push_back(b);
    }
    if(visible.empty()) return true;
    auto device=context_->getDevice();
    // Consecutive quads sharing texture and pipeline form one draw with one descriptor set.
    std::vector<size_t> first;
    for(size_t i=0;i<visible.size();++i) {
        auto& b=visible[i];
        uint32_t pipeline=static_cast<uint32_t>((!b.screen && b.depthTest?1:0)+(b.additive?2:0));
        if(i && f.draws.back().pipeline==pipeline && visible[i-1].texture.view==b.texture.view && visible[i-1].texture.sampler==b.texture.sampler) f.draws.back().count+=6;
        else { f.draws.push_back({static_cast<uint32_t>(i*6),pipeline,VK_NULL_HANDLE}); first.push_back(i); }
    }
    const auto batches=static_cast<uint32_t>(f.draws.size());
    if(!f.pool->create(device,{{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,batches}},batches)) { f.draws.clear(); return false; }
    auto sets=f.pool->allocateSets(device,std::vector<VkDescriptorSetLayout>(batches,layout_.get()));
    if(sets.size()!=batches) { f.draws.clear(); return false; }
    for(size_t i=0;i<sets.size();++i) {
        auto& b=visible[first[i]]; VkDescriptorImageInfo image{b.texture.sampler,b.texture.view,VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET}; w.dstSet=sets[i]; w.dstBinding=0; w.descriptorCount=1; w.descriptorType=VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER; w.pImageInfo=&image;
        vkUpdateDescriptorSets(device,1,&w,0,nullptr);
        f.draws[i].descriptor=sets[i];
    }
    f.vertices.write(vertices.data(),vertices.size()*sizeof(Vertex)); return true;
}
void BillboardRenderer::render(VkCommandBuffer cmd,uint32_t frame) const {
    if(!isValid() || frame>=frames_.size()) return;
    auto& f=frames_[frame]; VkDeviceSize offset=0; VkBuffer buffer=f.vertices.get(); vkCmdBindVertexBuffers(cmd,0,1,&buffer,&offset);
    for(auto& d:f.draws) {auto& p=pipelines_[d.pipeline]; vkCmdBindPipeline(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,p.getPipeline()); vkCmdBindDescriptorSets(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,p.getLayout(),0,1,&d.descriptor,0,nullptr); vkCmdDraw(cmd,d.count,1,d.first,0);}
}
void BillboardRenderer::destroy(VkDevice device) {
    for(auto& f:frames_) {f.vertices.destroy(); if(f.pool) f.pool->destroy(device);} frames_.clear();
    for(auto& p:pipelines_) p.destroy(device); layout_.destroy(device); context_=nullptr; capacity_=0;
}
}
