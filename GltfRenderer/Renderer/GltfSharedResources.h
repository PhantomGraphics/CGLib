#pragma once

#include <vulkan/vulkan.h>

#include <memory>
#include <string>
#include <unordered_map>

#include "GltfMainPipelines.h"
#include "../../VulkanGraphics/VulkanBuffer.h"
#include "../../VulkanGraphics/VulkanPipeline.h"
#include "../../VulkanGraphics/VulkanSampler.h"

namespace Phantom::VKG {
    class VulkanContext;
    class VulkanCommandPool;
}

namespace Phantom::Gltf {

    // The GPU objects of a GltfSceneRenderer that do not depend on its document: the fallback textures and the graphics
    // pipelines. A host that keeps one renderer per mesh shares one of these between them (GltfSceneRenderer::setSharedResources),
    // so that creating a mesh does not upload the fallbacks and build the pipelines again. A renderer without one owns a private
    // instance. One device only; not thread safe.
    //
    // Pipelines are shared by everything that goes into their creation (render pass, shaders, fixed-function state, vertex
    // layout, push constants). Descriptor set layouts are not part of the key: they are keyed by their count, which holds
    // because every renderer creates them from the same binding tables, and identically defined layouts are compatible.
    // A pipeline lives as long as a renderer holds it; the cache itself keeps only weak references.
    class GltfSharedResources {
    public:
        struct Fallbacks {
            VkImage        image = VK_NULL_HANDLE;      // 1x1 white
            VkDeviceMemory memory = VK_NULL_HANDLE;
            VkImageView    view = VK_NULL_HANDLE;
            Phantom::VKG::VulkanSampler sampler;
            VkImage        cubeImage = VK_NULL_HANDLE;  // 1x1 white cube, for the IBL bindings without an environment
            VkDeviceMemory cubeMemory = VK_NULL_HANDLE;
            VkImageView    cubeView = VK_NULL_HANDLE;
            VkImage        zeroArrayImage = VK_NULL_HANDLE;  // 1x1 zero-density array
            VkDeviceMemory zeroArrayMemory = VK_NULL_HANDLE;
            VkImageView    zeroArrayView = VK_NULL_HANDLE;
            Phantom::VKG::VulkanBuffer emptyShadowBlock;     // zeroed: no light has an extra shadow map
        };

        GltfSharedResources() = default;
        GltfSharedResources(const GltfSharedResources&) = delete;
        GltfSharedResources& operator=(const GltfSharedResources&) = delete;

        // Created on first use.
        const Fallbacks& fallbacks(Phantom::VKG::VulkanContext& ctx, const Phantom::VKG::VulkanCommandPool& pool);

        // The cached pipeline for this configuration, or a new one. Null when it cannot be created.
        std::shared_ptr<GltfMainPipelines> mainPipelines(Phantom::VKG::VulkanContext& ctx, VkRenderPass renderPass,
            const Phantom::VKG::PipelineConfig& config, VkCullModeFlags defaultCull, bool withWireframe);
        std::shared_ptr<Phantom::VKG::VulkanPipeline> pipeline(const Phantom::VKG::VulkanContext& ctx, VkRenderPass renderPass,
            const Phantom::VKG::PipelineConfig& config);

        // Destroys the fallbacks. Call after every renderer using this object has been cleaned up.
        void destroy(VkDevice device);

    private:
        Fallbacks fallbacks_;
        bool hasFallbacks_ = false;
        std::unordered_map<std::string, std::weak_ptr<GltfMainPipelines>> mainPipelines_;
        std::unordered_map<std::string, std::weak_ptr<Phantom::VKG::VulkanPipeline>> pipelines_;
    };

} // namespace Phantom::Gltf
