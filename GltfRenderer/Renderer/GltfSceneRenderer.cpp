#include "GltfSceneRenderer.h"
#include <algorithm>
#include "GltfGpuMaterial.h"
#include "../Gltf/GltfAnimationEvaluator.h"
#include "GltfMainPipelines.h"
#include "GltfPrimitiveData.h"
#include "../Gltf/GltfNodeTransform.h"

#include "../../../CGLib/VulkanGraphics/VulkanContext.h"
#include "../../../CGLib/VulkanGraphics/VulkanCommandPool.h"
#include "../../../CGLib/VulkanGraphics/VulkanImage.h"
#include "../../../CGLib/VulkanGraphics/VulkanDebugUtils.h"

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <vk_mem_alloc.h>
#include <fstream>
#include <limits>

using namespace Phantom::Gltf;

// ============================================================
//  Camera helpers
// ============================================================

glm::vec3 GltfSceneRenderer::cameraPosition() const {
    float x = camDist_ * std::sin(camTheta_) * std::cos(camPhi_);
    float y = camDist_ * std::cos(camTheta_);
    float z = camDist_ * std::sin(camTheta_) * std::sin(camPhi_);
    return camTarget_ + glm::vec3(x, y, z);
}

RtCameraParams GltfSceneRenderer::getCameraParams() const {
    return { cameraPosition(), camTarget_, {0.f, 1.f, 0.f}, fovDeg_ };
}

void GltfSceneRenderer::handleMouseButton(bool pressed) {
    isDragging_ = pressed;
}

void GltfSceneRenderer::handleMouseMove(double x, double y) {
    if (isDragging_) {
        float dx = static_cast<float>(x - lastX_) * 0.005f;
        float dy = static_cast<float>(y - lastY_) * 0.005f;
        camPhi_   -= dx;
        camTheta_  = std::max(0.05f, std::min(3.09f, camTheta_ + dy));
    }
    lastX_ = x;
    lastY_ = y;
}

void GltfSceneRenderer::handleScroll(double dy) {
    camDist_ = std::max(0.1f, camDist_ - static_cast<float>(dy) * camDist_ * 0.1f);
}

// ============================================================
//  Global descriptor sets: layouts/pools live in GltfGlobalDescriptors; this resolves which
//  image goes into each slot (real IBL / shadow vs fallback) for every frame in flight.
// ============================================================

