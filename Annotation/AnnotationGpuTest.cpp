#include "Core/TextRenderer.h"
#include "CGLib/VulkanGraphics/VulkanContext.h"
#include "CGLib/VulkanGraphics/VulkanCommandPool.h"
#include "CGLib/VulkanGraphics/VulkanOffscreen.h"
#include "CGLib/VulkanGraphics/VulkanImage.h"
#include "CGLib/VulkanGraphics/VulkanSampler.h"
#include "CGLib/VulkanGraphics/SpvLoader.h"
#include <gtest/gtest.h>
#define GLFW_INCLUDE_NONE
#include <GLFW/glfw3.h>
#define VMA_STATIC_VULKAN_FUNCTIONS 0
#define VMA_DYNAMIC_VULKAN_FUNCTIONS 1
#include <vk_mem_alloc.h>
using namespace Phantom;
class AnnotationGpuTest : public ::testing::Test {
protected:
    void SetUp() override {
        if(!glfwInit()) GTEST_SKIP()<<"GLFW unavailable";
        glfwWindowHint(GLFW_CLIENT_API,GLFW_NO_API); glfwWindowHint(GLFW_VISIBLE,GLFW_FALSE);
        window_=glfwCreateWindow(32,32,"Water GPU test",nullptr,nullptr);
        if(!window_ || !glfwVulkanSupported()) GTEST_SKIP()<<"Vulkan window unavailable";
        uint32_t count=0; const char** names=glfwGetRequiredInstanceExtensions(&count);
        if(!names) GTEST_SKIP()<<"Vulkan surface extensions unavailable";
        if(!ctx_.createInstance("Water GPU test",std::vector<const char*>(names,names+count),true))
            GTEST_SKIP()<<"Vulkan instance unavailable";
        if(glfwCreateWindowSurface(ctx_.getInstance(),window_,nullptr,&surface_)!=VK_SUCCESS)
            GTEST_SKIP()<<"Vulkan surface unavailable";
        if(!ctx_.initDevice(surface_)) GTEST_SKIP()<<"Vulkan device unavailable";
        ASSERT_TRUE(pool_.init(&ctx_,surface_));
    }
    void TearDown() override {
        pool_.destroy();
        if(surface_) vkDestroySurfaceKHR(ctx_.getInstance(),surface_,nullptr);
        ctx_.destroy(); if(window_) glfwDestroyWindow(window_); glfwTerminate();
    }
    GLFWwindow* window_=nullptr;
    VkSurfaceKHR surface_=VK_NULL_HANDLE;
    Phantom::VKG::VulkanContext ctx_;
    Phantom::VKG::VulkanCommandPool pool_;
};

