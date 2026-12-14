#include "VulkanTestFixture.h"
#include "../VulkanImage.h"
#include "../VulkanBuffer.h"
#include "../detail/NormalMip.h"
#include "../detail/MaskMip.h"
#define VMA_STATIC_VULKAN_FUNCTIONS 0
#define VMA_DYNAMIC_VULKAN_FUNCTIONS 1
#include <vk_mem_alloc.h>

using Phantom::VKG::VulkanImage;

using VulkanImageTest = VulkanTestFixture;

TEST(MaskMip, PreservesBaseAndRejectsInvalidInputWithoutChangingOutput) {
    const uint8_t pixels[]={255,0,0,255,0,255,0,0};
    std::vector<Phantom::VKG::detail::ImageMipLevel> levels;
    ASSERT_TRUE(Phantom::VKG::detail::buildMaskMipChain(pixels,2,1,.5f,levels));
    EXPECT_EQ(levels[0].pixels,(std::vector<uint8_t>(pixels,pixels+8)));
    EXPECT_EQ(levels[1].pixels[0],255); EXPECT_EQ(levels[1].pixels[1],0);
    EXPECT_FALSE(Phantom::VKG::detail::buildMaskMipChain(nullptr,2,1,.5f,levels));
    EXPECT_FALSE(Phantom::VKG::detail::buildMaskMipChain(pixels,2,1,-1.f,levels));
    EXPECT_EQ(levels.size(),2u);
}
TEST(MaskMip, ExtendsEdgeColorWithoutInventingAlpha) {
    const uint8_t pixels[]={255,0,0,255,255,0,0,255,0,255,0,0,0,255,0,0};
    std::vector<Phantom::VKG::detail::ImageMipLevel> levels;
    ASSERT_TRUE(Phantom::VKG::detail::buildMaskMipChain(pixels,4,1,.5f,levels));
    EXPECT_EQ(levels[1].pixels,(std::vector<uint8_t>{255,0,0,255,255,0,0,0}));
}
TEST(MaskMip, PreservesCoverageAndIncludesOddBordersInLinearColor) {
    std::vector<uint8_t> pixels(4*4*4,0);
    // Two 2x2 footprints with 3 opaque texels, two with 1: 50% base coverage.
    for(int block=0;block<4;++block) for(int j=0;j<(block<2 ? 3:1);++j) {
        const int x=(block%2)*2+j%2,y=(block/2)*2+j/2;
        pixels[(y*4+x)*4]=255; pixels[(y*4+x)*4+3]=255;
    }
    std::vector<Phantom::VKG::detail::ImageMipLevel> levels;
    ASSERT_TRUE(Phantom::VKG::detail::buildMaskMipChain(pixels.data(),4,4,.8f,levels));
    int hits=0; for(int i=0;i<4;i++) hits+=levels[1].pixels[i*4+3]/255.>=.8f;
    EXPECT_EQ(hits,2); // ordinary averaging loses all four texels at this threshold
    const uint8_t odd[]={0,0,0,255,0,0,0,255,255,255,255,255};
    ASSERT_TRUE(Phantom::VKG::detail::buildMaskMipChain(odd,3,1,.5f,levels));
    EXPECT_NEAR(levels[1].pixels[0],156,1); EXPECT_EQ(levels[1].pixels[3],255);
    const uint8_t empty[]={255,0,255,0};
    ASSERT_TRUE(Phantom::VKG::detail::buildMaskMipChain(empty,1,1,.5f,levels));
    EXPECT_EQ(levels.size(),1u);
}