void GltfSceneRenderer::updateGlobalDescriptorSets(VkDevice device) {
    if (descriptors_.frameCount() == 0) return; // descriptor setup failed (logged in onInit)
    // Resolve which cube/2D view to bind for IBL slots. Real IBL (iblResult_, see recomputeIBL())
    // wins when available; otherwise fall back to sampling the raw environment cubemap directly
    // for both irradiance and prefiltered (a flat approximation -- no convolution/prefiltering)
    // and a white 2D fallback for the BRDF LUT, exactly as before real IBL existed.
    const GltfSharedResources::Fallbacks& fallback = *fallbacks_;
    const VkSampler fallbackSampler = fallback.sampler.get();
    VkImageView cubeView = (envView_ != VK_NULL_HANDLE) ? envView_ : fallback.cubeView;
    VkSampler   cubeSamp = (envSampler_ != VK_NULL_HANDLE) ? envSampler_ : fallbackSampler;
    const GltfIBLPrecomputer::Result& ibl = sharedIbl_ ? *sharedIbl_ : iblResult_;
    const bool  hasIBL   = ibl.isValid();
    VkImageView irrView  = hasIBL ? ibl.irradianceView    : cubeView;
    VkSampler   irrSamp  = hasIBL ? ibl.irradianceSampler : cubeSamp;
    VkImageView preView  = hasIBL ? ibl.prefilterView     : cubeView;
    VkSampler   preSamp  = hasIBL ? ibl.prefilterSampler  : cubeSamp;
    VkImageView lutView  = hasIBL ? ibl.brdfLUTView       : fallback.view;
    VkSampler   lutSamp  = hasIBL ? ibl.brdfLUTSampler    : fallbackSampler;

    // binding 4: shadowMap (fallback white 2D -- samples as depth=1.0 "far", i.e. never occluded).
    // The real shadow depth view sits in DEPTH_STENCIL_READ_ONLY_OPTIMAL (see VulkanOffscreen's
    // depth attachment finalLayout); the color fallback sits in the usual SHADER_READ_ONLY_OPTIMAL
    // -- the two views need different declared layouts.
    const bool hasRealShadow = (shadowView_ != VK_NULL_HANDLE);

    // binding 7: volume shadow (opacity shadow map array, or the zero-density fallback)
    const bool hasVolumeShadow = volumeShadowView_ != VK_NULL_HANDLE;

    for (int f = 0; f < MAX_FRAMES; ++f) {
        GltfGlobalDescriptors::FrameInputs in;
        in.globalUbo   = { globalUbos_[f].get(), sizeof(GlobalUBO) };
        in.boneUbo     = { boneUbos_[f].get(),   sizeof(BoneUBO) };
        in.lightUbo    = { lightUbos_[f].get(),  sizeof(LightManager::LightBufferGpu) };
        in.irradiance  = { irrSamp, irrView,   VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
        in.prefiltered = { preSamp, preView,   VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
        in.brdfLut     = { lutSamp, lutView,   VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
        in.shadow      = { hasRealShadow ? shadowSampler_ : fallbackSampler,
                           hasRealShadow ? shadowView_    : fallback.view,
                           hasRealShadow ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL
                                         : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
        in.behind = { behindView_ != VK_NULL_HANDLE ? behindSampler_ : fallbackSampler,
                      behindView_ != VK_NULL_HANDLE ? behindView_    : fallback.view,
                      VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
        in.volumeShadow = { hasVolumeShadow ? volumeShadowSampler_ : fallbackSampler,
                            hasVolumeShadow ? volumeShadowView_    : fallback.zeroArrayView,
                            VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
        const bool hasShadowArray = shadowArrayView_ != VK_NULL_HANDLE;
        in.shadowArray = { hasShadowArray ? shadowSampler_ : fallbackSampler,
                           hasShadowArray ? shadowArrayView_    : fallback.zeroArrayView,
                           hasShadowArray ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL
                                          : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
        in.shadowBlock = hasShadowArray ? GltfGlobalDescriptors::BufferBinding{ shadowBlock_, shadowBlockSize_ }
                                        : GltfGlobalDescriptors::BufferBinding{ fallback.emptyShadowBlock.get(), sizeof(ShadowBlockGpu) };
        descriptors_.updateFrame(device, static_cast<uint32_t>(f), in);
    }
}

// ============================================================
//  Node traversal
// ============================================================

void GltfSceneRenderer::traverseNode(const GltfDocument& doc, int nodeIndex,
                                      const glm::mat4& parentTransform,
                                      const Phantom::VKG::VulkanContext& ctx,
                                      const Phantom::VKG::VulkanCommandPool& pool)
{
    const auto& node  = doc.nodes[nodeIndex];
    glm::mat4   world = parentTransform * nodeLocalMatrix(node);

    if (node.meshIndex >= 0 && node.meshIndex < (int)doc.meshes.size()) {
        const auto& mesh = doc.meshes[node.meshIndex];
        // Per glTF spec, a skinned mesh's world position comes entirely from its joint matrices
        // (supplied per-frame via updateSkinMatrices()) -- the mesh-holding node's own transform
        // is ignored, not composed with it. Baking `world` here as well would double-apply it.
        const bool skinned = (node.skin >= 0);
        const glm::mat4& bakeTransform = skinned ? glm::mat4(1.f) : world;

        // Object animation (this document has clips and the mesh isn't skinned): keep a CPU
        // mirror plus the accessor-space positions/normals so onUpdate() can re-bake the whole
        // primitive with its node's animated world matrix each frame.
        const bool objectAnimatable = !skinned && !doc.animations.empty();

        for (int primIdx = 0; primIdx < static_cast<int>(mesh.primitives.size()); ++primIdx) {
            const auto& prim = mesh.primitives[primIdx];
            if (prim.positionAccessor < 0) continue;
            auto entry = std::make_unique<PrimitiveEntry>();
            entry->materialIndex = prim.materialIndex;
            entry->meshIndex     = node.meshIndex;
            entry->primIndex     = primIdx;
            entry->nodeIndex     = nodeIndex;
            entry->restWorld     = bakeTransform;
            entry->mesh.setKeepCpuVertices(dynamic_ || objectAnimatable);

            // AABB center in accessor space -- used only for alpha-BLEND back-to-front sort
            // ordering (onRender()), cheap enough to compute for every primitive unconditionally
            // rather than only when this document turns out to have a BLEND material.
            entry->localCenter = accessorAabbCenter(doc, prim.positionAccessor);

            if (objectAnimatable)
                readPrimitiveGeometry(doc, prim, entry->localPos, entry->localNrm);

            if (entry->mesh.build(ctx, pool, doc, prim, bakeTransform))
                primitives_.push_back(std::move(entry));
        }
    }

    for (int child : node.children)
        traverseNode(doc, child, world, ctx, pool);
}

// ============================================================
//  Object animation (node TRS)  — CPU re-bake per frame
// ============================================================

void GltfSceneRenderer::setAnimationClip(int clipIndex)
{
    objAnim_.setClip(clipIndex);
}

void GltfSceneRenderer::setAnimationTime(float seconds)
{
    objAnim_.setTime(seconds);
}

int GltfSceneRenderer::animationCount() const
{
    return objAnim_.clipCount();
}

float GltfSceneRenderer::animationDuration(int clipIndex) const
{
    return objAnim_.duration(clipIndex);
}

void GltfSceneRenderer::applyObjectAnimation()
{
    if (!ready_ || !ctx_ || !pool_ || !doc_ || !objAnim_.consumeDirty()) return;

    // Clip disabled: restore every animated primitive to its rest-pose bake once.
    if (objAnim_.clip() < 0) {
        for (auto& e : primitives_) {
            if (e->nodeIndex < 0 || e->localPos.empty()) continue;
            e->mesh.setBakeTransform(e->restWorld);
            e->mesh.updatePositionsAndNormals(*ctx_, *pool_, e->localPos, e->localNrm);
        }
        return;
    }

    const std::vector<glm::mat4> globals = objAnim_.evaluateGlobals();

    for (auto& e : primitives_) {
        if (e->nodeIndex < 0 || e->localPos.empty()) continue;
        if (e->nodeIndex >= (int)globals.size()) continue;
        if (!objAnim_.isNodeAnimated(e->nodeIndex)) continue; // static node -- leave its build-time bake
        e->mesh.setBakeTransform(globals[e->nodeIndex]);
        e->mesh.updatePositionsAndNormals(*ctx_, *pool_, e->localPos, e->localNrm);
    }
}

// The per-instance model matrix of the instanced shaders: binding 1, one vec4 column per location 8..11.
static void addInstanceMatrixInput(Phantom::VKG::PipelineConfig& cfg)
{
    cfg.bindingDescs.push_back({1, sizeof(glm::mat4), VK_VERTEX_INPUT_RATE_INSTANCE});
    for (uint32_t column = 0; column < 4; ++column)
        cfg.attrDescs.push_back({8 + column, 1, VK_FORMAT_R32G32B32A32_SFLOAT, column * static_cast<uint32_t>(sizeof(glm::vec4))});
}

// ============================================================
//  IVkSubRenderer::onInit
// ============================================================

void GltfSceneRenderer::onInit(Phantom::VKG::VulkanContext& ctx, const Phantom::VKG::VulkanCommandPool& pool,
                                VkRenderPass renderPass, uint32_t /*framesInFlight*/)
{
    ctx_  = &ctx;
    pool_ = &pool;
    renderPass_ = renderPass; // cached for setMaterialShaderOverride(), called after onInit()
    VkDevice device = ctx.getDevice();
    materialPipelineCache_.create(*ctx_, materialPipelineCacheDir_); // non-fatal on failure. Phase 4C item 5 ("pipeline cache") -- see setMaterialShaderCacheDir()

    // Global UBOs (document-independent)
    for (int f = 0; f < MAX_FRAMES; ++f) {
        globalUbos_[f].createMapped(ctx, sizeof(GlobalUBO), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT);
        boneUbos_[f].createMapped(ctx, sizeof(BoneUBO), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT);
        lightUbos_[f].createMapped(ctx, sizeof(LightManager::LightBufferGpu), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT);
        lightManager_.uploadUBO(lightUbos_[f]); // seed with the empty buffer (count=0) before the first onUpdate()
    }


    fallbacks_ = &resources().fallbacks(ctx, pool);

    // Descriptor layouts + global pool + sets (the fallback IBL textures are written just below)
    if (!descriptors_.create(device, static_cast<uint32_t>(MAX_FRAMES)))
        fprintf(stderr, "[GltfSceneRenderer] global descriptor setup failed; rendering may be incomplete\n");

    // Real IBL, if setEnvironment() was already called (the common pattern -- see its comment):
    // ctx_/pool_ weren't valid yet at that point, so the actual precompute was deferred to here.
    recomputeIBL();
    updateGlobalDescriptorSets(device);

    // Graphics pipeline with 2 descriptor set layouts. Config is reused (not moved-from) below
    // to also build the other 3 variants -- VulkanPipeline::create() takes it by const&.
    Phantom::VKG::PipelineConfig cfg;
    cfg.vertSpv = shaders_.vertSpv;
    cfg.fragSpv = shaders_.fragSpv;
    {
        auto bd = GltfGpuMesh::Vertex::getBindingDescription();
        cfg.bindingDescs = {bd};
        cfg.attrDescs    = GltfGpuMesh::Vertex::getAttributeDescriptions();
    }
    cfg.descriptorSetLayouts = { descriptors_.globalLayout(), descriptors_.materialLayout() };
    // Phase 2 item 5 後半 ("共有GPU asset化"): a vertex-stage push constant carrying the
    // per-draw model matrix, on every main-pass pipeline variant below AND setMaterialShaderOverride()'s
    // pipelines (identical range everywhere -- Vulkan keeps pushed values live across a
    // vkCmdBindPipeline switch only when the new pipeline's layout declares a *compatible* range at
    // the same offset, see onRender()'s single vkCmdPushConstants call before its pipeline-switching
    // draw loop). Declaring this range is harmless for a caller whose own gltf.vert copy still reads
    // GlobalUBO::model instead (Vulkan does not require a shader to consume every declared push
    // constant range) -- see renderInstances()'s header comment for which callers actually need it.
    cfg.pushConstantRanges  = { VkPushConstantRange{ VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(glm::mat4) } };
    // 4 variants (blend x double-sided); cull/blend/depthWrite are set per variant -- see
    // gltfFixedFunctionState(). cullMode_ is the single-sided default.
    mainPipelines_ = resources().mainPipelines(ctx, renderPass, cfg, cullMode_, true);
    if (!mainPipelines_) {
        std::fprintf(stderr, "[GltfSceneRenderer] main pipeline setup failed\n");
        onCleanup(device);
        return;
    }

    if (!shaders_.instancedVertSpv.empty()) {
        auto instanced = cfg;
        instanced.vertSpv = shaders_.instancedVertSpv;
        addInstanceMatrixInput(instanced);
        instancedPipelines_ = resources().mainPipelines(ctx, renderPass, instanced, cullMode_, false);
        if (!instancedPipelines_) std::fprintf(stderr, "[GltfSceneRenderer] instanced pipeline setup failed; copies are drawn one by one\n");
    }

    if (!shaders_.sampledLightFragSpv.empty()) {
        const std::vector<VkDescriptorSetLayoutBinding> bindings{
            {0,VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,1,VK_SHADER_STAGE_FRAGMENT_BIT,nullptr},
            {1,VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,1,VK_SHADER_STAGE_FRAGMENT_BIT,nullptr}};
        sampledLightLayout_.create(device,bindings);
        cfg.fragSpv=shaders_.sampledLightFragSpv;
        cfg.descriptorSetLayouts.push_back(sampledLightLayout_.get());
        cfg.pushConstantRanges.push_back({VK_SHADER_STAGE_FRAGMENT_BIT,sizeof(glm::mat4),sizeof(GltfSampledLight)});
        sampledLightReady_=sampledLightPipelines_.create(ctx,renderPass,cfg,cullMode_);
        if (!sampledLightReady_) {
            std::fprintf(stderr,"[GltfSceneRenderer] sampled light pipeline setup failed\n");
            onCleanup(device);
            return;
        }
    }

    // Skybox (see setUseSkybox()): only if the caller populated both shaders.
    if (!shaders_.skyboxVertSpv.empty() && !shaders_.skyboxFragSpv.empty()) {
        Phantom::VKG::VkSkyBoxRenderer::Config skyCfg;
        skyCfg.vertSpv = shaders_.skyboxVertSpv;
        skyCfg.fragSpv = shaders_.skyboxFragSpv;
        skybox_.emplace(std::move(skyCfg));
        skybox_->create(ctx, pool, renderPass, MAX_FRAMES);
        // setEnvironment() may have already run before onInit() (the common call order -- see
        // its own comment); bind whatever cubemap it stored so the skybox isn't blank until the
        // next setEnvironment() call.
        if (envView_ != VK_NULL_HANDLE)
            skybox_->setCubeMap(device, envView_, envSampler_);
    }

    // Document-specific resources: only if a document was already set.
    if (doc_) buildDocumentResources();
}

// ============================================================
//  Shadow mapping (Phase C)
// ============================================================

void GltfSceneRenderer::createShadowPipeline(VkRenderPass shadowRenderPass)
{
    if (!ctx_ || shaders_.shadowVertSpv.empty() || shaders_.shadowFragSpv.empty())
        return;

    // A second call (e.g. Phase 2 item 5 後半's shared renderer: Universe::GltfRenderer::
    // enableShadowCasting() calls this once per Instance sharing this same GltfSceneRenderer,
    // not once per underlying object) must not silently orphan the previous VkPipeline/
    // VkPipelineLayout -- shadowPipeline_.create() below would otherwise just overwrite the
    // handles, leaking both (caught via VK_LAYER_KHRONOS_validation's "leaked objects" report at
    // vkDestroyDevice()). Idempotent either way: destroy() on a never-created VulkanPipeline is a
    // no-op (its handles start VK_NULL_HANDLE).
    shadowPipeline_.destroy(ctx_->getDevice());

    Phantom::VKG::PipelineConfig cfg;
    cfg.vertSpv = shaders_.shadowVertSpv;
    cfg.fragSpv = shaders_.shadowFragSpv;

    auto bd = GltfGpuMesh::Vertex::getBindingDescription();
    cfg.bindingDescs = { bd };
    // Depth-only: only the position attribute (location 0) is consumed; the interleaved
    // normal/uv/tangent bytes in the same vertex buffer are simply not declared here.
    auto allAttrs = GltfGpuMesh::Vertex::getAttributeDescriptions();
    cfg.attrDescs = { allAttrs[0] };

    cfg.cullMode    = VK_CULL_MODE_NONE; // avoid peter-panning on thin/back-facing casters
    cfg.blendEnable = false;
    cfg.pushConstantRanges = { VkPushConstantRange{
        VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(glm::mat4) * 2 } };

    shadowPipeline_.create(*ctx_, shadowRenderPass, cfg);
}

void GltfSceneRenderer::createSkinnedShadowPipeline(VkRenderPass shadowRenderPass)
{
    createSkinnedShadowPipeline(shadowRenderPass, false);
}

void GltfSceneRenderer::createSkinnedShadowPipeline(VkRenderPass shadowRenderPass, bool includeTangent)
{
    createSkinnedShadowPipeline(shadowRenderPass, includeTangent, false);
}

void GltfSceneRenderer::createSkinnedShadowPipeline(VkRenderPass shadowRenderPass, bool includeTangent, bool depthOnly)
{
    if (!ctx_ || shaders_.skinnedShadowVertSpv.empty() || shaders_.shadowFragSpv.empty())
        return;
    skinnedShadowPipeline_.reset();

    Phantom::VKG::PipelineConfig cfg;
    cfg.vertSpv = shaders_.skinnedShadowVertSpv;
    cfg.fragSpv = shaders_.shadowFragSpv;
    cfg.bindingDescs = { GltfGpuMesh::Vertex::getBindingDescription() };
    // position (0), joint indices (4), joint weights (5)
    auto allAttrs = GltfGpuMesh::Vertex::getAttributeDescriptions();
    cfg.attrDescs = { allAttrs[0], allAttrs[4], allAttrs[5] };
    if (includeTangent) cfg.attrDescs.push_back(allAttrs[3]);
    if (shaders_.alphaMaskedSkinnedShadows) {
        cfg.attrDescs.push_back(allAttrs[2]);
        cfg.attrDescs.push_back(allAttrs[6]);
        cfg.attrDescs.push_back(allAttrs[7]);
    }
    cfg.descriptorSetLayouts = { descriptors_.globalLayout() };
    if (shaders_.alphaMaskedSkinnedShadows) cfg.descriptorSetLayouts.push_back(descriptors_.materialLayout());
    cfg.cullMode    = VK_CULL_MODE_NONE;
    cfg.blendEnable = false;
    cfg.pushConstantRanges = { VkPushConstantRange{
        VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(glm::mat4) * 2 } };
    if (depthOnly) cfg.colorAttachmentCount = 0;
    skinnedShadowPipeline_ = resources().pipeline(*ctx_, shadowRenderPass, cfg);
    instancedShadowPipeline_.reset();
    if (!shaders_.instancedShadowVertSpv.empty()) {
        cfg.vertSpv = shaders_.instancedShadowVertSpv;
        addInstanceMatrixInput(cfg);
        instancedShadowPipeline_ = resources().pipeline(*ctx_, shadowRenderPass, cfg);
    }
}

void GltfSceneRenderer::renderSkinnedShadowCastersInstanced(VkCommandBuffer cmd, const glm::mat4& lightVP, uint32_t frameIndex,
                                                            const InstanceRange& instances)
{
    if (!canCastShadowsInstanced() || primitives_.empty() || !instances.count) return;
    const VkPipelineLayout layout = instancedShadowPipeline_->getLayout();
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, instancedShadowPipeline_->getPipeline());
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, 1, descriptors_.globalSet(frameIndex), 0, nullptr);
    renderShadowCastersWithModel(cmd, lightVP, glm::mat4(1.f), layout, frameIndex, &instances);
}

void GltfSceneRenderer::renderInstanced(VkCommandBuffer cmd, uint32_t frameIndex, const InstanceRange& instances)
{
    if (!canDrawInstanced() || !visible_ || primitives_.empty() || !instances.count) return;
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS,
                            instancedPipelines_->layout(), 0, 1, descriptors_.globalSet(frameIndex), 0, nullptr);
    renderPrimitivesWithModel(cmd, frameIndex, glm::mat4(1.f), false, nullptr, DrawFilter::All, &instances);
    if (useSkybox_ && skybox_ && skybox_->isValid()) skybox_->render(cmd, frameIndex); // once, as renderInstances() does
}

void GltfSceneRenderer::renderAuxiliaryInstanced(VkCommandBuffer cmd, uint32_t slot, const InstanceRange& instances)
{
    if (!canDrawInstanced() || !visible_ || !instances.count || slot >= auxiliaryViews_.size() || !auxiliaryViews_[slot]) return;
    auto set = auxiliaryViews_[slot]->set;
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, instancedPipelines_->layout(), 0, 1, &set, 0, nullptr);
    renderPrimitivesWithModel(cmd, 0, glm::mat4(1.f), false, nullptr, DrawFilter::All, &instances);
}

void GltfSceneRenderer::renderSkinnedShadowCasters(VkCommandBuffer cmd, const glm::mat4& lightVP, uint32_t frameIndex)
{
    if (!ready_ || !skinnedShadowPipeline_ || primitives_.empty())
        return;
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, skinnedShadowPipeline_->getPipeline());
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, skinnedShadowPipeline_->getLayout(),
                            0, 1, descriptors_.globalSet(frameIndex), 0, nullptr);
    renderShadowCastersWithModel(cmd, lightVP, modelMatrix_, skinnedShadowPipeline_->getLayout(), frameIndex);
}

bool GltfSceneRenderer::createPickPipeline(VkRenderPass pickRenderPass, const std::vector<uint32_t>& vertSpv, const std::vector<uint32_t>& fragSpv)
{
    if (!ctx_ || vertSpv.empty() || fragSpv.empty() || pickRenderPass == VK_NULL_HANDLE)
        return false;
    pickPipeline_.reset();
    pickPipelineDoubleSided_.reset();

    Phantom::VKG::PipelineConfig cfg;
    cfg.vertSpv = vertSpv;
    cfg.fragSpv = fragSpv;
    cfg.bindingDescs = { GltfGpuMesh::Vertex::getBindingDescription() };
    // position (0), joint indices (4), joint weights (5), tangent (3, carries the GPU morph offset): the skinned shadow caster's inputs;
    // plus both UV sets (2, 6) and the vertex colour (7) for the alpha test against the material's base colour.
    auto allAttrs = GltfGpuMesh::Vertex::getAttributeDescriptions();
    cfg.attrDescs = { allAttrs[0], allAttrs[2], allAttrs[3], allAttrs[4], allAttrs[5], allAttrs[6], allAttrs[7] };
    cfg.descriptorSetLayouts = { descriptors_.globalLayout(), descriptors_.materialLayout() };
    cfg.blendEnable = false;
    cfg.pushConstantRanges = { VkPushConstantRange{ VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(glm::mat4) * 2 } };
    // Same culling policy as the main pass (single-sided materials cull like cullMode_, double-sided ones do not),
    // so clicks cannot reach a face the viewport does not show.
    cfg.cullMode = cullMode_;
    auto single = resources().pipeline(*ctx_, pickRenderPass, cfg);
    cfg.cullMode = VK_CULL_MODE_NONE;
    auto both = resources().pipeline(*ctx_, pickRenderPass, cfg);
    if (!single || !both) return false;
    pickPipeline_ = std::move(single);
    pickPipelineDoubleSided_ = std::move(both);
    return true;
}

void GltfSceneRenderer::renderPickInstances(VkCommandBuffer cmd, uint32_t frameIndex, const glm::mat4& viewProjection,
                                            const std::vector<glm::mat4>& modelMatrices, const std::vector<uint32_t>& tokens)
{
    if (!ready_ || !pickPipeline_ || primitives_.empty() || modelMatrices.empty())
        return;
    // Both variants share one layout (global set 0, material set 1, one push range), so the sets and constants bound once stay valid
    // while a double-sided primitive switches the pipeline.
    VkPipeline bound = VK_NULL_HANDLE;
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pickPipeline_->getLayout(),
                            0, 1, descriptors_.globalSet(frameIndex), 0, nullptr);
    for (size_t i = 0; i < modelMatrices.size() && i < tokens.size(); ++i) {
        if (tokens[i] == 0) continue;
        const std::array<glm::mat4, 2> push{ viewProjection, modelMatrices[i] };
        vkCmdPushConstants(cmd, pickPipeline_->getLayout(), VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(push), push.data());
        for (auto& entry : primitives_) {
            if (nodeFilter_ >= 0 && entry->nodeIndex != nodeFilter_) continue;
            const int materialIndex = (entry->materialIndex >= 0 && entry->materialIndex < (int)materials_.size()) ? entry->materialIndex : 0;
            if (materials_.empty()) continue;
            const GltfGpuMaterial& material = *materials_[materialIndex];
            const VkPipeline wanted = material.doubleSided()
                ? pickPipelineDoubleSided_->getPipeline() : pickPipeline_->getPipeline();
            if (wanted != bound) { vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, wanted); bound = wanted; }
            VkDescriptorSet materialSet = material.descriptorSet(frameIndex);
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pickPipeline_->getLayout(), 1, 1, &materialSet, 0, nullptr);
            VkBuffer     vbuf   = entry->mesh.vertexBuffer();
            VkDeviceSize offset = 0;
            vkCmdBindVertexBuffers(cmd, 0, 1, &vbuf, &offset);
            if (entry->mesh.hasIndices()) {
                vkCmdBindIndexBuffer(cmd, entry->mesh.indexBuffer(), 0, entry->mesh.indexType());
                vkCmdDrawIndexed(cmd, entry->mesh.indexCount(), 1, 0, 0, tokens[i]);
            } else {
                vkCmdDraw(cmd, entry->mesh.vertexCount(), 1, 0, tokens[i]);
            }
        }
    }
}