TEST_F(AnnotationGpuTest, AlphaPixelsAndFrameReuse) {
    VKG::VulkanOffscreen target;
    ASSERT_TRUE(target.create(ctx_,64,64,VK_FORMAT_R8G8B8A8_UNORM,VK_FORMAT_D32_SFLOAT));
    VKG::VulkanSampler sampler;
    ASSERT_TRUE(sampler.create(ctx_.getDevice(),VK_FILTER_NEAREST));
    VkImage image{}; VkImageView view{}; VkDeviceMemory memory{};
    unsigned char red[]={255,0,0,128};
    ASSERT_TRUE(VKG::VulkanImage::createFromPixelsRGBA8(ctx_,pool_,red,1,1,false,image,memory,view));
    Annotation::BillboardRenderer renderer;
    auto vert=VKG::loadSPV(ANNOTATION_SHADER_DIR "/annotation.vert.spv"),frag=VKG::loadSPV(ANNOTATION_SHADER_DIR "/annotation.frag.spv");
    bool ok=renderer.create(ctx_,target.getRenderPass(),2,8,vert,frag);
    VKG::VulkanBuffer readback;
    ok=ok && readback.createMapped(ctx_,64*64*4,VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    Annotation::Camera camera; camera.viewport={64,64};
    Annotation::Billboard b; b.screen=true; b.position={32,32,0}; b.size={32,32}; b.texture={view,sampler.get()};
    for(unsigned i=0;i<4 && ok;++i) {
        ok=renderer.prepareFrame(i%2,camera,{&b,1}); if(!ok) break;
        auto cmd=pool_.beginSingleTimeCommands(); if(!cmd) {ok=false; break;}
        target.beginRenderPass(cmd,{0,0,0,1}); renderer.render(cmd,i%2); target.endRenderPass(cmd);
        VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        barrier.srcAccessMask=VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT; barrier.dstAccessMask=VK_ACCESS_TRANSFER_READ_BIT;
        barrier.oldLayout=VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL; barrier.newLayout=VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        barrier.srcQueueFamilyIndex=barrier.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED; barrier.image=target.getColorImage(); barrier.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};
        vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,0,0,nullptr,0,nullptr,1,&barrier);
        VkBufferImageCopy copy{}; copy.imageSubresource={VK_IMAGE_ASPECT_COLOR_BIT,0,0,1}; copy.imageExtent={64,64,1};
        vkCmdCopyImageToBuffer(cmd,target.getColorImage(),VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,readback.get(),1,&copy);
        ok=pool_.endSingleTimeCommands(cmd);
        if(ok) {
            ok=vmaInvalidateAllocation(ctx_.getAllocator(),readback.getVmaAllocation(),0,VK_WHOLE_SIZE)==VK_SUCCESS;
            const auto* bytes=static_cast<const unsigned char*>(readback.getMapped());
            EXPECT_NEAR(bytes[(32*64+32)*4],128,2); EXPECT_EQ(bytes[(32*64+32)*4+1],0); EXPECT_EQ(bytes[0],0);
        }
    }
    EXPECT_TRUE(ok);
    vkDeviceWaitIdle(ctx_.getDevice()); renderer.destroy(ctx_.getDevice()); readback.destroy();
    sampler.destroy(ctx_.getDevice()); vkDestroyImageView(ctx_.getDevice(),view,nullptr); vkDestroyImage(ctx_.getDevice(),image,nullptr); vkFreeMemory(ctx_.getDevice(),memory,nullptr); target.destroy(ctx_);
}

#include <fstream>
#include <iterator>
TEST_F(AnnotationGpuTest, TextAtlasUpdatesAcrossFrameSlots) {
    std::ifstream file(ANNOTATION_FIXTURE,std::ios::binary); std::vector<unsigned char> bytes{std::istreambuf_iterator<char>(file),{}};
    Text::FontFace font; ASSERT_TRUE(font.load(bytes));
    VKG::VulkanOffscreen target; ASSERT_TRUE(target.create(ctx_,64,64,VK_FORMAT_R8G8B8A8_UNORM,VK_FORMAT_D32_SFLOAT));
    Annotation::TextRenderer renderer;
    auto vert=VKG::loadSPV(ANNOTATION_SHADER_DIR "/annotation.vert.spv"),frag=VKG::loadSPV(ANNOTATION_SHADER_DIR "/annotation.frag.spv");
    bool ok=renderer.create(ctx_,target.getRenderPass(),2,128,font,20,vert,frag);
    Annotation::Camera camera; camera.viewport={64,64};
    for(unsigned i=0;i<8 && ok;++i) {
        Annotation::TextRequest request; request.screen=true; request.position={12,30,0}; request.text=i<2?"A":"B\xe6\x97\xa5";
        ok=renderer.prepareFrame(i%2,pool_,camera,{&request,1}); if(!ok) break;
        auto cmd=pool_.beginSingleTimeCommands(); if(!cmd) {ok=false; break;}
        target.beginRenderPass(cmd); renderer.render(cmd,i%2); target.endRenderPass(cmd); ok=pool_.endSingleTimeCommands(cmd);
    }
    EXPECT_TRUE(ok); vkDeviceWaitIdle(ctx_.getDevice()); renderer.destroy(ctx_.getDevice()); target.destroy(ctx_);
}
