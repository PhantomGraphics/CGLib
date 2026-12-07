#include "MediumSceneGpu.h"
#include "../../VulkanGraphics/VulkanContext.h"
#include "../../VulkanGraphics/VulkanCommandPool.h"
#include <vk_mem_alloc.h>
#include <array>
#include <cstring>
namespace Phantom::Volume {
static_assert(sizeof(MediumPlacement)==96 && sizeof(MediumLight)==64 && sizeof(MediumRay)==32 && sizeof(MediumSample)==32 && sizeof(MediumTriangle)==48);
bool MediumSceneGpu::create(const VKG::VulkanContext& context,const std::vector<uint32_t>& shader) {
    std::vector<VkDescriptorSetLayoutBinding> bindings;
    for(uint32_t i=0;i<6;++i)bindings.push_back({i,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,1,VK_SHADER_STAGE_COMPUTE_BIT,nullptr});
    destroy(context);
    if(!layout_.create(context.getDevice(),bindings) || !pool_.create(context.getDevice(),{{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,6}},1)){destroy(context);return false;}
    auto sets=pool_.allocateSets(context.getDevice(),{layout_.get()});if(sets.empty()){destroy(context);return false;}set_=sets[0];
    VKG::ComputePipelineConfig config;config.compSpv=shader;config.descriptorSetLayout=layout_.get();
    config.pushConstantRange={VK_SHADER_STAGE_COMPUTE_BIT,0,32};if(!pipeline_.create(context,config)){destroy(context);return false;}return true;
}
void MediumSceneGpu::destroy(const VKG::VulkanContext& context) {
    pipeline_.destroy(context.getDevice());pool_.destroy(context.getDevice());layout_.destroy(context.getDevice());set_=VK_NULL_HANDLE;
}
bool MediumSceneGpu::evaluate(const VKG::VulkanContext& context,const VKG::VulkanCommandPool& commands,
    const MediumScene& scene,std::span<const MediumRay> rays,const MediumMarch& settings,
    std::vector<MediumSample>& result,std::string& error) {
    result.clear();if(!scene.validate(settings,error))return false;
    if(!pipeline_.isValid()||rays.size()>1048576){error="Invalid pipeline or ray batch exceeds 1M rays";return false;}
    if(rays.empty()){error.clear();return true;}
    for(const auto& r:rays) {
        auto o=r.originDistance,d=r.direction;
        if(!std::isfinite(o.x)||!std::isfinite(o.y)||!std::isfinite(o.z)||!std::isfinite(o.w)||o.w<0||
            !std::isfinite(glm::length(Math::Vector3df(d)))||std::abs(glm::length(Math::Vector3df(d))-1)>1e-4f){error="Invalid world ray";return false;}
    }
    const void* inputs[6]{scene.density.data(),scene.media.data(),scene.lights.data(),scene.opaque.data(),rays.data(),nullptr};
    VkDeviceSize sizes[6]{scene.density.size()*sizeof(float),scene.media.size()*sizeof(MediumPlacement),scene.lights.size()*sizeof(MediumLight),scene.opaque.size()*sizeof(MediumTriangle),rays.size_bytes(),rays.size()*sizeof(MediumSample)};
    std::array<VKG::VulkanBuffer,6> buffers;
    VkDescriptorBufferInfo infos[6]{};VkWriteDescriptorSet writes[6]{};
    auto cleanup=[&]{for(auto& b:buffers)b.destroy();};
    for(uint32_t i=0;i<6;++i){
        if(!buffers[i].createMapped(context,std::max(VkDeviceSize(16),sizes[i]),VK_BUFFER_USAGE_STORAGE_BUFFER_BIT)){error="Cannot allocate medium buffers";cleanup();return false;}
        if(inputs[i]&&sizes[i])buffers[i].write(inputs[i],sizes[i]);
        infos[i]={buffers[i].get(),0,VK_WHOLE_SIZE};writes[i]={VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        writes[i].dstSet=set_;writes[i].dstBinding=i;writes[i].descriptorCount=1;writes[i].descriptorType=VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;writes[i].pBufferInfo=&infos[i];
    }
    vkUpdateDescriptorSets(context.getDevice(),6,writes,0,nullptr);
    struct Push { uint32_t counts[4];float march[3];uint32_t maxSteps; } push{{uint32_t(scene.media.size()),uint32_t(scene.lights.size()),uint32_t(scene.opaque.size()),uint32_t(rays.size())},{settings.step,settings.shadowStep,settings.ambient},settings.maxSteps};
    auto cmd=commands.beginSingleTimeCommands();
    if(!cmd){error="Cannot allocate command buffer";cleanup();return false;}
    vkCmdBindPipeline(cmd,VK_PIPELINE_BIND_POINT_COMPUTE,pipeline_.getPipeline());
    vkCmdBindDescriptorSets(cmd,VK_PIPELINE_BIND_POINT_COMPUTE,pipeline_.getLayout(),0,1,&set_,0,nullptr);
    vkCmdPushConstants(cmd,pipeline_.getLayout(),VK_SHADER_STAGE_COMPUTE_BIT,0,sizeof(push),&push);
    vkCmdDispatch(cmd,(uint32_t(rays.size())+63)/64,1,1);
    VkMemoryBarrier barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER};barrier.srcAccessMask=VK_ACCESS_SHADER_WRITE_BIT;barrier.dstAccessMask=VK_ACCESS_HOST_READ_BIT;
    vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_PIPELINE_STAGE_HOST_BIT,0,1,&barrier,0,nullptr,0,nullptr);
    commands.endSingleTimeCommands(cmd);
    vmaInvalidateAllocation(context.getAllocator(),buffers[5].getVmaAllocation(),0,VK_WHOLE_SIZE);
    result.resize(rays.size());std::memcpy(result.data(),buffers[5].getMapped(),sizes[5]);cleanup();
    for(const auto& r:result)if(r.status.y!=0){error="Medium integration exceeded step or precision cap";result.clear();return false;}
    error.clear();return true;
}
}