void GltfSceneRenderer::renderShadowCasters(VkCommandBuffer cmd, const glm::mat4& lightVP)
{
    if (!ready_ || shadowPipeline_.getPipeline() == VK_NULL_HANDLE || primitives_.empty())
        return;
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, shadowPipeline_.getPipeline());
    renderShadowCastersWithModel(cmd, lightVP, modelMatrix_);
}

void GltfSceneRenderer::renderShadowCasterInstances(VkCommandBuffer cmd, const glm::mat4& lightVP,
                                                      const std::vector<glm::mat4>& modelMatrices)
{
    if (!ready_ || shadowPipeline_.getPipeline() == VK_NULL_HANDLE || primitives_.empty() || modelMatrices.empty())
        return;
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, shadowPipeline_.getPipeline());
    for (const glm::mat4& model : modelMatrices)
        renderShadowCastersWithModel(cmd, lightVP, model);
}

void GltfSceneRenderer::renderShadowCastersWithModel(VkCommandBuffer cmd, const glm::mat4& lightVP, const glm::mat4& model, VkPipelineLayout layout, uint32_t frameIndex,
                                                     const InstanceRange* instances)
{
    const std::array<glm::mat4, 2> push{ lightVP, model };
    if (layout == VK_NULL_HANDLE) layout = shadowPipeline_.getLayout();
    vkCmdPushConstants(cmd, layout, VK_SHADER_STAGE_VERTEX_BIT,
                       0, sizeof(push), push.data());

    for (auto& entry : primitives_) {
        if (nodeFilter_ >= 0 && entry->nodeIndex != nodeFilter_) continue;
        if (shaders_.alphaMaskedSkinnedShadows && (instances || (skinnedShadowPipeline_ && layout == skinnedShadowPipeline_->getLayout()))) {
            if (materials_.empty()) continue;
            const int index = entry->materialIndex >= 0 && entry->materialIndex < int(materials_.size()) ? entry->materialIndex : 0;
            const VkDescriptorSet material = materials_[index]->descriptorSet(frameIndex);
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 1, 1, &material, 0, nullptr);
        }
        VkBuffer     vbuf   = entry->mesh.vertexBuffer();
        VkDeviceSize offset = 0;
        vkCmdBindVertexBuffers(cmd, 0, 1, &vbuf, &offset);
        if (instances) vkCmdBindVertexBuffers(cmd, 1, 1, &instances->buffer, &instances->offset);
        const uint32_t copies = instances ? instances->count : 1;

        if (entry->mesh.hasIndices()) {
            vkCmdBindIndexBuffer(cmd, entry->mesh.indexBuffer(), 0, entry->mesh.indexType());
            vkCmdDrawIndexed(cmd, entry->mesh.indexCount(), copies, 0, 0, 0);
        } else {
            vkCmdDraw(cmd, entry->mesh.vertexCount(), copies, 0, 0);
        }
    }
}

