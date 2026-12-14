#include "SubsurfaceEffect.h"
#include "CGLib/VulkanGraphics/VulkanContext.h"

namespace Phantom::Effects::PostProcess {
bool SubsurfaceEffect::setParams(const SubsurfaceParams& params, const SubsurfaceProjection& projection) {
    if (!validateSubsurfaceParams(params,projection)) return false;
    params_ = params; projection_ = projection; return true;
}
bool SubsurfaceEffect::setInputs(VkImageView specular, VkImageView normal, VkImageView metadata, VkSampler sampler) {
    if (context_ || !specular || !normal || !metadata || !sampler) return false;
    specular_ = specular; normal_ = normal; metadata_ = metadata; inputSampler_ = sampler; return true;
}
bool SubsurfaceEffect::init(const PostEffectContext& context, VkImageView diffuse, VkSampler diffuseSampler) {
    if (context_ || !context.ctx || !context.ctx->getDevice() || !context.extent.width || !context.extent.height ||
        context.extent.width > 16384 || context.extent.height > 16384 || !context.framesInFlight ||
        !diffuse || !diffuseSampler || !specular_ || !normal_ || !metadata_ || !inputSampler_) return false;
    context_ = context.ctx; frames_ = context.framesInFlight;
    auto device = context_->getDevice();
    for (auto& target : targets_)
        if (!target.create(*context_,context.extent.width,context.extent.height,VK_FORMAT_R32G32B32A32_SFLOAT,VK_FORMAT_D32_SFLOAT)) {
            destroy(device); return false;
        }
    if (!sampler_.create(device,VK_FILTER_NEAREST,VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE)) { destroy(device); return false; }
    detail::FullscreenEffectPipelineConfig config;
    config.vertSpv = shaders_.vertSpv; config.fragSpv = shaders_.fragSpv;
    config.framesInFlight = frames_; config.uboSize = sizeof(Uniforms); config.sampledImageCount = 5;
    for (size_t pass = 0; pass < 2; ++pass) {
        if (!pipelines_[pass].create(*context_,targets_[pass].getRenderPass(),config)) { destroy(device); return false; }
        for (uint32_t frame = 0; frame < frames_; ++frame) {
            pipelines_[pass].setSampledImage(device,frame,0,pass ? targets_[0].getColorImageView() : diffuse,pass ? sampler_.get() : diffuseSampler);
            pipelines_[pass].setSampledImage(device,frame,1,diffuse,diffuseSampler);
            pipelines_[pass].setSampledImage(device,frame,2,specular_,inputSampler_);
            pipelines_[pass].setSampledImage(device,frame,3,normal_,inputSampler_);
            pipelines_[pass].setSampledImage(device,frame,4,metadata_,inputSampler_);
        }
    }
    return true;
}
void SubsurfaceEffect::apply(VkCommandBuffer command, uint32_t frameIndex) {
    if (!context_ || !command || frameIndex >= frames_) return;
    for (int pass = 0; pass < 2; ++pass) {
        Uniforms uniforms{{params_.radius.x,params_.radius.y,params_.radius.z,params_.strength},
            {projection_.scaleX,projection_.scaleY,projection_.orthographic ? 1.f : 0.f,0.f},
            {params_.depthTolerance,params_.minimumNormalDot,float(params_.maxRadiusPixels),float(pass)}};
        // Separate pipelines/UBOs per pass: recorded draws must not see the last
        // CPU write twice. No descriptors are rewritten between the two draws.
        pipelines_[pass].updateUBO(frameIndex,&uniforms,sizeof(uniforms));
        targets_[pass].beginRenderPass(command);
        pipelines_[pass].draw(command,frameIndex);
        targets_[pass].endRenderPass(command);
    }
}
void SubsurfaceEffect::destroy(VkDevice device) {
    for (auto& pipeline : pipelines_) pipeline.destroy(device);
    sampler_.destroy(device);
    if (context_) for (auto& target : targets_) target.destroy(*context_);
    context_ = nullptr; frames_ = 0;
}
} // namespace Phantom::Effects::PostProcess
