// GPU raymarcher / sun-transmittance compute vs the CPU reference (VolumeScattering).
// Needs a real Vulkan device; see VulkanTestFixture.

#include "VulkanTestFixture.h"

#include "../VolumeRaymarchGpu.h"
#include "../VolumePBVRGpu.h"
#include "../../../VulkanGraphics/SpvResolver.h"

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>

using namespace Phantom::Volume;
using namespace Phantom::VKG;
namespace VS = Phantom::Volume::VolumeScattering;

namespace
{
constexpr VkFormat kTargetFormat = VK_FORMAT_R16G16B16A16_SFLOAT;
constexpr uint32_t kW = 32, kH = 32;

float halfToFloat(uint16_t h)
{
  const uint32_t sign = (h >> 15) & 1, exp = (h >> 10) & 0x1f, man = h & 0x3ff;
  float v;
  if (exp == 0) v = std::ldexp(static_cast<float>(man), -24);
  else if (exp == 31) v = man ? NAN : INFINITY;
  else v = std::ldexp(static_cast<float>(man | 0x400), static_cast<int>(exp) - 25);
  return sign ? -v : v;
}

ScalarGrid3d makeBlob(uint32_t n, float peak)
{
  ScalarGridDesc d;
  d.nx = d.ny = d.nz = n;
  d.cellSize = 1.0f;
  ScalarGrid3d g(d);
  const float c = 0.5f * static_cast<float>(n), r = 0.4f * static_cast<float>(n);
  for (uint32_t k = 0; k < n; ++k)
    for (uint32_t j = 0; j < n; ++j)
      for (uint32_t i = 0; i < n; ++i) {
        const glm::vec3 p = g.cellCenter(i, j, k) - glm::vec3(c);
        const float q = glm::length(p) / r;
        g.at(i, j, k) = q < 1.0f ? peak * (1.0f - q * q) : 0.0f;
      }
  return g;
}

// Small RGBA16F render target with a TRANSFER_SRC final layout, for reading the raymarch back.
struct Target {
  VkImage image = VK_NULL_HANDLE;
  VkDeviceMemory memory = VK_NULL_HANDLE;
  VkImageView view = VK_NULL_HANDLE;
  VkRenderPass renderPass = VK_NULL_HANDLE;
  VkFramebuffer framebuffer = VK_NULL_HANDLE;

