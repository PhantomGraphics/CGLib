#pragma once
#include "BillboardRenderer.h"
#include "CGLib/Text/Core/FontAtlas.h"
namespace Phantom::Annotation {
struct TextRequest {
    std::string_view text;
    Math::Vector3df position{0}; Math::Vector4df color{1}; Math::Vector2df anchor{0};
    Text::Alignment alignment=Text::Alignment::Left;
    bool screen=false,depthTest=true;
    SizeMode sizeMode=SizeMode::Pixels;
    float worldUnitsPerPixel=0.01f;
    int layer=0;
};
class TextRenderer {
public:
    bool create(const VKG::VulkanContext&,VkRenderPass,uint32_t frames,uint32_t glyphCapacity,
        const Text::FontFace&,float pixels,const std::vector<uint32_t>& vert,const std::vector<uint32_t>& frag,
        VkSampleCountFlagBits samples=VK_SAMPLE_COUNT_1_BIT);
    bool prepareFrame(uint32_t frame,const VKG::VulkanCommandPool&,const Camera&,std::span<const TextRequest>);
    void render(VkCommandBuffer cmd,uint32_t frame) const { renderer_.render(cmd,frame); }
    void destroy(VkDevice);
    bool isValid() const { return renderer_.isValid(); }
private:
    struct Page { VkImage image{}; VkDeviceMemory memory{}; VkImageView view{}; uint64_t revision{}; };
    static void release(VkDevice,Page&);
    const VKG::VulkanContext* context_{};
    Text::FontFace font_; Text::FontAtlas atlas_; float pixels_{};
    VkSampler sampler_{};
    std::vector<std::vector<Page>> pages_;
    BillboardRenderer renderer_;
};
}
