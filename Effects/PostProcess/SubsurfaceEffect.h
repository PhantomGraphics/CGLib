#pragma once
#include "IPostEffect.h"
#include "SubsurfaceScattering.h"
#include "Internal/FullscreenEffectPipeline.h"
#include "CGLib/VulkanGraphics/VulkanOffscreen.h"
#include "CGLib/VulkanGraphics/VulkanSampler.h"
#include <array>

namespace Phantom::Effects::PostProcess {
// First HDR post stage: init's input is DIFFUSE ONLY, not an already composed PBR
// image. Caller produces matching separated lighting and geometry attachments.
class SubsurfaceEffect : public IPostEffect {
public:
    struct Shaders { std::vector<uint32_t> vertSpv, fragSpv; };
    void setShaders(Shaders shaders) { shaders_ = std::move(shaders); }
    bool setParams(const SubsurfaceParams& params, const SubsurfaceProjection& projection);
    // Set before init. All images: identical extent, single sample, shader-read-only
    // layout and linear (not sRGB) formats. Normals are signed xyz (not [0,1] encoded).
    // Metadata RGBA32F: positive linear view depth, mask [0,1], integer region ID
    // [0,16777215], unused. ID 0 or mask 0 disables diffusion at that pixel.
    bool setInputs(VkImageView specular, VkImageView normal, VkImageView metadata, VkSampler sampler);
    bool init(const PostEffectContext& context, VkImageView diffuse, VkSampler sampler) override;
    void apply(VkCommandBuffer command, uint32_t frameIndex) override;
    VkImageView getOutputView() const override { return targets_[1].getColorImageView(); }
    VkSampler getOutputSampler() const override { return sampler_.get(); }
    void destroy(VkDevice device) override;
    // Linear RGBA32F output; exposed for transfer/readback, never owned by caller.
    VkImage getOutputImage() const { return targets_[1].getColorImage(); }
private:
    struct Uniforms { float radiusStrength[4], projection[4], edges[4]; };
    Shaders shaders_;
    SubsurfaceParams params_;
    SubsurfaceProjection projection_;
    const Phantom::VKG::VulkanContext* context_ = nullptr;
    uint32_t frames_ = 0;
    VkImageView specular_ = VK_NULL_HANDLE, normal_ = VK_NULL_HANDLE, metadata_ = VK_NULL_HANDLE;
    VkSampler inputSampler_ = VK_NULL_HANDLE;
    std::array<Phantom::VKG::VulkanOffscreen,2> targets_;
    Phantom::VKG::VulkanSampler sampler_;
    std::array<detail::FullscreenEffectPipeline,2> pipelines_;
};
} // namespace Phantom::Effects::PostProcess
