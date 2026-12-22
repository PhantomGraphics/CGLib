#pragma once

#include "../../../CGLib/VulkanGraphics/VulkanSampler.h"

#include <vulkan/vulkan.h>

#include <cstdint>
#include <vector>

namespace Phantom::VKG { class VulkanContext; }

namespace Phantom::Gltf {

// Depth-only shadow maps in one 2D array image: one layer per light projection. The render pass outlives ensure(), so
// pipelines built against getRenderPass() stay valid when the array grows or changes size. Every allocated layer must
// be begun and ended (at least cleared) before the array view is sampled.
class ShadowArrayPass {
public:
    static constexpr uint32_t kMaxLayers = 16;

    ShadowArrayPass() = default;
    ShadowArrayPass(const ShadowArrayPass&) = delete;
    ShadowArrayPass& operator=(const ShadowArrayPass&) = delete;

    bool create(const Phantom::VKG::VulkanContext& ctx, uint32_t size, uint32_t layers);
    // Re-allocates the images when the size differs or more layers are needed (never shrinks the layer count). The device
    // must be idle and every descriptor holding a previous view must be rewritten when `changed` is set.
    bool ensure(const Phantom::VKG::VulkanContext& ctx, uint32_t size, uint32_t layers, bool& changed);
    void destroy(const Phantom::VKG::VulkanContext& ctx);

    void begin(VkCommandBuffer cmd, uint32_t layer) const;
    void end(VkCommandBuffer cmd) const;

    VkRenderPass getRenderPass() const { return renderPass_; }
    VkImageView  getArrayView() const { return arrayView_; }
    VkImageView  getLayerView(uint32_t layer) const { return layers_[layer].view; }
    VkSampler    getSampler() const { return sampler_.get(); }
    uint32_t     getSize() const { return size_; }
    uint32_t     getLayerCount() const { return static_cast<uint32_t>(layers_.size()); }
    bool         isValid() const { return arrayView_ != VK_NULL_HANDLE; }

private:
    struct Layer { VkImageView view = VK_NULL_HANDLE; VkFramebuffer framebuffer = VK_NULL_HANDLE; };
    bool createImages(const Phantom::VKG::VulkanContext& ctx, uint32_t size, uint32_t layers);
    void destroyImages(VkDevice device);

    VkRenderPass renderPass_ = VK_NULL_HANDLE;
    VkImage image_ = VK_NULL_HANDLE;
    VkDeviceMemory memory_ = VK_NULL_HANDLE;
    VkImageView arrayView_ = VK_NULL_HANDLE;
    std::vector<Layer> layers_;
    Phantom::VKG::VulkanSampler sampler_;
    uint32_t size_ = 0;
};

} // namespace Phantom::Gltf