TEST(NormalMip, NormalizesVectorMeansAndPreservesBase) {
    const std::vector<uint8_t> pixels={255,128,128,9,128,128,255,8};
    std::vector<Phantom::VKG::detail::NormalMipLevel> levels;
    ASSERT_TRUE(Phantom::VKG::detail::buildNormalMipChain(pixels.data(),2,1,levels));
    ASSERT_EQ(levels.size(),2u); EXPECT_EQ(levels[0].pixels,pixels);
    EXPECT_NEAR(levels[1].pixels[0],218,1); EXPECT_NEAR(levels[1].pixels[1],128,1);
    EXPECT_NEAR(levels[1].pixels[2],218,1); EXPECT_EQ(levels[1].pixels[3],255);
    EXPECT_FALSE(Phantom::VKG::detail::buildNormalMipChain(nullptr,2,1,levels)); EXPECT_EQ(levels.size(),2u);
}
TEST(NormalMip, IncludesOddBorderAndCancellingNormals) {
    const uint8_t pixels[]={255,128,128,255,255,128,128,255,128,128,255,255};
    std::vector<Phantom::VKG::detail::NormalMipLevel> levels;
    ASSERT_TRUE(Phantom::VKG::detail::buildNormalMipChain(pixels,3,1,levels));
    ASSERT_EQ(levels.size(),2u); EXPECT_GT(levels[1].pixels[2],175); EXPECT_GT(levels[1].pixels[0],235);
    const uint8_t opposite[]={255,128,128,255,0,127,127,255};
    ASSERT_TRUE(Phantom::VKG::detail::buildNormalMipChain(opposite,1,2,levels));
    EXPECT_EQ(levels[1].pixels,(std::vector<uint8_t>{128,128,255,255}));
}
TEST_F(VulkanImageTest, NormalMipUploadReadbackMatchesVectorFilteredLevels) {
    const uint8_t xz[]={255,128,128,255,128,128,255,255};
    std::vector<uint8_t> pixels; for(int i=0;i<4;++i) pixels.insert(pixels.end(),xz,xz+8);
    std::vector<Phantom::VKG::detail::NormalMipLevel> levels;
    ASSERT_TRUE(Phantom::VKG::detail::buildNormalMipChain(pixels.data(),4,2,levels));
    VkImage image{}; VkDeviceMemory memory{}; VkImageView view{}; uint32_t mips=0;
    ASSERT_TRUE(VulkanImage::createFromNormalPixelsRGBA8(ctx_,pool_,pixels.data(),4,2,image,memory,view,&mips));
    EXPECT_EQ(mips,3u);
    const auto metrics=ctx_.normalMipUploadMetrics();
    EXPECT_EQ(metrics.uploads,1u); EXPECT_EQ(metrics.mipBytes,44u); EXPECT_EQ(metrics.largestMipChainBytes,44u);
    EXPECT_GE(metrics.generationCpuMs,0); EXPECT_GE(metrics.transferHostMs,0);
    std::vector<VkBufferImageCopy> regions; std::vector<uint8_t> expected;
    for(uint32_t i=0;i<levels.size();++i) {
        VkBufferImageCopy region{}; region.bufferOffset=expected.size(); region.imageSubresource={VK_IMAGE_ASPECT_COLOR_BIT,i,0,1};
        region.imageExtent={levels[i].width,levels[i].height,1}; regions.push_back(region);
        expected.insert(expected.end(),levels[i].pixels.begin(),levels[i].pixels.end());
    }
    Phantom::VKG::VulkanBuffer readback;
    ASSERT_TRUE(readback.createMapped(ctx_,expected.size(),VK_BUFFER_USAGE_TRANSFER_DST_BIT));
    auto cmd=pool_.beginSingleTimeCommands(); ASSERT_NE(cmd,VK_NULL_HANDLE);
    VkImageMemoryBarrier barrier{}; barrier.sType=VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    barrier.oldLayout=VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL; barrier.newLayout=VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    barrier.srcQueueFamilyIndex=barrier.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
    barrier.image=image; barrier.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,mips,0,1};
    barrier.srcAccessMask=VK_ACCESS_SHADER_READ_BIT; barrier.dstAccessMask=VK_ACCESS_TRANSFER_READ_BIT;
    vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,0,0,nullptr,0,nullptr,1,&barrier);
    vkCmdCopyImageToBuffer(cmd,image,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,readback.get(),uint32_t(regions.size()),regions.data());
    ASSERT_TRUE(pool_.endSingleTimeCommands(cmd));
    ASSERT_EQ(vmaInvalidateAllocation(ctx_.getAllocator(),readback.getVmaAllocation(),0,VK_WHOLE_SIZE),VK_SUCCESS);
    const auto* actual=static_cast<const uint8_t*>(readback.getMapped());
    EXPECT_EQ(std::vector<uint8_t>(actual,actual+expected.size()),expected);
    readback.destroy(); vkDestroyImageView(ctx_.getDevice(),view,nullptr);
    vkDestroyImage(ctx_.getDevice(),image,nullptr); vkFreeMemory(ctx_.getDevice(),memory,nullptr);
}
TEST_F(VulkanImageTest, MaskMipUploadReadbackMatchesCoverageFilteredLevels) {
    const uint8_t xz[]={255,128,128,255,128,128,255,255};
    std::vector<uint8_t> pixels; for(int i=0;i<4;++i) pixels.insert(pixels.end(),xz,xz+8);
    std::vector<Phantom::VKG::detail::NormalMipLevel> levels;
    ASSERT_TRUE(Phantom::VKG::detail::buildMaskMipChain(pixels.data(),4,2,.8f,levels));
    VkImage image{}; VkDeviceMemory memory{}; VkImageView view{}; uint32_t mips=0;
    ASSERT_TRUE(VulkanImage::createFromMaskPixelsRGBA8(ctx_,pool_,pixels.data(),4,2,.8f,image,memory,view,&mips));
    EXPECT_EQ(mips,3u);
    std::vector<VkBufferImageCopy> regions; std::vector<uint8_t> expected;
    for(uint32_t i=0;i<levels.size();++i) {
        VkBufferImageCopy region{}; region.bufferOffset=expected.size(); region.imageSubresource={VK_IMAGE_ASPECT_COLOR_BIT,i,0,1};
        region.imageExtent={levels[i].width,levels[i].height,1}; regions.push_back(region);
        expected.insert(expected.end(),levels[i].pixels.begin(),levels[i].pixels.end());
    }
    Phantom::VKG::VulkanBuffer readback;
    ASSERT_TRUE(readback.createMapped(ctx_,expected.size(),VK_BUFFER_USAGE_TRANSFER_DST_BIT));
    auto cmd=pool_.beginSingleTimeCommands(); ASSERT_NE(cmd,VK_NULL_HANDLE);
    VkImageMemoryBarrier barrier{}; barrier.sType=VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    barrier.oldLayout=VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL; barrier.newLayout=VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    barrier.srcQueueFamilyIndex=barrier.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
    barrier.image=image; barrier.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,mips,0,1};
    barrier.srcAccessMask=VK_ACCESS_SHADER_READ_BIT; barrier.dstAccessMask=VK_ACCESS_TRANSFER_READ_BIT;
    vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,0,0,nullptr,0,nullptr,1,&barrier);
    vkCmdCopyImageToBuffer(cmd,image,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,readback.get(),uint32_t(regions.size()),regions.data());
    ASSERT_TRUE(pool_.endSingleTimeCommands(cmd));
    ASSERT_EQ(vmaInvalidateAllocation(ctx_.getAllocator(),readback.getVmaAllocation(),0,VK_WHOLE_SIZE),VK_SUCCESS);
    const auto* actual=static_cast<const uint8_t*>(readback.getMapped());
    EXPECT_EQ(std::vector<uint8_t>(actual,actual+expected.size()),expected);
    readback.destroy(); vkDestroyImageView(ctx_.getDevice(),view,nullptr);
    vkDestroyImage(ctx_.getDevice(),image,nullptr); vkFreeMemory(ctx_.getDevice(),memory,nullptr);
}
TEST_F(VulkanImageTest, NormalMipUploadFailureClearsHandles) {
    const uint8_t pixels[]={128,128,255,255}; Phantom::VKG::VulkanCommandPool invalid;
    VkImage image{}; VkDeviceMemory memory{}; VkImageView view{};
    EXPECT_FALSE(VulkanImage::createFromNormalPixelsRGBA8(ctx_,invalid,pixels,1,1,image,memory,view));
    EXPECT_EQ(image,VK_NULL_HANDLE); EXPECT_EQ(memory,VK_NULL_HANDLE); EXPECT_EQ(view,VK_NULL_HANDLE);
    EXPECT_FALSE(VulkanImage::createFromNormalPixelsRGBA8(ctx_,pool_,nullptr,1,1,image,memory,view));
    EXPECT_EQ(ctx_.normalMipUploadMetrics().uploads,0u);
}

