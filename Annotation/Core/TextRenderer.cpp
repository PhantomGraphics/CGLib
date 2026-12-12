#include "TextRenderer.h"
#include "CGLib/VulkanGraphics/VulkanContext.h"
#include "CGLib/VulkanGraphics/VulkanImage.h"
namespace Phantom::Annotation {
void TextRenderer::release(VkDevice d,Page& p) {if(p.view) vkDestroyImageView(d,p.view,nullptr); if(p.image) vkDestroyImage(d,p.image,nullptr); if(p.memory) vkFreeMemory(d,p.memory,nullptr); p={};}
bool TextRenderer::create(const VKG::VulkanContext& ctx,VkRenderPass pass,uint32_t frames,uint32_t capacity,const Text::FontFace& font,float pixels,const std::vector<uint32_t>& vert,const std::vector<uint32_t>& frag,VkSampleCountFlagBits samples) {
    if(isValid() || !atlas_.create(font,pixels)) return false;
    context_=&ctx; font_=font; pixels_=pixels;
    VkSamplerCreateInfo ci{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO}; ci.magFilter=ci.minFilter=VK_FILTER_LINEAR; ci.addressModeU=ci.addressModeV=ci.addressModeW=VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    if(vkCreateSampler(ctx.getDevice(),&ci,nullptr,&sampler_)!=VK_SUCCESS || !renderer_.create(ctx,pass,frames,capacity,vert,frag,samples)) {destroy(ctx.getDevice()); return false;}
    pages_.resize(frames); return true;
}
bool TextRenderer::prepareFrame(uint32_t frame,const VKG::VulkanCommandPool& pool,const Camera& camera,std::span<const TextRequest> requests) {
    if(!isValid() || frame>=pages_.size()) return false;
    // Invalidate the old draw list before replacing any texture referenced by it.
    if(!renderer_.prepareFrame(frame,camera,{})) return false;
    std::vector<Text::Layout> layouts;
    std::vector<uint32_t> cps;
    for(auto& request:requests) {
        Text::Layout l; if(!Text::TextLayout::layout(font_,request.text,pixels_,request.alignment,l)) return false;
        for(auto& g:l.glyphs) cps.push_back(g.glyph.codepoint);
        layouts.push_back(std::move(l));
    }
    if(!atlas_.prepareGlyphs(cps)) return false;
    auto& gpu=pages_[frame]; gpu.resize(atlas_.pages().size());
    auto device=context_->getDevice();
    for(size_t i=0;i<gpu.size();++i) {
        const auto& p=atlas_.pages()[i]; if(gpu[i].revision==p.revision && gpu[i].view) continue;
        std::vector<unsigned char> rgba(p.coverage.size()*4,255);
        for(size_t j=0;j<p.coverage.size();++j) rgba[j*4+3]=p.coverage[j];
        Page replacement;
        if(!VKG::VulkanImage::createFromPixelsRGBA8(*context_,pool,rgba.data(),p.size,p.size,false,replacement.image,replacement.memory,replacement.view)) return false;
        replacement.revision=p.revision; release(device,gpu[i]); gpu[i]=replacement;
    }
    std::vector<Billboard> quads;
    const auto inv=glm::inverse(camera.view); const Math::Vector3df right(inv[0]),up(inv[1]);
    for(size_t i=0;i<requests.size();++i) {
        const auto& request=requests[i]; const auto& l=layouts[i];
        for(const auto& positioned:l.glyphs) {
            auto g=atlas_.find(positioned.glyph.codepoint); if(!g || !g->width || !g->height) continue;
            Billboard b; b.position=request.position; b.color=request.color; b.screen=request.screen; b.depthTest=request.depthTest; b.layer=request.layer; b.sizeMode=request.sizeMode; b.anchor={0,0};
            Math::Vector2df offset(positioned.x+g->offsetX-request.anchor.x*l.width,positioned.y+g->offsetY-request.anchor.y*l.height);
            b.size=Math::Vector2df(g->width,g->height);
            if(request.screen) {b.position.x+=offset.x; b.position.y+=offset.y;}
            else if(request.sizeMode==SizeMode::World) {b.position+=(right*offset.x-up*offset.y)*request.worldUnitsPerPixel; b.size*=request.worldUnitsPerPixel;}
            else {b.anchor=-offset/b.size;}
            float size=static_cast<float>(atlas_.pages()[g->page].size);
            b.uv=Math::Vector4df(g->x/size,g->y/size,(g->x+g->width)/size,(g->y+g->height)/size); b.texture={gpu[g->page].view,sampler_};
            quads.push_back(b);
        }
    }
    return renderer_.prepareFrame(frame,camera,quads);
}
void TextRenderer::destroy(VkDevice device) {renderer_.destroy(device); for(auto& frame:pages_) for(auto& page:frame) release(device,page); pages_.clear(); if(sampler_) vkDestroySampler(device,sampler_,nullptr); sampler_=VK_NULL_HANDLE; context_=nullptr;}
}
