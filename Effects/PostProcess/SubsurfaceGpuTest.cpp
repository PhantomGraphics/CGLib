#include "SubsurfaceEffect.h"
#include "CGLib/VulkanGraphics/VulkanContext.h"
#include "CGLib/VulkanGraphics/VulkanCommandPool.h"
#include "CGLib/VulkanGraphics/VulkanImage.h"
#include "CGLib/VulkanGraphics/SpvLoader.h"
#include <gtest/gtest.h>
#define GLFW_INCLUDE_NONE
#include <GLFW/glfw3.h>
#include <array>
#include <cstring>
#include <limits>
#define VMA_STATIC_VULKAN_FUNCTIONS 0
#define VMA_DYNAMIC_VULKAN_FUNCTIONS 1
#include <vk_mem_alloc.h>

using namespace Phantom::Effects::PostProcess;
class SubsurfaceGpuTest : public ::testing::Test {
protected:
    void SetUp() override {
        if (!glfwInit()) GTEST_SKIP() << "GLFW unavailable";
        glfwWindowHint(GLFW_CLIENT_API,GLFW_NO_API); glfwWindowHint(GLFW_VISIBLE,GLFW_FALSE);
        window = glfwCreateWindow(32,32,"SSS library test",nullptr,nullptr);
        if (!window || !glfwVulkanSupported()) GTEST_SKIP() << "Vulkan unavailable";
        uint32_t count = 0; const char** extensions = glfwGetRequiredInstanceExtensions(&count);
        if (!extensions || !ctx.createInstance("SSS test",std::vector<const char*>(extensions,extensions+count),true)) GTEST_SKIP();
        if (glfwCreateWindowSurface(ctx.getInstance(),window,nullptr,&surface) != VK_SUCCESS) GTEST_SKIP();
        if (!ctx.initDevice(surface)) GTEST_SKIP();
        ASSERT_TRUE(pool.init(&ctx,surface));
        ASSERT_TRUE(sampler.create(ctx.getDevice(),VK_FILTER_NEAREST,VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE));
    }
    void TearDown() override {
        if (ctx.getDevice()) {
            vkDeviceWaitIdle(ctx.getDevice()); effect.destroy(ctx.getDevice()); buffer.destroy(ctx.getDevice());
            sampler.destroy(ctx.getDevice());
            for (size_t i = 0; i < images.size(); ++i) {
                if (views[i]) vkDestroyImageView(ctx.getDevice(),views[i],nullptr);
                if (images[i]) vkDestroyImage(ctx.getDevice(),images[i],nullptr);
                if (memory[i]) vkFreeMemory(ctx.getDevice(),memory[i],nullptr);
            }
        }
        pool.destroy(); if (surface) vkDestroySurfaceKHR(ctx.getInstance(),surface,nullptr);
        ctx.destroy(); if (window) glfwDestroyWindow(window); glfwTerminate();
    }
    void Upload(const std::vector<SubsurfacePixel>& pixels,uint32_t width,uint32_t height) {
        for (size_t slot = 0; slot < 4; ++slot) {
            std::vector<float> data; data.reserve(pixels.size()*4);
            for (const auto& p : pixels) {
                const auto v = slot == 0 ? p.diffuse : slot == 1 ? p.specular : p.normal;
                if (slot == 3) data.insert(data.end(),{p.depth,p.mask,float(p.region),0.f});
                else data.insert(data.end(),{v.x,v.y,v.z,slot == 0 ? .7f : 1.f});
            }
            ASSERT_TRUE(Phantom::VKG::VulkanImage::createFromPixels(ctx,pool,reinterpret_cast<const uint8_t*>(data.data()),16,
                width,height,VK_FORMAT_R32G32B32A32_SFLOAT,false,images[slot],memory[slot],views[slot]));
        }
        ASSERT_TRUE(effect.setInputs(views[1],views[2],views[3],sampler.get()));
    }
    void ReadAndCompare(const std::vector<SubsurfacePixel>& pixels,uint32_t width,uint32_t height,
                        const SubsurfaceParams& params,const SubsurfaceProjection& projection,uint32_t frame) {
        ASSERT_TRUE(effect.setParams(params,projection));
        std::vector<Phantom::Math::Vector3df> expected;
        ASSERT_TRUE(scatterSubsurface(expected,pixels,width,height,params,projection));
        auto cmd = pool.beginSingleTimeCommands(); ASSERT_NE(cmd,VK_NULL_HANDLE);
        effect.apply(cmd,frame);
        VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        barrier.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT; barrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        barrier.oldLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL; barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.image = effect.getOutputImage(); barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};
        vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,0,0,nullptr,0,nullptr,1,&barrier);
        VkBufferImageCopy copy{}; copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT,0,0,1}; copy.imageExtent = {width,height,1};
        vkCmdCopyImageToBuffer(cmd,barrier.image,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,buffer.getBuffer(),1,&copy);
        VkBufferMemoryBarrier host{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};
        host.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT; host.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
        host.srcQueueFamilyIndex = host.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        host.buffer = buffer.getBuffer(); host.size = VK_WHOLE_SIZE;
        vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_HOST_BIT,0,0,nullptr,1,&host,0,nullptr);
        std::swap(barrier.oldLayout,barrier.newLayout); barrier.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT; barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,0,0,nullptr,0,nullptr,1,&barrier);
        ASSERT_TRUE(pool.endSingleTimeCommands(cmd));
        ASSERT_EQ(vmaInvalidateAllocation(ctx.getAllocator(),buffer.getVmaAllocation(),0,VK_WHOLE_SIZE),VK_SUCCESS);
        auto values = static_cast<const float*>(buffer.getMapped()); ASSERT_NE(values,nullptr);
        for (size_t i = 0; i < pixels.size(); ++i) {
            for (int c = 0; c < 3; ++c) EXPECT_NEAR(values[i*4+c],expected[i][c],2.e-5f) << i << " " << c;
            EXPECT_NEAR(values[i*4+3],.7f,1.e-6f);
        }
    }
    GLFWwindow* window = nullptr;
    VkSurfaceKHR surface = VK_NULL_HANDLE;
    Phantom::VKG::VulkanContext ctx;
    Phantom::VKG::VulkanCommandPool pool;
    Phantom::VKG::VulkanSampler sampler;
    Phantom::VKG::VulkanBuffer buffer;
    std::array<VkImage,4> images{}; std::array<VkImageView,4> views{}; std::array<VkDeviceMemory,4> memory{};
    SubsurfaceEffect effect;
};
TEST_F(SubsurfaceGpuTest, TwoPassReadbackMatchesCpuAndUnblurredSpecular) {
    constexpr uint32_t width = 23,height = 13;
    std::vector<SubsurfacePixel> pixels(width*height);
    for (uint32_t y = 0; y < height; ++y) for (uint32_t x = 0; x < width; ++x) {
        auto& p = pixels[y*width+x]; p.mask = x < 20 ? .75f : 0.f; p.region = x < 10 ? 1 : 2;
        p.depth = y < 7 ? 1.f : 1.2f;
        p.normal = y < 10 ? Phantom::Math::Vector3df(0,0,1) : Phantom::Math::Vector3df(0,1,0);
        p.diffuse = {float((x*7+y)%13)/3.f,float((x+y*3)%7)/4.f,float(x%3)};
        if (x == 8 && y == 4) p.specular = {4,5,6};
    }
    Upload(pixels,width,height);
    ASSERT_TRUE(buffer.createMapped(ctx,pixels.size()*16,VK_BUFFER_USAGE_TRANSFER_DST_BIT));
    effect.setShaders({Phantom::VKG::loadSPV(SSS_VERTEX_SHADER),Phantom::VKG::loadSPV(SSS_FRAGMENT_SHADER)});
    ASSERT_TRUE(effect.init({&ctx,&pool,{width,height},2},views[0],sampler.get()));
    ASSERT_FALSE(effect.setInputs(views[1],views[2],views[3],sampler.get()));
    SubsurfaceParams p; p.radius = {.25f,.12f,0.f}; p.depthTolerance = .05f;
    ReadAndCompare(pixels,width,height,p,{},0);
    SubsurfaceProjection projection; projection.orthographic = true; projection.scaleX = 1.5f; projection.scaleY = 2.f;
    ReadAndCompare(pixels,width,height,p,projection,1);
    p.strength = 0.f; ReadAndCompare(pixels,width,height,p,projection,0);
    // Changing parameters across frames must update both passes, not stale UBOs.
    p.strength = 1.f; p.radius = {.1f,.3f,.2f}; ReadAndCompare(pixels,width,height,p,{},1);
    p.radius = {std::numeric_limits<float>::max(),0.f,.02f};
    projection.scaleX = std::numeric_limits<float>::max();
    ReadAndCompare(pixels,width,height,p,projection,0);
}
TEST_F(SubsurfaceGpuTest, FailedInitializationRollsBackAndCanRetry) {
    std::vector<SubsurfacePixel> pixels(4);
    Upload(pixels,2,2);
    PostEffectContext setup{&ctx,&pool,{2,2},1};
    EXPECT_FALSE(effect.init(setup,views[0],sampler.get())); // missing shaders
    EXPECT_EQ(effect.getOutputView(),VK_NULL_HANDLE);
    effect.setShaders({Phantom::VKG::loadSPV(SSS_VERTEX_SHADER),Phantom::VKG::loadSPV(SSS_FRAGMENT_SHADER)});
    EXPECT_TRUE(effect.init(setup,views[0],sampler.get()));
    EXPECT_FALSE(effect.init(setup,views[0],sampler.get()));
    effect.destroy(ctx.getDevice()); effect.destroy(ctx.getDevice());
}