void GltfSceneRenderer::setShadowMap(VkImageView shadowView, VkSampler shadowSampler, const glm::mat4& lightVP)
{
    shadowView_    = shadowView;
    shadowSampler_ = shadowSampler;
    shadowVP_      = lightVP;
    shadowEnabled_ = 1;
    if (ctx_) updateGlobalDescriptorSets(ctx_->getDevice());
}

void GltfSceneRenderer::setShadowMaps(VkImageView shadowView, VkSampler sampler, const glm::mat4& lightVP,
                                      VkImageView arrayView, VkBuffer block, VkDeviceSize blockSize)
{
    shadowArrayView_ = arrayView;
    shadowBlock_     = block;
    shadowBlockSize_ = blockSize;
    setShadowMap(shadowView, sampler, lightVP); // writes the descriptors
}

void GltfSceneRenderer::setVolumeShadowMap(VkImageView arrayView, VkSampler sampler)
{
    volumeShadowView_    = arrayView;
    volumeShadowSampler_ = sampler;
    if (ctx_) updateGlobalDescriptorSets(ctx_->getDevice());
}

void GltfSceneRenderer::clearVolumeShadowMap()
{
    volumeShadowView_    = VK_NULL_HANDLE;
    volumeShadowSampler_ = VK_NULL_HANDLE;
    if (ctx_) updateGlobalDescriptorSets(ctx_->getDevice());
}

void GltfSceneRenderer::clearShadowMap()
{
    shadowView_    = VK_NULL_HANDLE;
    shadowSampler_ = VK_NULL_HANDLE;
    shadowEnabled_ = 0;
    if (ctx_) updateGlobalDescriptorSets(ctx_->getDevice());
}

void GltfSceneRenderer::buildDocumentResources()
{
    VkDevice device = ctx_->getDevice();

    uint32_t matCount = doc_->materials.empty() ? 1u : static_cast<uint32_t>(doc_->materials.size());
    if (!descriptors_.createMaterialPool(device, matCount))
        fprintf(stderr, "[GltfSceneRenderer] material descriptor pool creation failed; materials may not render\n");

    if (doc_->materials.empty()) {
        GltfMaterial gltfMat;
        auto mat = std::make_unique<GltfGpuMaterial>();
        if (!mat->build(*ctx_, *pool_, *doc_, gltfMat,
                   descriptors_.materialLayout(), descriptors_.materialPool(),
                   fallbacks_->view, fallbacks_->sampler.get()))
            fprintf(stderr, "[GltfSceneRenderer] failed to build default material\n");
        materials_.push_back(std::move(mat));
    } else {
        for (const auto& gltfMat : doc_->materials) {
            auto mat = std::make_unique<GltfGpuMaterial>();
            if (!mat->build(*ctx_, *pool_, *doc_, gltfMat,
                       descriptors_.materialLayout(), descriptors_.materialPool(),
                       fallbacks_->view, fallbacks_->sampler.get()))
                fprintf(stderr, "[GltfSceneRenderer] failed to build material '%s'\n", gltfMat.name.c_str());
            materials_.push_back(std::move(mat));
        }
    }

    hasBlendMaterials_ = false;
    hasRefractiveMaterials_ = false;
    for (const auto& mat : materials_) if (mat->isRefractive()) { hasRefractiveMaterials_ = true; break; }
    for (const auto& mat : materials_) {
        if (mat->isBlend()) { hasBlendMaterials_ = true; break; }
    }

    int sceneIdx = doc_->defaultScene;
    if (sceneIdx < 0 || sceneIdx >= (int)doc_->scenes.size()) sceneIdx = 0;
    if (!doc_->scenes.empty()) {
        for (int rootNode : doc_->scenes[sceneIdx].nodes)
            traverseNode(*doc_, rootNode, glm::mat4(1.f), *ctx_, *pool_);
    }

    ready_ = true;
}

void GltfSceneRenderer::clearDocumentResources()
{
    if (!ctx_) return;
    VkDevice device = ctx_->getDevice();

    for (auto& entry : primitives_) entry->mesh.destroy(device);
    primitives_.clear();

    for (auto& mat : materials_) mat->destroy(device);
    materials_.clear();

    // materialIndex keys no longer correspond to the same materials once materials_ is rebuilt
    // by the next buildDocumentResources() -- an override left in place could silently apply to
    // an unrelated material. Only the (non-owning) mapping is dropped -- the pooled VkPipeline
    // objects themselves survive for potential reuse by the next document (see
    // materialPipelineVariants_'s comment) and are only destroyed at onCleanup().
    materialPipelineOverrides_.clear();
    destroyCustomMaterials(device);

    descriptors_.destroyMaterialPool(device);
    hasRefractiveMaterials_ = false;
    hasBlendMaterials_ = false;
    ready_ = false;
}

void GltfSceneRenderer::loadDocument(const GltfDocument& doc)
{
    if (ctx_) {
        vkDeviceWaitIdle(ctx_->getDevice());
        clearDocumentResources();
    }
    doc_ = &doc;
    // Node/clip indices from the previous document don't carry over.
    objAnim_.reset(doc_);
    if (ctx_) buildDocumentResources();
}

bool GltfSceneRenderer::updateMorphedPositions(int meshIndex, int primIndex, const std::vector<glm::vec3>& positions, int nodeIndex)
{
    if (!ready_ || !ctx_ || !pool_) return false;
    applyObjectAnimation(); // Update bake matrices before uploading local-space morph geometry.
    bool updated = false;
    for (auto& entry : primitives_) {
        if (entry->meshIndex != meshIndex || entry->primIndex != primIndex ||
            (nodeIndex >= 0 && entry->nodeIndex != nodeIndex)) continue;
        if (!entry->mesh.updatePositions(*ctx_, *pool_, positions)) return false;
        // Preserve deformation when a later object-animation update re-bakes this entry.
        if (!entry->localPos.empty()) entry->localPos = positions;
        updated = true;
    }
    return updated;
}

bool GltfSceneRenderer::updateMorphedGeometry(int meshIndex, int primIndex,
                                              const std::vector<glm::vec3>& positions,
                                              const std::vector<glm::vec3>& normals, int nodeIndex)
{
    if (!ready_ || !ctx_ || !pool_) return false;
    applyObjectAnimation();
    bool updated = false;
    for (auto& entry : primitives_) {
        if (entry->meshIndex != meshIndex || entry->primIndex != primIndex ||
            (nodeIndex >= 0 && entry->nodeIndex != nodeIndex)) continue;
        if (!entry->mesh.updatePositionsAndNormals(*ctx_, *pool_, positions, normals)) return false;
        if (!entry->localPos.empty()) {
            entry->localPos = positions;
            entry->localNrm = normals;
        }
        updated = true;
    }
    return updated;
}

void GltfSceneRenderer::setCamera(const glm::mat4& view, const glm::mat4& proj,
                                   const glm::vec3& eye)
{
    extView_ = view;
    extProj_ = proj;
    extEye_  = eye;
    useExternalCamera_ = true;
}

