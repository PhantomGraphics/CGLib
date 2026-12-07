#pragma once
#include "../Core/MediumScene.h"
#include "../../VulkanGraphics/VulkanComputePipeline.h"
#include "../../VulkanGraphics/VulkanBuffer.h"
#include "../../VulkanGraphics/VulkanDescriptorPool.h"
namespace Phantom::Volume {
// Reference GPU batch integrator. Dispatch/readback is synchronous and deliberately separate
// from render-pass ownership. Input rays carry opaque depth in world-distance units.
class MediumSceneGpu {
public:
    bool create(const VKG::VulkanContext& context,const std::vector<uint32_t>& shader);
    void destroy(const VKG::VulkanContext& context);
    bool evaluate(const VKG::VulkanContext& context,const VKG::VulkanCommandPool& pool,
        const MediumScene& scene,std::span<const MediumRay> rays,const MediumMarch& settings,
        std::vector<MediumSample>& result,std::string& error);
private:
    VKG::VulkanDescriptorSetLayout layout_;
    VKG::VulkanDescriptorPool pool_;
    VKG::VulkanComputePipeline pipeline_;
    VkDescriptorSet set_=VK_NULL_HANDLE;
};
}
