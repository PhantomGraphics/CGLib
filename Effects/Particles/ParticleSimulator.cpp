#include "ParticleSimulator.h"
#include <algorithm>
#include <cmath>
#include "CGLib/VulkanGraphics/VulkanContext.h"
#include "CGLib/VulkanGraphics/VulkanCommandPool.h"

namespace Phantom::Effects::Particles {

bool ParticleSimulator::create(const Phantom::VKG::VulkanContext& ctx, const Phantom::VKG::VulkanCommandPool& pool,
                                uint32_t maxParticles, uint32_t framesInFlight)
{
    if (!ctx.getDevice() || !maxParticles || maxParticles > 1000000) return false;
    if (isValid() || !framesInFlight || framesInFlight > 64 || shaders_.updateCompSpv.empty()) return false;
    emitter_.reset();
    framesInFlight_ = framesInFlight;
    VkDevice device = ctx.getDevice();

    if (!pool_.create(ctx, pool, maxParticles)) { destroy(ctx.getDevice()); return false; }

    // Descriptor set layout: binding 0 = particle SSBO (read/write), binding 1 = per-frame SimParams UBO.
    VkDescriptorSetLayoutBinding b0{};
    b0.binding         = 0;
    b0.descriptorType  = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    b0.descriptorCount = 1;
    b0.stageFlags      = VK_SHADER_STAGE_COMPUTE_BIT;

    VkDescriptorSetLayoutBinding b1{};
    b1.binding         = 1;
    b1.descriptorType  = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    b1.descriptorCount = 1;
    b1.stageFlags      = VK_SHADER_STAGE_COMPUTE_BIT;

    if (!dsl_.create(device, { b0, b1 })) { destroy(ctx.getDevice()); return false; }

    std::vector<VkDescriptorPoolSize> poolSizes = {
        { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, framesInFlight_ },
        { VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, framesInFlight_ },
    };
    if (!descPool_.create(device, poolSizes, framesInFlight_)) { destroy(ctx.getDevice()); return false; }

    std::vector<VkDescriptorSetLayout> layouts(framesInFlight_, dsl_.get());
    descSets_ = descPool_.allocateSets(device, layouts);
    if (descSets_.size()!=framesInFlight_) { destroy(device); return false; }

    simUBO_.resize(framesInFlight_);
    for (auto& ubo : simUBO_)
        if (!ubo.createMapped(ctx, sizeof(SimUBO), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT)) { destroy(device);return false; }

    for (uint32_t f = 0; f < framesInFlight_; ++f) {
        VkDescriptorBufferInfo particleInfo{ pool_.getBuffer(), 0, VK_WHOLE_SIZE };
        VkDescriptorBufferInfo uboInfo{ simUBO_[f].get(), 0, sizeof(SimUBO) };

        VkWriteDescriptorSet writes[2]{};
        writes[0].sType           = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[0].dstSet          = descSets_[f];
        writes[0].dstBinding      = 0;
        writes[0].descriptorCount = 1;
        writes[0].descriptorType  = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        writes[0].pBufferInfo     = &particleInfo;

        writes[1].sType           = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[1].dstSet          = descSets_[f];
        writes[1].dstBinding      = 1;
        writes[1].descriptorCount = 1;
        writes[1].descriptorType  = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
        writes[1].pBufferInfo     = &uboInfo;

        vkUpdateDescriptorSets(device, 2, writes, 0, nullptr);
    }

    Phantom::VKG::ComputePipelineConfig cfg{};
    cfg.compSpv             = shaders_.updateCompSpv;
    cfg.descriptorSetLayout = dsl_.get();
    if (!pipeline_.create(ctx, cfg)) { destroy(ctx.getDevice()); return false; }
    return true;
}

void ParticleSimulator::destroy(VkDevice device)
{
    pipeline_.destroy(device);
    for (auto& ubo : simUBO_) ubo.destroy(device);
    simUBO_.clear();
    descPool_.destroy(device);
    descSets_.clear();
    dsl_.destroy(device);
    pool_.destroy(device);
    framesInFlight_ = 0;
}

void ParticleSimulator::recordUpdate(VkCommandBuffer cmd, uint32_t frameIndex, float dt)
{
    const uint32_t maxParticles = pool_.getMaxParticles();
    if (!isValid() || frameIndex >= framesInFlight_ || !std::isfinite(dt) || dt <= 0 || maxParticles == 0)
        return;

    const EmitterParams&           p     = emitter_.params();
    const ParticleEmitter::EmitBatch batch = emitter_.update(dt, maxParticles);

    SimUBO ubo{};
    ubo.originDt    = glm::vec4(p.origin, dt);
    ubo.gravityDrag = glm::vec4(p.gravity, p.drag);
    ubo.initialColor = glm::vec4(p.initialColor, p.initialOpacity);
    ubo.endColor      = glm::vec4(p.endColor, p.endOpacity);
    ubo.speedParams   = glm::vec4(p.speed, p.speedVariance, p.lifeTime, p.size);
    ubo.counts        = glm::uvec4(maxParticles, batch.start, batch.count, batch.seed);
    ubo.shapeParams   = glm::vec4(p.shapeRadius, static_cast<float>(static_cast<uint32_t>(p.shape)), 0.f, 0.f);
    ubo.directionCos = glm::vec4(0.f, 1.f, 0.f, -1.f);
    if (std::isfinite(p.spreadAngleDegrees) && p.spreadAngleDegrees >= 0.f && p.spreadAngleDegrees < 180.f) {
        // Scale before normalizing to avoid overflow with large direction components.
        const auto axis = glm::abs(p.direction);
        const float scale = std::max({axis.x, axis.y, axis.z});
        if (scale > 0.f && std::isfinite(axis.x) && std::isfinite(axis.y) && std::isfinite(axis.z)) {
            const glm::vec3 scaled(p.direction.x / scale, p.direction.y / scale, p.direction.z / scale);
            ubo.directionCos = glm::vec4(glm::normalize(scaled), std::cos(glm::radians(p.spreadAngleDegrees)));
        }
    }
    const uint32_t groups = (maxParticles + 255u) / 256u;

    VkMemoryBarrier before{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    before.srcAccessMask=VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_SHADER_WRITE_BIT;
    before.dstAccessMask=VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_SHADER_WRITE_BIT;
    vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_VERTEX_SHADER_BIT|VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
        VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT|VK_PIPELINE_STAGE_TRANSFER_BIT,0,1,&before,0,nullptr,0,nullptr);
    // Written by the command buffer rather than through the mapping, so that each update
    // recorded with the same frameIndex keeps its own parameters.
    vkCmdUpdateBuffer(cmd, simUBO_[frameIndex].get(), 0, sizeof(ubo), &ubo);
    VkMemoryBarrier params{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    params.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;
    params.dstAccessMask=VK_ACCESS_UNIFORM_READ_BIT;
    vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
        0,1,&params,0,nullptr,0,nullptr);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline_.getPipeline());
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline_.getLayout(),
                            0, 1, &descSets_[frameIndex], 0, nullptr);
    vkCmdDispatch(cmd, groups, 1, 1);

    VkMemoryBarrier barrier{ VK_STRUCTURE_TYPE_MEMORY_BARRIER };
    barrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
    vkCmdPipelineBarrier(cmd,
        VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
        VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
        0, 1, &barrier, 0, nullptr, 0, nullptr);
}

} // namespace Phantom::Effects::Particles