void GltfSceneRenderer::setEnvironment(VkImageView envView, VkSampler envSampler)
{
    envView_    = envView;
    envSampler_ = envSampler;
    recomputeIBL();
    if (ctx_) updateGlobalDescriptorSets(ctx_->getDevice());
    // Skybox shows the same environment IBL samples from -- keep both in sync on every change
    // (initial load, HDRI swap, and ClearEnvironmentHDR's revert to the placeholder alike).
    if (skybox_) skybox_->setCubeMap(ctx_->getDevice(), envView, envSampler);
}

void GltfSceneRenderer::recomputeIBL()
{
    if (!ctx_) return; // deferred: onInit() calls this again once ctx_/pool_ exist
    if (sharedIbl_) return; // the owner of the shared result computes it

    if (iblResult_.isValid())
        iblPrecomputer_.destroy(ctx_->getDevice(), iblResult_);

    if (envView_ == VK_NULL_HANDLE) return; // no environment set (yet) -- nothing to precompute
    if (auto result = iblPrecomputer_.compute(*ctx_, *pool_, envView_, envSampler_, shaders_.ibl))
        iblResult_ = *result;
    // else: Shaders::ibl was empty or a pass failed -- iblResult_ stays invalid,
    // updateGlobalDescriptorSets() falls back to sampling envView_ directly (old behavior).
}

void GltfSceneRenderer::setLight(const glm::vec4& pos, const glm::vec4& color)
{
    lightPos_   = pos;
    lightColor_ = color;
}

void GltfSceneRenderer::setPunctualLights(std::vector<LightEntry> lights, float ambient, bool unlit, float depthNear, float depthFar, bool studioShading)
{
    lightManager_ = LightManager{}; // clear (LightManager has no bulk-clear method of its own)
    if (ambient >= 0.f) lightManager_.setAmbient(ambient);
    lightManager_.setUnlit(unlit);
    lightManager_.setDepthRange(depthNear, depthFar);
    lightManager_.setStudioShading(studioShading);
    lightManager_.setFog(glm::vec3(fog_), fog_.w, fogHeightFalloff_);
    for (const auto& l : lights) {
        if (lightManager_.addLight(l) < 0) {
            std::fprintf(stderr, "[GltfSceneRenderer] setPunctualLights: dropping light(s) beyond "
                                  "LightManager::kMaxLights=%d\n", LightManager::kMaxLights);
            break;
        }
    }
    // Written to lightUbos_ on the next onUpdate(); onInit() already seeded an empty buffer for
    // any frame that renders before that (e.g. the very first frame after a fresh onInit()).
}

// ============================================================
//  IVkSubRenderer::onUpdate  — compute MVP and write GlobalUBO
// ============================================================

void GltfSceneRenderer::onUpdate(uint32_t frameIndex) {
    if (!ready_) return;

    applyObjectAnimation(); // no-op unless a clip is set and the time/clip changed

    GlobalUBO cam{};
    cam.model          = modelMatrix_;
    cam.lightVP        = shadowVP_;
    cam.lightPos       = lightPos_;
    cam.lightColor     = lightColor_;
    cam.useIBL         = useIBL_;
    cam.shadowEnabled  = shadowEnabled_;
    cam.shadowBias     = shadowBias_;
    cam.shadowStrength = shadowStrength_;
    cam.exposure       = exposure_;
    cam.displayMode    = displayMode_;
    cam.volumeShadowVP = volumeShadowVP_;
    cam.volumeShadowParams = volumeShadowView_ != VK_NULL_HANDLE ? volumeShadowParams_ : glm::vec4(0.f);

    if (useExternalCamera_) {
        cam.view   = extView_;
        cam.proj   = extProj_;
        cam.camPos = glm::vec4(extEye_, 1.f);
    } else {
        glm::vec3 eye = cameraPosition();
        float aspect = (extent_.height > 0)
            ? static_cast<float>(extent_.width) / static_cast<float>(extent_.height)
            : 1.f;
        cam.view   = glm::lookAt(eye, camTarget_, glm::vec3(0.f, 1.f, 0.f));
        cam.proj   = glm::perspective(glm::radians(fovDeg_), aspect, 0.001f, 1000.f);
        cam.proj[1][1] *= -1.f; // Vulkan Y flip
        cam.camPos = glm::vec4(eye, 1.f);
    }

    globalUbos_[frameIndex].write(&cam, sizeof(GlobalUBO));

    if (skybox_ && useSkybox_) {
        // Same view/proj as the main pass, but with translation stripped from the view matrix
        // (a skybox only ever rotates with the camera, never translates -- VkSkyBoxRenderer::
        // Buffer's own doc comment) -- same recipe as VkRendererView's SkyBox mode.
        Phantom::VKG::VkSkyBoxRenderer::Buffer skyBuf;
        skyBuf.projectionMatrix = cam.proj;
        glm::mat4 viewNoTranslation = cam.view;
        viewNoTranslation[3] = glm::vec4(0.f, 0.f, 0.f, cam.view[3].w);
        skyBuf.viewMatrix = viewNoTranslation;
        skyBuf.exposure = cam.exposure; // same linear-HDR scale as the shaded geometry
        skybox_->upload(skyBuf, frameIndex);
    }

    // BoneUBO: entries beyond skinMatrices_'s size (including the whole array, if
    // updateSkinMatrices() was never called) default to identity -- see BoneUBO's comment.
    BoneUBO bones;
    const size_t suppliedCount = std::min(skinMatrices_.size(), static_cast<size_t>(kMaxGltfBones));
    for (size_t i = 0; i < suppliedCount; ++i)
        bones.bones[i] = skinMatrices_[i];
    for (size_t i = suppliedCount; i < kMaxGltfBones; ++i)
        bones.bones[i] = glm::mat4(1.f);
    boneUbos_[frameIndex].write(&bones, sizeof(BoneUBO));

    lightManager_.uploadUBO(lightUbos_[frameIndex]);

    if (!scalarField_.empty()) {
        auto& buffer = scalarBuffers_[frameIndex];
        const VkDeviceSize bytes = scalarField_.size() * sizeof(glm::vec4);
        if (!buffer.isValid() || buffer.getSize() < bytes) {
            // VkAppBase has waited for this frame slot's fence before onUpdate.
            buffer.destroy(ctx_->getDevice());
            if (!buffer.createMapped(*ctx_, bytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT)) {
                fprintf(stderr, "[GltfSceneRenderer] Scalar field allocation failed\n");
                ready_ = false;
                return;
            }
            descriptors_.updateScalarField(ctx_->getDevice(), frameIndex, {buffer.get(), bytes});
        }
        buffer.write(scalarField_.data(), bytes);
        vmaFlushAllocation(ctx_->getAllocator(), buffer.getVmaAllocation(), 0, bytes);
    }
}

// ============================================================
//  Per-material shader graph override (Phase 4C, ".phmat")
// ============================================================

bool GltfSceneRenderer::setMaterialShaderOverride(int materialIndex, const std::vector<uint32_t>& fragSpv, std::string* outError)
{
    if (!ctx_ || renderPass_ == VK_NULL_HANDLE) {
        if (outError) *outError = "setMaterialShaderOverride() called before onInit()";
        return false;
    }
    if (materialIndex < 0 || materialIndex >= static_cast<int>(materials_.size())) {
        if (outError) *outError = "material index out of range";
        return false;
    }
    if (fragSpv.empty()) {
        if (outError) *outError = "empty fragment SPIR-V";
        return false;
    }

    if (!ensureCustomMaterial(materialIndex, outError)) return false;

    const GltfGpuMaterial& mat = *materials_[materialIndex];

    // Mirrors which of the 4 shared pipeline variants this material would otherwise have drawn
    // through -- a .phmat graph replaces the fragment math, not the alpha-mode/culling policy.
    GltfPipelineVariantPool::Key key;
    key.fragSpvHash = GltfPipelineVariantPool::hashSpirv(fragSpv);
    const GltfFixedFunctionState ff = gltfFixedFunctionState(mat.isBlend(), mat.doubleSided(), cullMode_);
    key.cullMode    = ff.cullMode;
    key.blendEnable = ff.blendEnable;
    key.depthWrite  = ff.depthWrite;

    // Phase 4C item 5 ("shader variant"): identical compiled SPIR-V + fixed-function state
    // already has a pipeline -- reuse it instead of building a redundant one.
    Phantom::VKG::VulkanPipeline* variant = materialPipelineVariants_.find(key);
    if (!variant) {
        Phantom::VKG::PipelineConfig cfg;
        cfg.vertSpv = shaders_.vertSpv; // gltf.vert is unchanged -- only the fragment stage differs
        cfg.fragSpv = fragSpv;
        {
            auto bd = GltfGpuMesh::Vertex::getBindingDescription();
            cfg.bindingDescs = { bd };
            cfg.attrDescs    = GltfGpuMesh::Vertex::getAttributeDescriptions();
        }
        cfg.descriptorSetLayouts = { descriptors_.globalLayout(), descriptors_.materialLayout(), customLayout_.get() };
        // Must match the push constant
        // range of mainPipelines_' 4 variants exactly (see onInit()'s comment) -- onRender()/renderInstances() push the model
        // matrix once via mainPipelines_->layout() and rely on every pipeline they might bind
        // afterward (this override included) declaring a compatible range at the same offset.
        cfg.pushConstantRanges = { VkPushConstantRange{ VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(glm::mat4) } };
        cfg.cullMode        = key.cullMode;
        cfg.blendEnable     = key.blendEnable;
        cfg.depthWrite      = key.depthWrite;
        cfg.pipelineCache   = materialPipelineCache_.get(); // Phase 4C item 5 ("pipeline cache")

        auto newPipeline = std::make_unique<Phantom::VKG::VulkanPipeline>();
        if (!newPipeline->create(*ctx_, renderPass_, cfg)) {
            if (outError) *outError = "pipeline creation failed (see stderr for the glslc/Vulkan validation log)";
            return false; // any previous pipeline for this material (shared, or an earlier override) is untouched
        }

        // Phase 4C item 5 ("GPU marker"): name the pipeline for RenderDoc/Nsight/PIX capture --
        // no-op if VK_EXT_debug_utils isn't enabled (see VulkanDebugUtils.h's comment).
        char hashHex[17];
        std::snprintf(hashHex, sizeof(hashHex), "%016llx", static_cast<unsigned long long>(key.fragSpvHash));
        Phantom::VKG::DebugUtils::setObjectName(ctx_->getInstance(), ctx_->getDevice(),
            VK_OBJECT_TYPE_PIPELINE, reinterpret_cast<uint64_t>(newPipeline->getPipeline()),
            (std::string("phmat:") + hashHex).c_str());

        variant = materialPipelineVariants_.add(key, std::move(newPipeline), ctx_->getDevice());
    }

    materialPipelineOverrides_[materialIndex] = variant; // non-owning; overwrites any previous entry
    return true;
}

