#pragma once
#include "CGLib/Math/Core/Matrix4d.h"
#include "CGLib/Math/Core/Vector2d.h"
#include "CGLib/Math/Core/Vector3d.h"
#include "CGLib/Math/Core/Vector4d.h"
#include "CGLib/VulkanGraphics/VulkanBuffer.h"
#include "CGLib/VulkanGraphics/VulkanPipeline.h"
#include "CGLib/VulkanGraphics/VulkanDescriptorPool.h"
#include <span>
#include <memory>
namespace Phantom::Annotation {
enum class Facing { Camera, Axis };
enum class SizeMode { World, Pixels };
struct TextureRef { VkImageView view{}; VkSampler sampler{}; };
struct Billboard {
    Math::Vector3df position{0}; Math::Vector2df size{1},anchor{0.5f};
    Math::Vector4df color{1},uv{0,0,1,1}; Math::Vector3df axis{0,1,0};
    TextureRef texture;
    Facing facing=Facing::Camera; SizeMode sizeMode=SizeMode::World;
    bool depthTest=true,additive=false,screen=false;
    int layer=0;
    float rotation=0; // radians about the anchor, clockwise as seen on screen
};
struct Camera { Math::Matrix4df view{1},projection{1}; Math::Vector2df viewport{1}; };
class BillboardRenderer {
public:
    bool create(const VKG::VulkanContext&,VkRenderPass,uint32_t frames,uint32_t capacity,
                const std::vector<uint32_t>& vert,const std::vector<uint32_t>& frag,VkSampleCountFlagBits samples=VK_SAMPLE_COUNT_1_BIT);
    // Caller must wait for this frame's fence; textures must remain alive through submission.
    bool prepareFrame(uint32_t frame,const Camera&,std::span<const Billboard>);
    void render(VkCommandBuffer,uint32_t frame) const;
    void destroy(VkDevice);
    bool isValid() const { return pipelines_[0].getPipeline()!=VK_NULL_HANDLE; }
private:
    struct Vertex { Math::Vector4df clip,color; Math::Vector2df uv; };
    struct Draw { uint32_t first,pipeline; VkDescriptorSet descriptor; uint32_t count=6; };
    const VKG::VulkanContext* context_{};
    uint32_t capacity_{};
    VKG::VulkanDescriptorSetLayout layout_;
    VKG::VulkanPipeline pipelines_[4];
    struct Frame { VKG::VulkanBuffer vertices; std::unique_ptr<VKG::VulkanDescriptorPool> pool; std::vector<Draw> draws; };
    std::vector<Frame> frames_;
};
}
