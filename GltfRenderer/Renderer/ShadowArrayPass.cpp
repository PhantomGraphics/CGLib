#include "ShadowArrayPass.h"
#include "../../../CGLib/VulkanGraphics/VulkanContext.h"

#include <algorithm>
#include <cstdio>

namespace Phantom::Gltf {

namespace {
constexpr VkFormat kDepthFormat = VK_FORMAT_D32_SFLOAT;
}

bool ShadowArrayPass::create(const Phantom::VKG::VulkanContext& ctx, uint32_t size, uint32_t layers)
{
    destroy(ctx);
    VkDevice device = ctx.getDevice();

    if (!createRenderPass(device, false, renderPass_) || !createRenderPass(device, true, keepPass_)) {
        destroy(ctx);
        return false;
    }
    if (!sampler_.create(device, VK_FILTER_LINEAR, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE) || !createImages(ctx, size, layers)) {
        destroy(ctx);
        return false;
    }
    return true;
}

bool ShadowArrayPass::createRenderPass(VkDevice device, bool keep, VkRenderPass& pass) const
{
    VkAttachmentDescription depth{};
    depth.format         = kDepthFormat;
    depth.samples        = VK_SAMPLE_COUNT_1_BIT;
    depth.loadOp         = keep ? VK_ATTACHMENT_LOAD_OP_LOAD : VK_ATTACHMENT_LOAD_OP_CLEAR;
    depth.storeOp        = VK_ATTACHMENT_STORE_OP_STORE;
    depth.stencilLoadOp  = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    depth.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    depth.initialLayout  = keep ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED;
    depth.finalLayout    = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;
    VkAttachmentReference reference{ 0, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL };

    VkSubpassDescription subpass{};
    subpass.pipelineBindPoint       = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.pDepthStencilAttachment = &reference;

    VkSubpassDependency deps[2]{};
    deps[0].srcSubpass    = VK_SUBPASS_EXTERNAL;
    deps[0].dstSubpass    = 0;
    deps[0].srcStageMask  = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
    deps[0].dstStageMask  = VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT;
    deps[0].srcAccessMask = VK_ACCESS_SHADER_READ_BIT;
    deps[0].dstAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    deps[1].srcSubpass    = 0;
    deps[1].dstSubpass    = VK_SUBPASS_EXTERNAL;
    deps[1].srcStageMask  = VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
    deps[1].dstStageMask  = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
    deps[1].srcAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    deps[1].dstAccessMask = VK_ACCESS_SHADER_READ_BIT;

    VkRenderPassCreateInfo info{ VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO };
    info.attachmentCount = 1;
    info.pAttachments    = &depth;
    info.subpassCount    = 1;
    info.pSubpasses      = &subpass;
    info.dependencyCount = 2;
    info.pDependencies   = deps;
    if (vkCreateRenderPass(device, &info, nullptr, &pass) != VK_SUCCESS) {
        std::fprintf(stderr, "[ShadowArrayPass] render pass creation failed\n");
        pass = VK_NULL_HANDLE;
        return false;
    }
    return true;
}

bool ShadowArrayPass::ensure(const Phantom::VKG::VulkanContext& ctx, uint32_t size, uint32_t layers, bool& changed)
{
    changed = false;
    layers = std::max(layers, getLayerCount());
    if (size == size_ && layers == getLayerCount()) return true;
    destroyImages(ctx.getDevice());
    changed = true;
    return createImages(ctx, size, layers);
}

bool ShadowArrayPass::createImages(const Phantom::VKG::VulkanContext& ctx, uint32_t size, uint32_t layers)
{
    if (size == 0 || layers == 0 || layers > kMaxLayers) return false;
    VkDevice device = ctx.getDevice();
    size_ = size;

    VkImageCreateInfo image{ VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
    image.imageType   = VK_IMAGE_TYPE_2D;
    image.extent      = { size, size, 1 };
    image.mipLevels   = 1;
    image.arrayLayers = layers;
    image.format      = kDepthFormat;
    image.tiling      = VK_IMAGE_TILING_OPTIMAL;
    image.usage       = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT
                      | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    image.samples     = VK_SAMPLE_COUNT_1_BIT;
    if (vkCreateImage(device, &image, nullptr, &image_) != VK_SUCCESS) { image_ = VK_NULL_HANDLE; destroyImages(device); return false; }
    VkMemoryRequirements requirements;
    vkGetImageMemoryRequirements(device, image_, &requirements);
    const auto type = ctx.findMemoryType(requirements.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    VkMemoryAllocateInfo allocation{ VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
    allocation.allocationSize = requirements.size;
    if (type) allocation.memoryTypeIndex = *type;
    if (!type || vkAllocateMemory(device, &allocation, nullptr, &memory_) != VK_SUCCESS
        || vkBindImageMemory(device, image_, memory_, 0) != VK_SUCCESS) {
        std::fprintf(stderr, "[ShadowArrayPass] out of memory for %u layers of %u x %u\n", layers, size, size);
        destroyImages(device);
        return false;
    }

    VkImageViewCreateInfo view{ VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
    view.image            = image_;
    view.viewType         = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
    view.format           = kDepthFormat;
    view.subresourceRange = { VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, layers };
    if (vkCreateImageView(device, &view, nullptr, &arrayView_) != VK_SUCCESS) { arrayView_ = VK_NULL_HANDLE; destroyImages(device); return false; }

    layers_.resize(layers);
    for (uint32_t i = 0; i < layers; ++i) {
        view.viewType = VK_IMAGE_VIEW_TYPE_2D;
        view.subresourceRange.baseArrayLayer = i;
        view.subresourceRange.layerCount = 1;
        if (vkCreateImageView(device, &view, nullptr, &layers_[i].view) != VK_SUCCESS) { destroyImages(device); return false; }
        VkFramebufferCreateInfo framebuffer{ VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO };
        framebuffer.renderPass      = renderPass_;
        framebuffer.attachmentCount = 1;
        framebuffer.pAttachments    = &layers_[i].view;
        framebuffer.width           = size;
        framebuffer.height          = size;
        framebuffer.layers          = 1;
        if (vkCreateFramebuffer(device, &framebuffer, nullptr, &layers_[i].framebuffer) != VK_SUCCESS) { destroyImages(device); return false; }
    }
    return true;
}

void ShadowArrayPass::destroyImages(VkDevice device)
{
    for (auto& layer : layers_) {
        if (layer.framebuffer) vkDestroyFramebuffer(device, layer.framebuffer, nullptr);
        if (layer.view) vkDestroyImageView(device, layer.view, nullptr);
    }
    layers_.clear();
    if (arrayView_) vkDestroyImageView(device, arrayView_, nullptr);
    if (image_) vkDestroyImage(device, image_, nullptr);
    if (memory_) vkFreeMemory(device, memory_, nullptr);
    arrayView_ = VK_NULL_HANDLE;
    image_ = VK_NULL_HANDLE;
    memory_ = VK_NULL_HANDLE;
    size_ = 0;
}

void ShadowArrayPass::destroy(const Phantom::VKG::VulkanContext& ctx)
{
    VkDevice device = ctx.getDevice();
    destroyImages(device);
    if (sampler_.isValid()) sampler_.destroy(device);
    if (renderPass_) vkDestroyRenderPass(device, renderPass_, nullptr);
    renderPass_ = VK_NULL_HANDLE;
    if (keepPass_) vkDestroyRenderPass(device, keepPass_, nullptr);
    keepPass_ = VK_NULL_HANDLE;
}

void ShadowArrayPass::begin(VkCommandBuffer cmd, uint32_t layer) const { beginPass(cmd, renderPass_, layer); }

void ShadowArrayPass::beginKeep(VkCommandBuffer cmd, uint32_t layer) const { beginPass(cmd, keepPass_, layer); }

void ShadowArrayPass::beginPass(VkCommandBuffer cmd, VkRenderPass pass, uint32_t layer) const
{
    VkClearValue clear{};
    clear.depthStencil = { 1.f, 0 };
    VkRenderPassBeginInfo info{ VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO };
    info.renderPass        = pass;
    info.framebuffer       = layers_[layer].framebuffer;
    info.renderArea.extent = { size_, size_ };
    info.clearValueCount   = 1;
    info.pClearValues      = &clear;
    vkCmdBeginRenderPass(cmd, &info, VK_SUBPASS_CONTENTS_INLINE);
    const VkViewport viewport{ 0.f, 0.f, static_cast<float>(size_), static_cast<float>(size_), 0.f, 1.f };
    vkCmdSetViewport(cmd, 0, 1, &viewport);
    const VkRect2D scissor{ { 0, 0 }, { size_, size_ } };
    vkCmdSetScissor(cmd, 0, 1, &scissor);
}

namespace {
void layerBarrier(VkCommandBuffer cmd, VkImage image, uint32_t layer, VkImageLayout from, VkImageLayout to,
                  VkPipelineStageFlags srcStage, VkAccessFlags srcAccess, VkPipelineStageFlags dstStage, VkAccessFlags dstAccess)
{
    VkImageMemoryBarrier barrier{ VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
    barrier.oldLayout = from;
    barrier.newLayout = to;
    barrier.srcAccessMask = srcAccess;
    barrier.dstAccessMask = dstAccess;
    barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = image;
    barrier.subresourceRange = { VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, layer, 1 };
    vkCmdPipelineBarrier(cmd, srcStage, dstStage, 0, 0, nullptr, 0, nullptr, 1, &barrier);
}
constexpr VkPipelineStageFlags kDepthStages = VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
}

void ShadowArrayPass::prepareCopySource(VkCommandBuffer cmd, uint32_t layer) const
{
    layerBarrier(cmd, image_, layer, VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        kDepthStages | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
        VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT);
}

void ShadowArrayPass::copyLayer(VkCommandBuffer cmd, uint32_t layer, const ShadowArrayPass& source, uint32_t sourceLayer) const
{
    // The old contents are replaced whole, so the old layout does not matter.
    layerBarrier(cmd, image_, layer, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        kDepthStages | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT, 0,
        VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
    VkImageCopy region{};
    region.srcSubresource = { VK_IMAGE_ASPECT_DEPTH_BIT, 0, sourceLayer, 1 };
    region.dstSubresource = { VK_IMAGE_ASPECT_DEPTH_BIT, 0, layer, 1 };
    region.extent = { size_, size_, 1 };
    vkCmdCopyImage(cmd, source.image_, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, image_, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
    layerBarrier(cmd, image_, layer, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
        VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
        kDepthStages, VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT);
}

void ShadowArrayPass::end(VkCommandBuffer cmd) const { vkCmdEndRenderPass(cmd); }

} // namespace Phantom::Gltf