bool GltfSceneRenderer::ensureCustomMaterial(int materialIndex, std::string* outError)
{
    if (customMaterials_.count(materialIndex)) return true;
    const VkDevice device = ctx_->getDevice();
    if (!customLayout_.isValid()) {
        std::vector<VkDescriptorSetLayoutBinding> bindings(9);
        for (uint32_t i = 0; i < 9; ++i) {
            bindings[i] = VkDescriptorSetLayoutBinding{};
            bindings[i].binding = i;
            bindings[i].descriptorType = i == 0 ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER : VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            bindings[i].descriptorCount = 1;
            bindings[i].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
        }
        if (!customLayout_.create(device, bindings)) { if (outError) *outError = "cannot create the material parameter layout"; return false; }
    }
    if (!customPool_.isValid()) {
        if (!customPool_.create(device, { {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 64}, {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 64 * 8} }, 64)) {
            if (outError) *outError = "cannot create the material parameter pool";
            return false;
        }
    }
    auto custom = std::make_unique<CustomMaterial>();
    const VkDeviceSize size = sizeof(float) * 4 * kMaterialShaderParamVec4s;
    if (!custom->ubo.createMapped(*ctx_, size, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT)) { if (outError) *outError = "cannot create the material parameter buffer"; return false; }
    const std::vector<float> zeros(4 * kMaterialShaderParamVec4s, 0.f);
    custom->ubo.write(zeros.data(), size);
    auto sets = customPool_.allocateSets(device, { customLayout_.get() });
    if (sets.empty()) { custom->ubo.destroy(device); if (outError) *outError = "too many overridden materials (64 at most)"; return false; }
    custom->set = sets[0];
    VkDescriptorBufferInfo bufferInfo{ custom->ubo.getBuffer(), 0, size };
    VkDescriptorImageInfo imageInfo{ fallbacks_->sampler.get(), fallbacks_->view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
    std::vector<VkWriteDescriptorSet> writes(9);
    for (uint32_t i = 0; i < 9; ++i) {
        writes[i] = VkWriteDescriptorSet{};
        writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[i].dstSet = custom->set; writes[i].dstBinding = i; writes[i].descriptorCount = 1;
        writes[i].descriptorType = i == 0 ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER : VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        if (i == 0) writes[i].pBufferInfo = &bufferInfo; else writes[i].pImageInfo = &imageInfo;
    }
    vkUpdateDescriptorSets(device, static_cast<uint32_t>(writes.size()), writes.data(), 0, nullptr);
    customMaterials_[materialIndex] = std::move(custom);
    return true;
}

void GltfSceneRenderer::destroyCustomTexture(VkDevice device, CustomTexture& texture)
{
    if (texture.sampler) vkDestroySampler(device, texture.sampler, nullptr);
    texture.sampler = VK_NULL_HANDLE;
    if (texture.view) vkDestroyImageView(device, texture.view, nullptr);
    if (texture.image) vkDestroyImage(device, texture.image, nullptr);
    if (texture.memory) vkFreeMemory(device, texture.memory, nullptr);
    texture.view = VK_NULL_HANDLE; texture.image = VK_NULL_HANDLE; texture.memory = VK_NULL_HANDLE;
}

bool GltfSceneRenderer::setMaterialShaderTexture(int materialIndex, uint32_t slot, const uint8_t* rgba, uint32_t width, uint32_t height, bool srgb,
                                                 std::string* outError)
{
    auto it = customMaterials_.find(materialIndex);
    if (it == customMaterials_.end()) {
        if (outError) *outError = "the material has no shader override (call setMaterialShaderOverride() first)";
        return false;
    }
    if (slot >= kMaterialShaderTextureSlots) { if (outError) *outError = "texture slot out of range (0..7)"; return false; }
    const VkDevice device = ctx_->getDevice();
    CustomMaterial& custom = *it->second;
    CustomTexture fresh;
    VkImageView view = fallbacks_->view;
    VkSampler sampler = fallbacks_->sampler.get();
    if (rgba) {
        uint32_t mips = 1;
        if (width == 0 || height == 0 ||
            !Phantom::VKG::VulkanImage::createFromPixels(*ctx_, *pool_, rgba, 4, width, height,
                srgb ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM, true, fresh.image, fresh.memory, fresh.view, &mips)) {
            if (outError) *outError = "cannot upload the texture";
            return false;
        }
        Phantom::VKG::VulkanSampler made;
        if (!made.create(device, VK_FILTER_LINEAR, VK_SAMPLER_ADDRESS_MODE_REPEAT, false, 1.f, static_cast<float>(mips))) {
            destroyCustomTexture(device, fresh);
            if (outError) *outError = "cannot create the texture sampler";
            return false;
        }
        fresh.sampler = made.get();   // VulkanSampler does not own on destruction: the handle moves into CustomTexture
        view = fresh.view; sampler = fresh.sampler;
    }
    VkDescriptorImageInfo imageInfo{ sampler, view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
    VkWriteDescriptorSet write{};
    write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    write.dstSet = custom.set; write.dstBinding = slot + 1; write.descriptorCount = 1;
    write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER; write.pImageInfo = &imageInfo;
    vkUpdateDescriptorSets(device, 1, &write, 0, nullptr);
    destroyCustomTexture(device, custom.textures[slot]);
    custom.textures[slot] = fresh;
    return true;
}

void GltfSceneRenderer::destroyCustomMaterials(VkDevice device)
{
    for (auto& entry : customMaterials_) {
        for (auto& texture : entry.second->textures) destroyCustomTexture(device, texture);
        entry.second->ubo.destroy(device);
    }
    customMaterials_.clear();   // the sets die with the pool
    customPool_.destroy(device);
    customLayout_.destroy(device);
}

bool GltfSceneRenderer::setMaterialShaderParams(int materialIndex, const float* values, uint32_t floatCount, std::string* outError)
{
    auto it = customMaterials_.find(materialIndex);
    if (it == customMaterials_.end()) {
        if (outError) *outError = "the material has no shader override (call setMaterialShaderOverride() first)";
        return false;
    }
    if (floatCount > 4 * kMaterialShaderParamVec4s || (floatCount && !values)) {
        if (outError) *outError = "too many parameters (at most 64 vec4)";
        return false;
    }
    std::vector<float> data(4 * kMaterialShaderParamVec4s, 0.f);
    for (uint32_t i = 0; i < floatCount; ++i) data[i] = values[i];
    it->second->ubo.write(data.data(), sizeof(float) * data.size());
    return true;
}

void GltfSceneRenderer::clearMaterialShaderOverride(int materialIndex)
{
    // Only drops materialIndex's mapping -- the pooled VkPipeline itself may still be referenced
    // by another material/document (see materialPipelineVariants_'s comment) and is never
    // destroyed here.
    materialPipelineOverrides_.erase(materialIndex);
}

bool GltfSceneRenderer::hasMaterialShaderOverride(int materialIndex) const
{
    return materialPipelineOverrides_.count(materialIndex) != 0;
}

// ============================================================
//  IVkSubRenderer::onRender
// ============================================================

void GltfSceneRenderer::onRender(VkCommandBuffer cmd, uint32_t frameIndex) {
    if (!ready_ || !visible_) return;
    if (primitives_.empty()) {
        // No glTF geometry loaded (or none visible) -- still draw the skybox alone if enabled,
        // rather than bailing out like every primitive-drawing path below does.
        if (useSkybox_ && skybox_ && skybox_->isValid()) skybox_->render(cmd, frameIndex);
        return;
    }

    // Bind global descriptor set (set=0) once for all primitives. All 4 pipeline variants (and
    // any .phmat override pipeline) share the same descriptor set layouts + push constant range
    // (see onInit()), so mainPipelines_->layout() works here regardless of which pipeline ends up bound
    // first in renderPrimitivesWithModel()'s draw loop.
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS,
                            mainPipelines_->layout(), 0, 1, descriptors_.globalSet(frameIndex), 0, nullptr);
    renderPrimitivesWithModel(cmd, frameIndex, modelMatrix_);

    // Skybox last: VkSkyBoxRenderer's pipeline writes depth=1.0 (max) with depthWrite off and a
    // LEQUAL compare, so drawing it after every opaque/blend primitive lets the depth test reject
    // it wherever real geometry already covered a pixel -- standard "skybox last" optimization,
    // not required for correctness (either order composites the same way).
    if (useSkybox_ && skybox_ && skybox_->isValid()) skybox_->render(cmd, frameIndex);
}

bool GltfSceneRenderer::createSubsurfacePipelines(Phantom::VKG::VulkanContext& context, VkRenderPass pass, const std::array<std::vector<uint32_t>,4>& fragments) {
    if (!ready_ || !ctx_ || pass == VK_NULL_HANDLE) return false;
    Phantom::VKG::PipelineConfig config;
    config.vertSpv=shaders_.vertSpv;
    config.bindingDescs={GltfGpuMesh::Vertex::getBindingDescription()};
    config.attrDescs=GltfGpuMesh::Vertex::getAttributeDescriptions();
    config.descriptorSetLayouts={descriptors_.globalLayout(),descriptors_.materialLayout()};
    config.pushConstantRanges={{VK_SHADER_STAGE_VERTEX_BIT,0,sizeof(glm::mat4)}};
    for (size_t i=0;i<4;++i) {
        config.fragSpv=fragments[i];
        subsurfacePipelines_[i] = config.fragSpv.empty() ? nullptr : resources().mainPipelines(context,pass,config,cullMode_,false);
        if (!subsurfacePipelines_[i]) {
            for (auto& pipeline:subsurfacePipelines_) pipeline.reset();
            return false;
        }
    }
    return true;
}

void GltfSceneRenderer::renderSubsurfaceInstances(VkCommandBuffer cmd,uint32_t frameIndex,
    const std::vector<glm::mat4>& matrices,uint32_t output) {
    if (!ready_ || !visible_ || output>=4) return;
    if (!subsurfacePipelines_[output]) return;
    auto& pipeline=*subsurfacePipelines_[output];
    vkCmdBindDescriptorSets(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,pipeline.layout(),0,1,descriptors_.globalSet(frameIndex),0,nullptr);
    for (const auto& matrix:matrices) renderPrimitivesWithModel(cmd,frameIndex,matrix,false,&pipeline);
}

void GltfSceneRenderer::renderInstances(VkCommandBuffer cmd, uint32_t frameIndex,
                                         const std::vector<glm::mat4>& modelMatrices, bool deferBlend) {
    if (!ready_ || !visible_ || primitives_.empty() || modelMatrices.empty()) return;

    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS,
                            mainPipelines_->layout(), 0, 1, descriptors_.globalSet(frameIndex), 0, nullptr);
    const DrawFilter filter = refractionPass_ ? DrawFilter::SkipRefractive : DrawFilter::All;
    for (const glm::mat4& model : modelMatrices)
        renderPrimitivesWithModel(cmd, frameIndex, model, false, nullptr, filter, nullptr, deferBlend);

    if (useSkybox_ && skybox_ && skybox_->isValid()) skybox_->render(cmd, frameIndex); // once, not per instance
}