TEST_F(VulkanImageTest, UploadWithUninitializedPoolLeavesOutputsNull) {
    Phantom::VKG::VulkanCommandPool invalidPool;
    const uint8_t pixels[24] = {};
    VkImage image = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    EXPECT_FALSE(VulkanImage::createFromPixelsRGBA8(ctx_, invalidPool, pixels, 1, 1,
        false, image, memory, view));
    EXPECT_EQ(image, VK_NULL_HANDLE);
    EXPECT_EQ(memory, VK_NULL_HANDLE);
    EXPECT_EQ(view, VK_NULL_HANDLE);
    EXPECT_FALSE(VulkanImage::createCubeFromFacesRGBA8(ctx_, invalidPool, pixels, 1,
        image, memory, view));
    EXPECT_EQ(image, VK_NULL_HANDLE);
    EXPECT_EQ(memory, VK_NULL_HANDLE);
    EXPECT_EQ(view, VK_NULL_HANDLE);
    EXPECT_FALSE(VulkanImage::createZeroArrayTexture(ctx_, invalidPool, VK_FORMAT_R32_SFLOAT,
        image, memory, view));
    EXPECT_EQ(image, VK_NULL_HANDLE);
    EXPECT_EQ(memory, VK_NULL_HANDLE);
    EXPECT_EQ(view, VK_NULL_HANDLE);
}

