#include "GltfSharedResources.h"

#include "GltfGpuMaterial.h"
#include "GltfPipelineVariantPool.h"
#include "GltfUniformTypes.h"
#include "../../VulkanGraphics/VulkanContext.h"
#include "../../VulkanGraphics/VulkanCommandPool.h"
#include "../../VulkanGraphics/VulkanImage.h"

#include <cstdio>
#include <cstring>
#include <type_traits>

namespace Phantom::Gltf {

namespace {

    template <class T>
    void append(std::string& key, const T& value)
    {
        static_assert(std::is_trivially_copyable_v<T>);
        key.append(reinterpret_cast<const char*>(&value), sizeof(T));
    }

    // Everything PipelineConfig feeds into pipeline creation. The structs appended whole have only 32-bit members (no padding).
    std::string pipelineKey(VkRenderPass renderPass, const Phantom::VKG::PipelineConfig& c)
    {
        std::string key;
        append(key, renderPass);
        append(key, GltfPipelineVariantPool::hashSpirv(c.vertSpv));
        append(key, GltfPipelineVariantPool::hashSpirv(c.fragSpv));
        append(key, c.bindingDescs.size());
        for (const auto& b : c.bindingDescs) append(key, b);
        append(key, c.attrDescs.size());
        for (const auto& a : c.attrDescs) append(key, a);
        append(key, c.pushConstantRanges.size());
        for (const auto& p : c.pushConstantRanges) append(key, p);
        append(key, c.descriptorSetLayouts.empty() ? size_t(c.descriptorSetLayout != VK_NULL_HANDLE) : c.descriptorSetLayouts.size());
        append(key, c.topology);
        append(key, c.cullMode);
        append(key, c.frontFace);
        append(key, c.polygonMode);
        append(key, c.lineWidth);
        append(key, c.colorAttachmentCount);
        append(key, c.depthTest);
        append(key, c.depthWrite);
        append(key, c.depthCompareOp);
        append(key, c.blendEnable);
        append(key, c.additiveBlend);
        append(key, c.premultipliedAlphaBlend);
        append(key, c.samples);
        append(key, c.pipelineCache);
        return key;
    }

}

const GltfSharedResources::Fallbacks& GltfSharedResources::fallbacks(Phantom::VKG::VulkanContext& ctx,
                                                                    const Phantom::VKG::VulkanCommandPool& pool)
{
    if (hasFallbacks_) return fallbacks_;
    hasFallbacks_ = true;
    Fallbacks& f = fallbacks_;

    f.emptyShadowBlock.createMapped(ctx, sizeof(ShadowBlockGpu), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT);
    const ShadowBlockGpu noShadows{};
    f.emptyShadowBlock.write(&noShadows, sizeof(noShadows));

    GltfGpuMaterial::createFallback(ctx, pool, f.image, f.memory, f.view);
    f.sampler.create(ctx.getDevice());

    // Six 1x1 white faces. On failure VulkanImage releases everything and leaves the handles null,
    // so destroy() stays a no-op and the descriptor writer sees a null view.
    uint8_t faces[6 * 4];
    std::memset(faces, 255, sizeof(faces));
    if (!Phantom::VKG::VulkanImage::createCubeFromFacesRGBA8(ctx, pool, faces, 1, f.cubeImage, f.cubeMemory, f.cubeView))
        std::fprintf(stderr, "[GltfSharedResources] fallback IBL cube creation failed\n");
    Phantom::VKG::VulkanImage::createZeroArrayTexture(ctx, pool, VK_FORMAT_R32_SFLOAT,
                                                      f.zeroArrayImage, f.zeroArrayMemory, f.zeroArrayView);
    return f;
}

std::shared_ptr<GltfMainPipelines> GltfSharedResources::mainPipelines(Phantom::VKG::VulkanContext& ctx, VkRenderPass renderPass,
    const Phantom::VKG::PipelineConfig& config, VkCullModeFlags defaultCull, bool withWireframe)
{
    std::string key = pipelineKey(renderPass, config);
    append(key, defaultCull);
    append(key, withWireframe);
    auto& slot = mainPipelines_[key];
    if (auto found = slot.lock()) return found;

    const VkDevice device = ctx.getDevice();
    std::shared_ptr<GltfMainPipelines> created(new GltfMainPipelines, [device](GltfMainPipelines* p) {
        p->destroy(device);
        delete p;
    });
    if (!created->create(ctx, renderPass, config, defaultCull, withWireframe)) return nullptr;
    slot = created;
    return created;
}

std::shared_ptr<Phantom::VKG::VulkanPipeline> GltfSharedResources::pipeline(const Phantom::VKG::VulkanContext& ctx,
    VkRenderPass renderPass, const Phantom::VKG::PipelineConfig& config)
{
    auto& slot = pipelines_[pipelineKey(renderPass, config)];
    if (auto found = slot.lock()) return found;

    const VkDevice device = ctx.getDevice();
    std::shared_ptr<Phantom::VKG::VulkanPipeline> created(new Phantom::VKG::VulkanPipeline, [device](Phantom::VKG::VulkanPipeline* p) {
        p->destroy(device);
        delete p;
    });
    if (!created->create(ctx, renderPass, config)) return nullptr;
    slot = created;
    return created;
}

void GltfSharedResources::destroy(VkDevice device)
{
    Fallbacks& f = fallbacks_;
    auto release = [device](VkImageView& view, VkImage& image, VkDeviceMemory& memory) {
        if (view)   vkDestroyImageView(device, view, nullptr);
        if (image)  vkDestroyImage(device, image, nullptr);
        if (memory) vkFreeMemory(device, memory, nullptr);
        view = VK_NULL_HANDLE;
        image = VK_NULL_HANDLE;
        memory = VK_NULL_HANDLE;
    };
    release(f.view, f.image, f.memory);
    release(f.cubeView, f.cubeImage, f.cubeMemory);
    release(f.zeroArrayView, f.zeroArrayImage, f.zeroArrayMemory);
    if (f.sampler.isValid()) f.sampler.destroy(device);
    f.emptyShadowBlock.destroy(device);
    hasFallbacks_ = false;
    mainPipelines_.clear();
    pipelines_.clear();
}

} // namespace Phantom::Gltf