  bool create(const VulkanContext& ctx)
  {
    VkDevice device = ctx.getDevice();
    VkImageCreateInfo ci{};
    ci.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    ci.imageType = VK_IMAGE_TYPE_2D;
    ci.format = kTargetFormat;
    ci.extent = { kW, kH, 1 };
    ci.mipLevels = ci.arrayLayers = 1;
    ci.samples = VK_SAMPLE_COUNT_1_BIT;
    ci.tiling = VK_IMAGE_TILING_OPTIMAL;
    ci.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (vkCreateImage(device, &ci, nullptr, &image) != VK_SUCCESS) return false;
    VkMemoryRequirements req;
    vkGetImageMemoryRequirements(device, image, &req);
    auto type = ctx.findMemoryType(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (!type) return false;
    VkMemoryAllocateInfo ai{ VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, req.size, *type };
    if (vkAllocateMemory(device, &ai, nullptr, &memory) != VK_SUCCESS) return false;
    vkBindImageMemory(device, image, memory, 0);
    VkImageViewCreateInfo vi{};
    vi.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    vi.image = image;
    vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
    vi.format = kTargetFormat;
    vi.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
    if (vkCreateImageView(device, &vi, nullptr, &view) != VK_SUCCESS) return false;

    VkAttachmentDescription att{};
    att.format = kTargetFormat;
    att.samples = VK_SAMPLE_COUNT_1_BIT;
    att.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    att.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    att.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    att.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    att.finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    VkAttachmentReference ref{ 0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
    VkSubpassDescription sub{};
    sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    sub.colorAttachmentCount = 1;
    sub.pColorAttachments = &ref;
    VkRenderPassCreateInfo rp{};
    rp.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
    rp.attachmentCount = 1;
    rp.pAttachments = &att;
    rp.subpassCount = 1;
    rp.pSubpasses = &sub;
    if (vkCreateRenderPass(device, &rp, nullptr, &renderPass) != VK_SUCCESS) return false;
    VkFramebufferCreateInfo fb{};
    fb.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
    fb.renderPass = renderPass;
    fb.attachmentCount = 1;
    fb.pAttachments = &view;
    fb.width = kW;
    fb.height = kH;
    fb.layers = 1;
    return vkCreateFramebuffer(device, &fb, nullptr, &framebuffer) == VK_SUCCESS;
  }

  void destroy(const VulkanContext& ctx)
  {
    VkDevice device = ctx.getDevice();
    if (framebuffer) vkDestroyFramebuffer(device, framebuffer, nullptr);
    if (renderPass) vkDestroyRenderPass(device, renderPass, nullptr);
    if (view) vkDestroyImageView(device, view, nullptr);
    if (image) vkDestroyImage(device, image, nullptr);
    if (memory) vkFreeMemory(device, memory, nullptr);
    *this = Target();
  }
};

class VolumeRaymarchGpuTest : public VulkanTestFixture {
protected:
  void SetUp() override
  {
    VulkanTestFixture::SetUp();
    if (::testing::Test::HasFatalFailure()) return;
    if (!Volume3dImage::isSupported(ctx_)) {
      GTEST_SKIP() << "R32_SFLOAT 3D linear/storage not supported on this device";
    }
    ASSERT_TRUE(target_.create(ctx_));
    VolumeRaymarchGpu::Config cfg;
    cfg.fullscreenVertSpv = loadSPVRepo("shaders/volume_fullscreen.vert.spv");
    cfg.raymarchFragSpv = loadSPVRepo("shaders/volume_raymarch.frag.spv");
    cfg.sunTransmittanceCompSpv = loadSPVRepo("shaders/volume_sun_transmittance.comp.spv");
    ASSERT_FALSE(cfg.raymarchFragSpv.empty()) << "shaders missing next to the test binary";
    cfg.renderPass = target_.renderPass;
    ASSERT_TRUE(gpu_.create(ctx_, pool_, cfg));
    ASSERT_TRUE(createPbvr(1u << 20));
    ready_ = true;
  }

  void TearDown() override
  {
    if (ctx_.getDevice()) vkDeviceWaitIdle(ctx_.getDevice());
    if (ready_) {
      pbvr_.destroy(ctx_);
      gpu_.destroy(ctx_);
      target_.destroy(ctx_);
    }
    VulkanTestFixture::TearDown();
  }

  bool createPbvr(uint32_t capacity)
  {
    VolumePBVRGpu::Config pc;
    pc.generateCompSpv = loadSPVRepo("shaders/volume_pbvr_generate.comp.spv");
    pc.pointVertSpv = loadSPVRepo("shaders/volume_pbvr_point.vert.spv");
    pc.pointFragSpv = loadSPVRepo("shaders/volume_pbvr_point.frag.spv");
    pc.accumulateCompSpv = loadSPVRepo("shaders/volume_pbvr_accumulate.comp.spv");
    pc.fullscreenVertSpv = loadSPVRepo("shaders/volume_fullscreen.vert.spv");
    pc.compositeFragSpv = loadSPVRepo("shaders/volume_pbvr_composite.frag.spv");
    pc.compositeRenderPass = target_.renderPass;
    pc.depthFormat = depthFormat_;
    pc.particleCapacity = capacity;
    return pbvr_.create(ctx_, pool_, pc) && pbvr_.setViewport(ctx_, pool_, kW, kH);
  }

  // RGBA16F target -> host texels (kW*kH*4 half floats).
  std::vector<uint16_t> readTexels()
  {
    VkDevice device = ctx_.getDevice();
    const VkDeviceSize bytes = static_cast<VkDeviceSize>(kW) * kH * 8;
    VkBuffer buf = VK_NULL_HANDLE;
    VkDeviceMemory mem = VK_NULL_HANDLE;
    VkBufferCreateInfo bi{ VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, nullptr, 0, bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                           VK_SHARING_MODE_EXCLUSIVE, 0, nullptr };
    vkCreateBuffer(device, &bi, nullptr, &buf);
    VkMemoryRequirements req;
    vkGetBufferMemoryRequirements(device, buf, &req);
    auto type = ctx_.findMemoryType(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    VkMemoryAllocateInfo mai{ VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, req.size, *type };
    vkAllocateMemory(device, &mai, nullptr, &mem);
    vkBindBufferMemory(device, buf, mem, 0);
    VkCommandBuffer cmd = pool_.beginSingleTimeCommands();
    VkBufferImageCopy region{};
    region.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
    region.imageExtent = { kW, kH, 1 };
    vkCmdCopyImageToBuffer(cmd, target_.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buf, 1, &region);
    pool_.endSingleTimeCommands(cmd);
    void* mapped = nullptr;
    vkMapMemory(device, mem, 0, bytes, 0, &mapped);
    std::vector<uint16_t> texels(static_cast<size_t>(kW) * kH * 4);
    std::memcpy(texels.data(), mapped, bytes);
    vkUnmapMemory(device, mem);
    vkDestroyBuffer(device, buf, nullptr);
    vkFreeMemory(device, mem, nullptr);
    return texels;
  }

  // Ensemble-averaged PBVR of `density` composited into the target (cleared first), read back.
  uint32_t renderPbvr(const ScalarGrid3d& density, const ScatteringParams& p, const VolumePBVRGpu::Camera& cam,
                      uint32_t ensembles, std::vector<uint16_t>& texels)
  {
    EXPECT_TRUE(gpu_.setGrid(ctx_, pool_, density.desc()));
    EXPECT_TRUE(gpu_.uploadDensity(ctx_, pool_, density));
    pbvr_.bindGrid(ctx_, gpu_);
    pbvr_.resetAccumulation();
    VkCommandBuffer cmd = pool_.beginSingleTimeCommands();
    gpu_.recordSunTransmittance(cmd, p);
    pbvr_.recordEnsembles(cmd, 0, gpu_, cam, p, ensembles);
    const VkClearValue clear{};
    VkRenderPassBeginInfo rb{};
    rb.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
    rb.renderPass = target_.renderPass;
    rb.framebuffer = target_.framebuffer;
    rb.renderArea = { { 0, 0 }, { kW, kH } };
    rb.clearValueCount = 1;
    rb.pClearValues = &clear;
    vkCmdBeginRenderPass(cmd, &rb, VK_SUBPASS_CONTENTS_INLINE);
    VkViewport vp{ 0, 0, static_cast<float>(kW), static_cast<float>(kH), 0.0f, 1.0f };
    VkRect2D sc{ { 0, 0 }, { kW, kH } };
    vkCmdSetViewport(cmd, 0, 1, &vp);
    vkCmdSetScissor(cmd, 0, 1, &sc);
    pbvr_.recordComposite(cmd);
    vkCmdEndRenderPass(cmd);
    pool_.endSingleTimeCommands(cmd);
    texels = readTexels();
    return pbvr_.accumulatedEnsembles();
  }

  static VolumePBVRGpu::Camera makeCamera(const glm::vec3& eye, const glm::vec3& target)
  {
    const glm::mat4 view = glm::lookAt(eye, target, glm::vec3(0, 1, 0));
    const glm::mat4 proj = glm::perspective(glm::radians(28.0f), 1.0f, 0.1f, 200.0f);
    VolumePBVRGpu::Camera cam;
    cam.viewProj = proj * view;
    cam.position = eye;
    cam.pixelAngle = 2.0f / (proj[1][1] * static_cast<float>(kH));
    cam.projScalePx = proj[1][1] * static_cast<float>(kH) * 0.5f;
    return cam;
  }

  Target target_;
  VolumeRaymarchGpu gpu_;
  VolumePBVRGpu pbvr_;
  bool ready_ = false;
};

ScalarGrid3d makeSlabGrid(float rho)
{
  ScalarGridDesc d;
  d.nx = d.ny = d.nz = 16;
  d.cellSize = 1.0f;
  ScalarGrid3d g(d, 0.0f, 0.0f);
  for (uint32_t k = 4; k < 12; ++k)
    for (uint32_t j = 0; j < 16; ++j)
      for (uint32_t i = 0; i < 16; ++i) g.at(i, j, k) = rho;
  return g;
}
}

TEST_F(VolumeRaymarchGpuTest, SunTransmittanceMatchesCpuReference)
{
  const ScalarGrid3d density = makeBlob(16, 3.0f);
  ScatteringParams p;
  p.extinction = 0.4f;
  p.sunDirection = glm::normalize(glm::vec3(0.3f, 0.2f, 1.0f));
  p.stepLength = 0.25f;

  ASSERT_TRUE(gpu_.setGrid(ctx_, pool_, density.desc()));
  ASSERT_TRUE(gpu_.uploadDensity(ctx_, pool_, density));

  VkCommandBuffer cmd = pool_.beginSingleTimeCommands();
  gpu_.recordSunTransmittance(cmd, p);
  pool_.endSingleTimeCommands(cmd);

  std::vector<float> gpu;
  ASSERT_TRUE(gpu_.sunTransmittance().download(ctx_, pool_, gpu));
  const ScalarGrid3d cpu = VS::computeSunTransmittance(density, p);
  ASSERT_EQ(gpu.size(), cpu.data().size());
  float maxErr = 0.0f;
  float minT = 1.0f;
  for (size_t i = 0; i < gpu.size(); ++i) {
    maxErr = std::max(maxErr, std::abs(gpu[i] - cpu.data()[i]));
    minT = std::min(minT, gpu[i]);
  }
  EXPECT_LT(maxErr, 2.0e-3f);
  EXPECT_LT(minT, 0.6f);   // the test actually exercises shadowing
}

TEST_F(VolumeRaymarchGpuTest, RaymarchMatchesCpuReferencePerPixel)
{
  const ScalarGrid3d density = makeBlob(16, 3.0f);
  ScatteringParams p;
  p.extinction = 0.3f;
  p.albedo = 0.9f;
  p.phaseG = 0.5f;
  p.sunDirection = glm::normalize(glm::vec3(0.4f, 0.3f, 0.8f));
  p.sunIrradiance = 1.5f;
  p.ambient = 0.1f;
  p.stepLength = 0.25f;
  p.minTransmittance = 1.0e-3f;

  ASSERT_TRUE(gpu_.setGrid(ctx_, pool_, density.desc()));
  ASSERT_TRUE(gpu_.uploadDensity(ctx_, pool_, density));

  VolumeRaymarchGpu::Camera cam;
  cam.position = glm::vec3(8.0f, 8.0f, -30.0f);
  const glm::mat4 view = glm::lookAt(cam.position, glm::vec3(8.0f, 8.0f, 8.0f), glm::vec3(0, 1, 0));
  const glm::mat4 proj = glm::perspective(glm::radians(28.0f), 1.0f, 0.1f, 200.0f);
  cam.invViewProj = glm::inverse(proj * view);

  VkCommandBuffer cmd = pool_.beginSingleTimeCommands();
  gpu_.recordSunTransmittance(cmd, p);
  const VkClearValue clear{};
  VkRenderPassBeginInfo rb{};
  rb.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
  rb.renderPass = target_.renderPass;
  rb.framebuffer = target_.framebuffer;
  rb.renderArea = { { 0, 0 }, { kW, kH } };
  rb.clearValueCount = 1;
  rb.pClearValues = &clear;
  vkCmdBeginRenderPass(cmd, &rb, VK_SUBPASS_CONTENTS_INLINE);
  VkViewport vp{ 0, 0, static_cast<float>(kW), static_cast<float>(kH), 0.0f, 1.0f };
  VkRect2D sc{ { 0, 0 }, { kW, kH } };
  vkCmdSetViewport(cmd, 0, 1, &vp);
  vkCmdSetScissor(cmd, 0, 1, &sc);
  gpu_.recordRaymarch(cmd, 0, cam, p);
  vkCmdEndRenderPass(cmd);
  pool_.endSingleTimeCommands(cmd);

  // Read back RGBA16F.
  VkDevice device = ctx_.getDevice();
  const VkDeviceSize bytes = static_cast<VkDeviceSize>(kW) * kH * 8;
  VkBuffer buf = VK_NULL_HANDLE;
  VkDeviceMemory mem = VK_NULL_HANDLE;
  VkBufferCreateInfo bi{ VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, nullptr, 0, bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                         VK_SHARING_MODE_EXCLUSIVE, 0, nullptr };
  ASSERT_EQ(vkCreateBuffer(device, &bi, nullptr, &buf), VK_SUCCESS);
  VkMemoryRequirements req;
  vkGetBufferMemoryRequirements(device, buf, &req);
  auto type = ctx_.findMemoryType(req.memoryTypeBits,
                                  VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
  ASSERT_TRUE(type.has_value());
  VkMemoryAllocateInfo mai{ VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, req.size, *type };
  ASSERT_EQ(vkAllocateMemory(device, &mai, nullptr, &mem), VK_SUCCESS);
  vkBindBufferMemory(device, buf, mem, 0);
  cmd = pool_.beginSingleTimeCommands();
  VkBufferImageCopy region{};
  region.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
  region.imageExtent = { kW, kH, 1 };
  vkCmdCopyImageToBuffer(cmd, target_.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buf, 1, &region);
  pool_.endSingleTimeCommands(cmd);
  void* mapped = nullptr;
  ASSERT_EQ(vkMapMemory(device, mem, 0, bytes, 0, &mapped), VK_SUCCESS);
  std::vector<uint16_t> texels(static_cast<size_t>(kW) * kH * 4);
  std::memcpy(texels.data(), mapped, bytes);
  vkUnmapMemory(device, mem);
  vkDestroyBuffer(device, buf, nullptr);
  vkFreeMemory(device, mem, nullptr);

  const ScalarGrid3d sunT = VS::computeSunTransmittance(density, p);
  float maxErr = 0.0f;
  int covered = 0;
  for (uint32_t y = 0; y < kH; ++y) {
    for (uint32_t x = 0; x < kW; ++x) {
      const glm::vec2 ndc((x + 0.5f) / kW * 2.0f - 1.0f, (y + 0.5f) / kH * 2.0f - 1.0f);
      glm::vec4 n = cam.invViewProj * glm::vec4(ndc, 0.0f, 1.0f);
      glm::vec4 f = cam.invViewProj * glm::vec4(ndc, 1.0f, 1.0f);
      const glm::vec3 dir = glm::normalize(glm::vec3(f) / f.w - glm::vec3(n) / n.w);
      const RayResult ref = VS::marchRay(density, sunT, p, cam.position, dir);

      const uint16_t* px = &texels[(static_cast<size_t>(y) * kW + x) * 4];
      const float r = halfToFloat(px[0]), a = halfToFloat(px[3]);
      maxErr = std::max({ maxErr, std::abs(r - ref.radiance.x) - 0.01f * ref.radiance.x,
                          std::abs(a - (1.0f - ref.transmittance)) - 0.01f });
      if (ref.transmittance < 0.95f) ++covered;
    }
  }
  EXPECT_GT(covered, 50);          // the blob covers a meaningful part of the image
  EXPECT_LT(maxErr, 6.0e-3f);      // half-float output + trilinear hardware rounding
}

TEST_F(VolumeRaymarchGpuTest, PbvrUniformSlabMatchesBeerLambert)
{
  const ScalarGrid3d density = makeSlabGrid(1.0f);
  ScatteringParams p;
  p.extinction = 0.15f;          // optical depth 1.2 through the 8-cell slab
  p.albedo = 1.0f;
  p.phaseG = 0.0f;
  p.sunIrradiance = 0.0f;
  p.ambient = 1.0f;              // constant source S = 1: radiance == alpha
  p.sunDirection = glm::vec3(0, 1, 0);
  const auto cam = makeCamera(glm::vec3(8.0f, 8.0f, -30.0f), glm::vec3(8.0f, 8.0f, 8.0f));

  std::vector<uint16_t> texels;
  const uint32_t n = renderPbvr(density, p, cam, 64, texels);
  ASSERT_EQ(n, 64u);

  double sumA = 0.0, sumR = 0.0, sumErr2 = 0.0;
  int count = 0;
  const double expected = 1.0 - std::exp(-1.2);
  for (uint32_t y = 10; y < 22; ++y) {
    for (uint32_t x = 10; x < 22; ++x) {
      const uint16_t* px = &texels[(static_cast<size_t>(y) * kW + x) * 4];
      const double r = halfToFloat(px[0]), a = halfToFloat(px[3]);
      sumA += a; sumR += r;
      sumErr2 += (a - expected) * (a - expected);
      ++count;
    }
  }
  const double meanA = sumA / count;
  EXPECT_NEAR(meanA, expected, 0.02) << "mean alpha over the block (plan section 8: <= 0.02)";
  EXPECT_NEAR(sumR / count, meanA, 0.02);          // S = 1 everywhere, so radiance tracks alpha
  // Per-pixel scatter must look like binomial noise of 64 samples, not structure.
  const double rms = std::sqrt(sumErr2 / count);
  EXPECT_LT(rms, 1.5 * std::sqrt(expected * (1.0 - expected) / 64.0));
  VolumePBVRGpu::Stats st;
  ASSERT_TRUE(pbvr_.readStats(ctx_, pool_, st));
  EXPECT_EQ(st.overflowed, 0u);
  EXPECT_GT(st.generated, 0u);
}

TEST_F(VolumeRaymarchGpuTest, PbvrConvergesToRaymarchOfTheSameField)
{
  const ScalarGrid3d density = makeBlob(16, 3.0f);
  ScatteringParams p;
  p.extinction = 0.2f;
  p.albedo = 0.9f;
  p.phaseG = 0.3f;
  p.sunDirection = glm::normalize(glm::vec3(0.4f, 0.5f, 0.8f));
  p.sunIrradiance = 2.0f;
  p.ambient = 0.2f;
  p.stepLength = 0.25f;
  const auto cam = makeCamera(glm::vec3(8.0f, 8.0f, -30.0f), glm::vec3(8.0f, 8.0f, 8.0f));

  std::vector<uint16_t> texels;
  renderPbvr(density, p, cam, 64, texels);

  const ScalarGrid3d sunT = VS::computeSunTransmittance(density, p);
  const glm::mat4 inv = glm::inverse(cam.viewProj);
  double refA = 0.0, gpuA = 0.0, refR = 0.0, gpuR = 0.0;
  int count = 0;
  for (uint32_t y = 8; y < 24; ++y) {
    for (uint32_t x = 8; x < 24; ++x) {
      const glm::vec2 ndc((x + 0.5f) / kW * 2.0f - 1.0f, (y + 0.5f) / kH * 2.0f - 1.0f);
      glm::vec4 n = inv * glm::vec4(ndc, 0.0f, 1.0f);
      glm::vec4 f = inv * glm::vec4(ndc, 1.0f, 1.0f);
      const glm::vec3 dir = glm::normalize(glm::vec3(f) / f.w - glm::vec3(n) / n.w);
      const RayResult ref = VS::marchRay(density, sunT, p, cam.position, dir);
      const uint16_t* px = &texels[(static_cast<size_t>(y) * kW + x) * 4];
      refA += 1.0 - ref.transmittance;
      refR += ref.radiance.x;
      gpuA += halfToFloat(px[3]);
      gpuR += halfToFloat(px[0]);
      ++count;
    }
  }
  refA /= count; gpuA /= count; refR /= count; gpuR /= count;
  EXPECT_GT(refA, 0.1);                                  // the blob really covers the block
  EXPECT_NEAR(gpuA, refA, 0.03);
  EXPECT_NEAR(gpuR, refR, 0.05 * std::max(refR, 0.05));
}

TEST_F(VolumeRaymarchGpuTest, PbvrMoreEnsemblesReduceNoise)
{
  const ScalarGrid3d density = makeSlabGrid(1.0f);
  ScatteringParams p;
  p.extinction = 0.1f;
  p.sunIrradiance = 0.0f;
  p.ambient = 1.0f;
  const auto cam = makeCamera(glm::vec3(8.0f, 8.0f, -30.0f), glm::vec3(8.0f, 8.0f, 8.0f));
  const double expected = 1.0 - std::exp(-0.8);
  auto rms = [&](uint32_t ensembles) {
    std::vector<uint16_t> texels;
    renderPbvr(density, p, cam, ensembles, texels);
    double s = 0.0;
    int c = 0;
    for (uint32_t y = 10; y < 22; ++y)
      for (uint32_t x = 10; x < 22; ++x, ++c) {
        const double a = halfToFloat(texels[(static_cast<size_t>(y) * kW + x) * 4 + 3]);
        s += (a - expected) * (a - expected);
      }
    return std::sqrt(s / c);
  };
  const double e8 = rms(8), e64 = rms(64);
  EXPECT_LT(e64, 0.6 * e8);   // ~1/sqrt(8) in expectation
}

TEST_F(VolumeRaymarchGpuTest, PbvrOverflowIsReportedNotHidden)
{
  pbvr_.destroy(ctx_);
  ASSERT_TRUE(createPbvr(64));   // tiny particle capacity

  ScatteringParams p;
  p.extinction = 0.15f;
  p.ambient = 1.0f;
  p.sunIrradiance = 0.0f;
  std::vector<uint16_t> texels;
  renderPbvr(makeSlabGrid(1.0f), p, makeCamera(glm::vec3(8, 8, -30), glm::vec3(8, 8, 8)), 4, texels);
  VolumePBVRGpu::Stats st;
  ASSERT_TRUE(pbvr_.readStats(ctx_, pool_, st));
  EXPECT_GT(st.overflowed, 0u);
  EXPECT_LE(st.generated, 4u * 64u);
}


#include "../MediumSceneGpu.h"
TEST_F(VolumeRaymarchGpuTest, MediumSceneOverlapDepthLightsAndShadowsMatchCpu)
{
    MediumSceneGpu batch;
    ASSERT_TRUE(batch.create(ctx_,loadSPVRepo("shaders/medium_scene.comp.spv")));
    struct Cleanup {MediumSceneGpu& gpu;VulkanContext& context;~Cleanup(){gpu.destroy(context);}} cleanup{batch,ctx_};
    ScalarGridDesc desc;desc.nx=desc.ny=desc.nz=4;ScalarGrid3d grid(desc,.4f);
    MediumScene scene;std::string error;
    ASSERT_TRUE(scene.add(grid,glm::mat4(1),{1,.4f,.8f,.3f},error))<<error;
    auto transform=glm::translate(glm::mat4(1),glm::vec3(1,0,0))*glm::rotate(glm::mat4(1),.2f,glm::vec3(0,1,0))*glm::scale(glm::mat4(1),glm::vec3(.8f,1.2f,.9f));
    ASSERT_TRUE(scene.addShared(0,transform,{1,.7f,.5f,-.2f},error))<<error;
    MediumLight sun;sun.directionRange={0,0,-1,0};scene.lights.push_back(sun);
    MediumLight point;point.positionKind={2,2,6,1};point.colorIntensity={1,.5f,.2f,3};scene.lights.push_back(point);
    MediumLight spot=point;spot.positionKind.w=2;spot.directionRange={0,0,-1,10};scene.lights.push_back(spot);
    MediumMarch p;p.step=.1f;p.shadowStep=.15f;p.ambient=.1f;
    std::vector<MediumRay> rays;
    for(int y=0;y<8;++y)for(int x=0;x<8;++x)rays.push_back({{x*.5f+.1f,y*.5f+.1f,-2,10},{0,0,1,0}});
    rays.push_back({{2,2,2,1},{1,0,0,0}}); // internal camera
    rays.push_back({{2,2,-2,1},{0,0,1,0}}); // foreground depth
    rays.push_back({{2,2,-2,4},{0,0,1,0}}); // interior depth
    std::vector<MediumSample> gpu;
    for(int pass=0;pass<3;++pass){
        if(pass==1)scene.opaque.push_back({{-100,-100,5,0},{100,-100,5,0},{0,100,5,0}});
        if(pass==2)std::reverse(scene.media.begin(),scene.media.end());
        ASSERT_TRUE(batch.evaluate(ctx_,pool_,scene,rays,p,gpu,error))<<error;
        ASSERT_EQ(gpu.size(),rays.size());
        for(size_t i=0;i<rays.size();++i){auto cpu=scene.integrate(rays[i],p);ASSERT_EQ(cpu.status.y,0);
            for(int c=0;c<4;++c)EXPECT_NEAR(gpu[i].radianceTransmittance[c],cpu.radianceTransmittance[c],3e-4f)<<"ray "<<i<<" channel "<<c<<" pass "<<pass;}
    }
    EXPECT_EQ(gpu[rays.size()-2].radianceTransmittance.w,1);
}


#include <filesystem>
#include <fstream>
TEST_F(VolumeRaymarchGpuTest, MediumSceneImageReferenceWithOpaqueDepth)
{
    MediumSceneGpu batch;ASSERT_TRUE(batch.create(ctx_,loadSPVRepo("shaders/medium_scene.comp.spv")));
    struct Cleanup {MediumSceneGpu& gpu;VulkanContext& ctx;~Cleanup(){gpu.destroy(ctx);}} cleanup{batch,ctx_};
    ScalarGridDesc desc;desc.nx=desc.ny=desc.nz=8;desc.origin=glm::vec3(-2);desc.cellSize=.5f;
    ScalarGrid3d density(desc,1);MediumScene scene;std::string error;
    ASSERT_TRUE(scene.add(density,glm::mat4(1),{1,.6f,.9f,.3f},error));
    ASSERT_TRUE(scene.addShared(0,glm::translate(glm::mat4(1),glm::vec3(-1,-2,-1))*glm::scale(glm::mat4(1),glm::vec3(.5f)),{1,.3f,.6f,-.2f},error));
    MediumLight sun;sun.directionRange={-.5f,-.8f,-1,0};sun.colorIntensity={1,.9f,.7f,4};scene.lights.push_back(sun);
    scene.opaque.push_back({{-2,-2,3,0},{2,-2,3,0},{0,2,3,0}});
    MediumMarch p;p.step=.12f;p.shadowStep=.16f;p.ambient=.15f;
    constexpr int width=64,height=48;
    std::filesystem::create_directories("screenshots/medium_scene");
    for(int view=0;view<3;++view){
        glm::vec3 eye=view==2?glm::vec3(0,0,0):glm::vec3(0,0,-7);
        auto projection=glm::perspective(glm::radians(50.f),float(width)/height,.1f,100.f);
        auto inverse=glm::inverse(projection*glm::lookAt(eye,eye+glm::vec3(0,0,1),glm::vec3(0,1,0)));
        std::vector<MediumRay> rays;std::vector<glm::vec3> backgrounds;
        for(int y=0;y<height;++y)for(int x=0;x<width;++x){
            auto ray=MediumScene::rayFromDepth(inverse,eye,(x+.5f)/width,(y+.5f)/height,1);
            glm::vec3 d(ray.direction),sphere(.5f,0,view==0?-3.f:3.f),oc=eye-sphere;
            float b=glm::dot(oc,d),c=glm::dot(oc,oc)-.7f*.7f,discriminant=b*b-c;
            glm::vec3 background(.025f,.045f,.08f);
            if(discriminant>=0){float hit=-b-std::sqrt(discriminant);if(hit>0){ray.originDistance.w=hit;
                auto n=glm::normalize(eye+d*hit-sphere);background=glm::vec3(.2f,.45f,.7f)*(.25f+.75f*std::max(0.f,glm::dot(n,glm::normalize(glm::vec3(-1,1,-1)))));}}
            rays.push_back(ray);backgrounds.push_back(background);
        }
        std::vector<MediumSample> gpu;ASSERT_TRUE(batch.evaluate(ctx_,pool_,scene,rays,p,gpu,error))<<error;
        std::string base="screenshots/medium_scene/view_"+std::to_string(view);
        std::ofstream gpuFile(base+"_gpu.ppm",std::ios::binary),cpuFile(base+"_cpu.ppm",std::ios::binary);
        gpuFile<<"P6\n"<<width<<" "<<height<<"\n255\n";cpuFile<<"P6\n"<<width<<" "<<height<<"\n255\n";
        float maximum=0;
        for(size_t i=0;i<rays.size();++i){auto cpu=scene.integrate(rays[i],p);ASSERT_EQ(cpu.status.y,0);
            maximum=std::max(maximum,glm::length(cpu.radianceTransmittance-gpu[i].radianceTransmittance));
            for(const auto& item:{std::pair{&gpuFile,gpu[i]},std::pair{&cpuFile,cpu}}){auto r=item.second.radianceTransmittance;
                auto color=glm::clamp(glm::vec3(r)+r.w*backgrounds[i],glm::vec3(0),glm::vec3(1));
                for(int c=0;c<3;++c){unsigned char v=static_cast<unsigned char>(std::pow(color[c],1/2.2f)*255+.5f);item.first->write(reinterpret_cast<const char*>(&v),1);}}
        }
        EXPECT_LT(maximum,1e-3f)<<"view "<<view;
    }
}


TEST_F(VolumeRaymarchGpuTest, MediumSceneEmptyAndInvalidBatchesAreExplicit)
{
    MediumSceneGpu batch;ASSERT_TRUE(batch.create(ctx_,loadSPVRepo("shaders/medium_scene.comp.spv")));
    struct Cleanup {MediumSceneGpu& gpu;VulkanContext& ctx;~Cleanup(){gpu.destroy(ctx);}} cleanup{batch,ctx_};
    MediumScene scene;MediumMarch settings;std::string error;std::vector<MediumSample> result;
    MediumRay ray{{0,0,0,10},{0,0,1,0}};
    ASSERT_TRUE(batch.evaluate(ctx_,pool_,scene,std::span(&ray,1),settings,result,error));
    ASSERT_EQ(result.size(),1u);EXPECT_EQ(result[0].radianceTransmittance.w,1);
    settings.step=0;EXPECT_FALSE(batch.evaluate(ctx_,pool_,scene,std::span(&ray,1),settings,result,error));EXPECT_TRUE(result.empty());
    settings.step=.05f;ray.direction={0,0,0,0};EXPECT_FALSE(batch.evaluate(ctx_,pool_,scene,std::span(&ray,1),settings,result,error));
    ray.direction={0,0,1,0};ScalarGridDesc desc;desc.nx=desc.ny=desc.nz=2;
    ASSERT_TRUE(scene.add(ScalarGrid3d(desc,1),glm::mat4(1),{1,1,1,0},error));
    settings.maxSteps=1;EXPECT_FALSE(batch.evaluate(ctx_,pool_,scene,std::span(&ray,1),settings,result,error));EXPECT_TRUE(result.empty());
}