TEST_F(VulkanImageTest, CreateAndCreateView) {
    VkImage image = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;

    EXPECT_TRUE(VulkanImage::create(ctx_, 4, 4, VK_FORMAT_R8G8B8A8_UNORM,
                        VK_IMAGE_TILING_OPTIMAL,
                        VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                        VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
                        image, memory));

    EXPECT_NE(image, VK_NULL_HANDLE);
    EXPECT_NE(memory, VK_NULL_HANDLE);

    VkImageView view = VulkanImage::createView(ctx_.getDevice(), image,
                                               VK_FORMAT_R8G8B8A8_UNORM,
                                               VK_IMAGE_ASPECT_COLOR_BIT);
    EXPECT_NE(view, VK_NULL_HANDLE);

    vkDestroyImageView(ctx_.getDevice(), view, nullptr);
    vkDestroyImage(ctx_.getDevice(), image, nullptr);
    vkFreeMemory(ctx_.getDevice(), memory, nullptr);
}

namespace {
void destroyUploaded(Phantom::VKG::VulkanContext& ctx, VkImage image, VkDeviceMemory memory, VkImageView view) {
    vkDestroyImageView(ctx.getDevice(), view, nullptr);
    vkDestroyImage(ctx.getDevice(), image, nullptr);
    vkFreeMemory(ctx.getDevice(), memory, nullptr);
}
} // namespace

TEST_F(VulkanImageTest, CreateFromPixelsRGBA8SingleLevel) {
    const uint8_t white[4] = {255, 255, 255, 255};
    VkImage image = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    uint32_t mips = 0;
    ASSERT_TRUE(VulkanImage::createFromPixelsRGBA8(ctx_, pool_, white, 1, 1, false, image, memory, view, &mips));
    EXPECT_NE(image, VK_NULL_HANDLE);
    EXPECT_NE(memory, VK_NULL_HANDLE);
    EXPECT_NE(view, VK_NULL_HANDLE);
    EXPECT_EQ(mips, 1u);
    destroyUploaded(ctx_, image, memory, view);
}