void GltfSceneRenderer::setRefractionPass(bool active, VkImageView behindView, VkSampler behindSampler)
{
    active = active && hasRefractiveMaterials_ && behindView != VK_NULL_HANDLE && behindSampler != VK_NULL_HANDLE;
    refractionPass_ = active;
    lightManager_.setRefractionActive(active);
    const VkImageView view = active ? behindView : VK_NULL_HANDLE;
    const VkSampler sampler = active ? behindSampler : VK_NULL_HANDLE;
    if (view == behindView_ && sampler == behindSampler_) return;
    behindView_ = view;
    behindSampler_ = sampler;
    if (ctx_) updateGlobalDescriptorSets(ctx_->getDevice());
}

void GltfSceneRenderer::renderRefractiveInstances(VkCommandBuffer cmd, uint32_t frameIndex,
                                                  const std::vector<glm::mat4>& modelMatrices)
{
    if (!ready_ || !visible_ || !refractionPass_ || modelMatrices.empty()) return;
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS,
                            mainPipelines_->layout(), 0, 1, descriptors_.globalSet(frameIndex), 0, nullptr);
    for (const glm::mat4& model : modelMatrices)
        renderPrimitivesWithModel(cmd, frameIndex, model, false, nullptr, DrawFilter::OnlyRefractive);
}

void GltfSceneRenderer::renderSampledLight(VkCommandBuffer cmd, uint32_t frameIndex,
                                         VkDescriptorSet shadowSet, const GltfSampledLight& light) {
    if (!ready_ || !visible_ || primitives_.empty()) return;
    if (!sampledLightReady_ || shadowSet==VK_NULL_HANDLE) { onRender(cmd,frameIndex); return; }
    const auto layout=sampledLightPipelines_.layout();
    vkCmdBindDescriptorSets(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,layout,0,1,descriptors_.globalSet(frameIndex),0,nullptr);
    vkCmdBindDescriptorSets(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,layout,2,1,&shadowSet,0,nullptr);
    vkCmdPushConstants(cmd,layout,VK_SHADER_STAGE_FRAGMENT_BIT,sizeof(glm::mat4),sizeof(light),&light);
    renderPrimitivesWithModel(cmd,frameIndex,modelMatrix_,true);
}

void GltfSceneRenderer::renderPrimitivesWithModel(VkCommandBuffer cmd, uint32_t frameIndex, const glm::mat4& model,
                                                bool sampledLight, GltfMainPipelines* separated, DrawFilter filter,
                                                const InstanceRange* instances, bool deferBlend, int onlyPrimitive) {
    auto& pipelines=instances?*instancedPipelines_:separated?*separated:(sampledLight?sampledLightPipelines_:*mainPipelines_);
    // Recorded into the command buffer verbatim (unlike GlobalUBO::model, a single host-visible
    // value every draw recorded against this frame's descriptor set reads at *execution* time --
    // see setModelMatrix()'s comment) -- vkCmdPushConstants is what lets renderInstances() draw
    // the same GPU mesh/pipeline resources more than once per frame, each with its own model,
    // without one instance's transform silently winning over another's the way writing
    // GlobalUBO::model twice before a single submit would (renderShadowCasters() already relies
    // on this same property for lightVP/model below).
    vkCmdPushConstants(cmd, pipelines.layout(), VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(glm::mat4), &model);

    VkPipeline boundPipeline = VK_NULL_HANDLE; // force the first draw to bind explicitly

    auto materialIndexFor = [&](PrimitiveEntry* entry) -> int {
        return (entry->materialIndex >= 0 && entry->materialIndex < (int)materials_.size())
             ? entry->materialIndex : 0;
    };
    // A material with a successful setMaterialShaderOverride() draws through its own pipeline
    // instead of one of the 4 shared variants below (see that method's comment).
    auto overridePipelineFor = [&](int matIdx) -> Phantom::VKG::VulkanPipeline* {
        // Overrides are surface shaders. Diagnostic and line pipelines must retain their own
        // rasterization and fragment stages, even when a material has a custom shader.
        if (sampledLight || wireframe_ || displayMode_ != 0) return nullptr;
        auto it = materialPipelineOverrides_.find(matIdx);
        return it != materialPipelineOverrides_.end() ? it->second : nullptr;
    };

    auto draw = [&](PrimitiveEntry* entry, GltfGpuMaterial* mat, Phantom::VKG::VulkanPipeline& matPipeline, bool isPhmatOverride) {
        if (matPipeline.getPipeline() != boundPipeline) {
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, matPipeline.getPipeline());
            boundPipeline = matPipeline.getPipeline();
        }

        // Bind per-material descriptor set (set=1)
        VkDescriptorSet ds = mat->descriptorSet(frameIndex);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                matPipeline.getLayout(), 1, 1, &ds, 0, nullptr);
        if (isPhmatOverride) {   // set 2: the override shader's parameters
            auto custom = customMaterials_.find(materialIndexFor(entry));
            if (custom != customMaterials_.end())
                vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, matPipeline.getLayout(), 2, 1, &custom->second->set, 0, nullptr);
        }

        VkBuffer     vbuf   = entry->mesh.vertexBuffer();
        VkDeviceSize offset = 0;
        vkCmdBindVertexBuffers(cmd, 0, 1, &vbuf, &offset);
        if (instances) vkCmdBindVertexBuffers(cmd, 1, 1, &instances->buffer, &instances->offset);
        const uint32_t copies = instances ? instances->count : 1;

        // Phase 4C item 5 ("GPU marker"): label draws going through a .phmat override pipeline so
        // they stand out in a RenderDoc/Nsight/PIX capture -- no-op if VK_EXT_debug_utils isn't
        // enabled (see VulkanDebugUtils.h's comment).
        if (isPhmatOverride)
            Phantom::VKG::DebugUtils::beginLabel(ctx_->getInstance(), cmd, "phmat override", 0.8f, 0.2f, 0.8f, 1.f);

        if (entry->mesh.hasIndices()) {
            vkCmdBindIndexBuffer(cmd, entry->mesh.indexBuffer(), 0, entry->mesh.indexType());
            vkCmdDrawIndexed(cmd, entry->mesh.indexCount(), copies, 0, 0, 0);
        } else {
            vkCmdDraw(cmd, entry->mesh.vertexCount(), copies, 0, 0);
        }

        if (isPhmatOverride)
            Phantom::VKG::DebugUtils::endLabel(ctx_->getInstance(), cmd);
    };

    // Pass 1: opaque + alpha MASK, depth write on, in build (traversal) order. alpha-BLEND
    // primitives are set aside for pass 2 instead of drawn here.
    std::vector<PrimitiveEntry*> blendEntries;
    for (auto& entryPtr : primitives_) {
        PrimitiveEntry* entry = entryPtr.get();
        if (onlyPrimitive >= 0 && entry != primitives_[onlyPrimitive].get()) continue;
        if (nodeFilter_ >= 0 && entry->nodeIndex != nodeFilter_) continue;
        if (filter != DrawFilter::All && (materials_[materialIndexFor(entry)]->isRefractive() != (filter == DrawFilter::OnlyRefractive))) continue;
        int matIdx = materialIndexFor(entry);
        GltfGpuMaterial* mat = materials_[matIdx].get();
        if (hasBlendMaterials_ && mat->isBlend()) {
            if (!deferBlend) blendEntries.push_back(entry);
            continue;
        }
        if (Phantom::VKG::VulkanPipeline* ov = separated ? nullptr : overridePipelineFor(matIdx))
            draw(entry, mat, *ov, true);
        else
            draw(entry, mat, pipelines.select(false, mat->doubleSided() || displayMode_ == 3 || wireframe_, wireframe_ && !sampledLight), false);
    }

    // Pass 2: alpha BLEND, depth write off, back-to-front (painter's algorithm) so overlapping
    // BLEND surfaces composite correctly against each other, not just against the opaque pass.
    // Sort key is each primitive's rest-pose AABB center transformed by its build-time world
    // matrix -- exact for static geometry, an approximation for an object-animated or skinned
    // BLEND primitive (rare in practice; re-sorting every frame from live transforms would need
    // per-primitive current-world tracking that object animation/skinning don't expose today).
    if (!sampledLight && !separated && !blendEntries.empty()) {
        sortFarthestFirst(blendEntries, model, currentEyePosition());
        for (PrimitiveEntry* entry : blendEntries) {
            int matIdx = materialIndexFor(entry);
            GltfGpuMaterial* mat = materials_[matIdx].get();
            if (Phantom::VKG::VulkanPipeline* ov = overridePipelineFor(matIdx))
                draw(entry, mat, *ov, true);
            else
                draw(entry, mat, mainPipelines_->select(true, mat->doubleSided() || displayMode_ == 3 || wireframe_, wireframe_), false);
        }
    }
}