TEST_F(VulkanImageTest, CreateFromPixelsRGBA8BuildsMipChain) {
    std::vector<uint8_t> pixels(8u * 4u * 4u, 128);
    VkImage image = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    uint32_t mips = 0;
    ASSERT_TRUE(VulkanImage::createFromPixelsRGBA8(ctx_, pool_, pixels.data(), 8, 4, true, image, memory, view, &mips));
    // 8x4 -> 8,4,2,1 = 4 levels, unless the device cannot linearly blit RGBA8 (then 1).
    EXPECT_TRUE(mips == 4u || mips == 1u) << "mips=" << mips;
    destroyUploaded(ctx_, image, memory, view);
}

TEST_F(VulkanImageTest, CreateFromPixelsRGBA8RejectsBadInputAndLeavesNullHandles) {
    const uint8_t px[4] = {1, 2, 3, 4};
    VkImage image = reinterpret_cast<VkImage>(uintptr_t(1)); // must be reset, not trusted
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    EXPECT_FALSE(VulkanImage::createFromPixelsRGBA8(ctx_, pool_, nullptr, 1, 1, false, image, memory, view));
    EXPECT_EQ(image, VK_NULL_HANDLE);
    EXPECT_FALSE(VulkanImage::createFromPixelsRGBA8(ctx_, pool_, px, 0, 1, false, image, memory, view));
    EXPECT_EQ(view, VK_NULL_HANDLE);
}

TEST_F(VulkanImageTest, CreateCubeFromFacesRGBA8) {
    std::vector<uint8_t> faces(6u * 2u * 2u * 4u, 200);
    VkImage image = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    ASSERT_TRUE(VulkanImage::createCubeFromFacesRGBA8(ctx_, pool_, faces.data(), 2, image, memory, view));
    EXPECT_NE(image, VK_NULL_HANDLE);
    EXPECT_NE(memory, VK_NULL_HANDLE);
    EXPECT_NE(view, VK_NULL_HANDLE);
    destroyUploaded(ctx_, image, memory, view);
}

TEST_F(VulkanImageTest, CreateCubeFromFacesRGBA8RejectsBadInput) {
    VkImage image = reinterpret_cast<VkImage>(uintptr_t(1));
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    const uint8_t px[24] = {};
    EXPECT_FALSE(VulkanImage::createCubeFromFacesRGBA8(ctx_, pool_, nullptr, 1, image, memory, view));
    EXPECT_EQ(image, VK_NULL_HANDLE);
    EXPECT_FALSE(VulkanImage::createCubeFromFacesRGBA8(ctx_, pool_, px, 0, image, memory, view));
    EXPECT_EQ(view, VK_NULL_HANDLE);
}

TEST_F(VulkanImageTest, CreateFromPixelsTwoChannelSnorm) {
    std::vector<uint8_t> texels(4u * 4u * 2u, 64);
    VkImage image = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    uint32_t mips = 0;
    ASSERT_TRUE(VulkanImage::createFromPixels(ctx_, pool_, texels.data(), 2, 4, 4,
                                              VK_FORMAT_R8G8_SNORM, false, image, memory, view, &mips));
    EXPECT_EQ(mips, 1u);
    EXPECT_NE(view, VK_NULL_HANDLE);
    destroyUploaded(ctx_, image, memory, view);

    EXPECT_FALSE(VulkanImage::createFromPixels(ctx_, pool_, texels.data(), 0, 4, 4,
                                               VK_FORMAT_R8G8_SNORM, false, image, memory, view));
    EXPECT_EQ(image, VK_NULL_HANDLE);
}

TEST_F(VulkanImageTest, CreateCubeFromFacesFloatFormat) {
    std::vector<float> faces(6u * 1u * 1u * 4u, 0.25f);
    VkImage image = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    ASSERT_TRUE(VulkanImage::createCubeFromFaces(ctx_, pool_, reinterpret_cast<const uint8_t*>(faces.data()),
                                                 4 * sizeof(float), 1, VK_FORMAT_R32G32B32A32_SFLOAT,
                                                 image, memory, view));
    EXPECT_NE(view, VK_NULL_HANDLE);
    destroyUploaded(ctx_, image, memory, view);
}