void GltfSceneRenderer::collectBlendDraws(const std::vector<glm::mat4>& modelMatrices, std::vector<BlendDraw>& draws, int auxiliarySlot) {
    if (!ready_ || !visible_ || !hasBlendMaterials_) return;
    const bool auxiliary = auxiliarySlot >= 0;
    if (auxiliary && (auxiliarySlot >= static_cast<int>(auxiliaryViews_.size()) || !auxiliaryViews_[auxiliarySlot])) return;
    const glm::vec3 eye = auxiliary ? auxiliaryViews_[auxiliarySlot]->eye : currentEyePosition();
    for (const glm::mat4& model : modelMatrices)
        for (uint32_t i = 0; i < primitives_.size(); ++i) {
            const PrimitiveEntry& entry = *primitives_[i];
            const int index = entry.materialIndex >= 0 && entry.materialIndex < static_cast<int>(materials_.size()) ? entry.materialIndex : 0;
            const GltfGpuMaterial& mat = *materials_[index];
            if (!mat.isBlend() || (nodeFilter_ >= 0 && entry.nodeIndex != nodeFilter_)) continue;
            // Solid glass has a pass of its own, and reflections leave it out.
            if (mat.isRefractive() && (auxiliary || refractionPass_)) continue;
            const glm::vec3 away = glm::vec3(model * entry.restWorld * glm::vec4(entry.localCenter, 1.f)) - eye;
            draws.push_back({ this, i, model, glm::dot(away, away) });
        }
}

void GltfSceneRenderer::renderBlendDraws(VkCommandBuffer cmd, uint32_t frameIndex, std::vector<BlendDraw>& draws, int auxiliarySlot) {
    std::stable_sort(draws.begin(), draws.end(), [](const BlendDraw& a, const BlendDraw& b) { return a.distanceSq > b.distanceSq; });
    for (const BlendDraw& d : draws) {
        GltfSceneRenderer& r = *d.renderer;
        const VkDescriptorSet set = auxiliarySlot >= 0 ? r.auxiliaryViews_[auxiliarySlot]->set : *r.descriptors_.globalSet(frameIndex);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, r.mainPipelines_->layout(), 0, 1, &set, 0, nullptr);
        r.renderPrimitivesWithModel(cmd, frameIndex, d.model, false, nullptr, DrawFilter::All, nullptr, false, static_cast<int>(d.primitive));
    }
}

// ============================================================
//  IVkSubRenderer::onCleanup
// ============================================================

void GltfSceneRenderer::onCleanup(VkDevice device) {
    if (!ctx_) return;
    ready_ = false;

    mainPipelines_.reset();
    instancedPipelines_.reset();
    instancedShadowPipeline_.reset();
    for (auto& pipeline : subsurfacePipelines_) pipeline.reset();
    sampledLightPipelines_.destroy(device);
    sampledLightLayout_.destroy(device);
    sampledLightReady_=false;
    shadowPipeline_.destroy(device);
    skinnedShadowPipeline_.reset();
    pickPipeline_.reset();
    pickPipelineDoubleSided_.reset();
    if (skybox_) { skybox_->destroy(device); skybox_.reset(); }

    for (auto& entry : primitives_) entry->mesh.destroy(device);
    primitives_.clear();

    for (auto& mat : materials_) mat->destroy(device);
    materials_.clear();

    materialPipelineOverrides_.clear();
    destroyCustomMaterials(device);
    materialPipelineVariants_.destroyAll(device);
    materialPipelineCache_.destroy(device); // persists to disk first if materialPipelineCacheDir_ is set

    // Descriptor pools (material = document-dependent, global = not) and set layouts
    descriptors_.destroy(device);

    // Real IBL (if any was computed)
    if (iblResult_.isValid()) iblPrecomputer_.destroy(device, iblResult_);

    // Fallback resources (shared ones belong to the host)
    fallbacks_ = nullptr;
    ownResources_.destroy(device);

    for (int f = 0; f < MAX_FRAMES; ++f) {
        globalUbos_[f].destroy(device);
        boneUbos_[f].destroy(device);
        scalarBuffers_[f].destroy(device);
        lightUbos_[f].destroy(device);
    }

    auxiliaryPool_.destroy(device);
    for(auto& entry:auxiliaryViews_)if(entry)entry->uniform.destroy(device);
    auxiliaryViews_.clear();
    ctx_ = nullptr;
}

namespace Phantom::Gltf {
bool GltfSceneRenderer::prepareAuxiliaryView(uint32_t slot,const glm::mat4& view,const glm::mat4& projection,
                                           const glm::vec3& eye,const glm::vec4& clipPlane) {
    if(!ready_ || !ctx_ || slot>=MaxAuxiliaryViews)return false;
    auto device=ctx_->getDevice();
    if(!auxiliaryPool_.isValid() && !auxiliaryPool_.create(device,
        {{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,4 * MaxAuxiliaryViews},
         {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,7 * MaxAuxiliaryViews},
         {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,MaxAuxiliaryViews}},MaxAuxiliaryViews))return false;
    if(auxiliaryViews_.size()<=slot)auxiliaryViews_.resize(slot+1);
    auto& entry=auxiliaryViews_[slot];
    if(!entry) {
        entry=std::make_unique<AuxiliaryView>();
        if(!entry->uniform.createMapped(*ctx_,sizeof(GlobalUBO),VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT)){entry.reset();return false;}
        auto sets=auxiliaryPool_.allocateSets(device,{descriptors_.globalLayout()});
        if(sets.empty()){entry->uniform.destroy(device);entry.reset();return false;}
        entry->set=sets[0];
        VkDescriptorBufferInfo buffer{entry->uniform.get(),0,sizeof(GlobalUBO)};
        VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};write.dstSet=entry->set;write.dstBinding=0;
        write.descriptorCount=1;write.descriptorType=VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;write.pBufferInfo=&buffer;
        vkUpdateDescriptorSets(device,1,&write,0,nullptr);
    }
    GlobalUBO camera{};std::memcpy(&camera,globalUbos_[0].getMapped(),sizeof(camera));
    camera.view=view;camera.proj=projection;camera.camPos=glm::vec4(eye,1);camera.clipPlane=clipPlane;
    entry->uniform.write(&camera,sizeof(camera));entry->eye=eye;
    return true;
}
void GltfSceneRenderer::refreshAuxiliaryViews() {
    if(!ctx_)return;
    for(auto& entry:auxiliaryViews_)if(entry) {
        VkCopyDescriptorSet copies[11]{};
        for(uint32_t binding=1;binding<=11;++binding) {
            auto& copy=copies[binding-1];copy.sType=VK_STRUCTURE_TYPE_COPY_DESCRIPTOR_SET;
            copy.srcSet=*descriptors_.globalSet(0);copy.srcBinding=binding;
            copy.dstSet=entry->set;copy.dstBinding=binding;copy.descriptorCount=1;
        }
        vkUpdateDescriptorSets(ctx_->getDevice(),0,nullptr,11,copies);
    }
}
void GltfSceneRenderer::renderAuxiliaryInstances(VkCommandBuffer cmd,uint32_t slot,const std::vector<glm::mat4>& matrices,bool deferBlend) {
    if(!ready_ || !visible_ || slot>=auxiliaryViews_.size() || !auxiliaryViews_[slot])return;
    auto set=auxiliaryViews_[slot]->set;
    vkCmdBindDescriptorSets(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,mainPipelines_->layout(),0,1,&set,0,nullptr);
    const auto previousEye=extEye_;const bool previousOverride=useExternalCamera_;
    extEye_=auxiliaryViews_[slot]->eye;useExternalCamera_=true;
    for(const auto& model:matrices)renderPrimitivesWithModel(cmd,0,model,false,nullptr,DrawFilter::SkipRefractive,nullptr,deferBlend);   // glass needs the glass pass, which has no mirror/water equivalent
    extEye_=previousEye;useExternalCamera_=previousOverride;
}
}
