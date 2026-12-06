#include "renderer.h"

#include <algorithm>
#include <cstring>

#include "log.h"
#include "shaders/gen/sky_frag.h"
#include "shaders/gen/sky_vert.h"
#include "shaders/gen/terrain_frag.h"
#include "shaders/gen/terrain_vert.h"
#include "shaders/gen/water_frag.h"
#include "shaders/gen/water_vert.h"

namespace rpg {

namespace {

struct ScenePC {
    float viewProj[16];
    float camPos[4];
    float sunDir[4];
    float fogColor[4];
    float params[4];
};
struct SkyPC {
    float invViewProj[16];
    float camPos[4];
    float sunDir[4];
    float fogColor[4];
    float zenithColor[4];
};
static_assert(sizeof(ScenePC) == 128 && sizeof(SkyPC) == 128, "push constants must fit 128 bytes");

void set4(float* d, const Vec3& v, float w = 0) { d[0] = v.x; d[1] = v.y; d[2] = v.z; d[3] = w; }

struct Plane { float a, b, c, d; };

// Left/right/top/bottom frustum planes from a column-major view-projection matrix.
void extractPlanes(const Mat4& m, Plane out[4]) {
    auto row = [&](int r, float* o) { for (int c = 0; c < 4; ++c) o[c] = m.at(c, r); };
    float r0[4], r1[4], r3[4];
    row(0, r0); row(1, r1); row(3, r3);
    for (int i = 0; i < 4; ++i) {
        const float* r = (i < 2) ? r0 : r1;
        float s = (i % 2 == 0) ? 1.0f : -1.0f;
        out[i] = {r3[0] + s * r[0], r3[1] + s * r[1], r3[2] + s * r[2], r3[3] + s * r[3]};
    }
}

bool boxVisible(const Plane planes[4], const Vec3& mn, const Vec3& mx) {
    for (int i = 0; i < 4; ++i) {
        const Plane& p = planes[i];
        Vec3 v{p.a >= 0 ? mx.x : mn.x, p.b >= 0 ? mx.y : mn.y, p.c >= 0 ? mx.z : mn.z};
        if (p.a * v.x + p.b * v.y + p.c * v.z + p.d < 0) return false;
    }
    return true;
}

}  // namespace

void Renderer::init(VkContext* ctx, VkFormat colorFormat, VkFormat depthFormat,
                    VkImageLayout finalColorLayout) {
    ctx_ = ctx;
    colorFormat_ = colorFormat;
    depthFormat_ = depthFormat;
    createRenderPass(finalColorLayout);
    createPipelines();
}

void Renderer::createRenderPass(VkImageLayout finalLayout) {
    VkAttachmentDescription att[2]{};
    att[0].format = colorFormat_;
    att[0].samples = VK_SAMPLE_COUNT_1_BIT;
    att[0].loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;  // the sky covers every pixel
    att[0].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    att[0].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    att[0].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    att[0].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    att[0].finalLayout = finalLayout;
    att[1].format = depthFormat_;
    att[1].samples = VK_SAMPLE_COUNT_1_BIT;
    att[1].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    att[1].storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    att[1].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    att[1].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    att[1].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    att[1].finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;

    VkAttachmentReference colorRef{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkAttachmentReference depthRef{1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
    VkSubpassDescription sub{};
    sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    sub.colorAttachmentCount = 1;
    sub.pColorAttachments = &colorRef;
    sub.pDepthStencilAttachment = &depthRef;

    VkSubpassDependency dep{};
    dep.srcSubpass = VK_SUBPASS_EXTERNAL;
    dep.dstSubpass = 0;
    dep.srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
                       VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
                       VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
    dep.dstStageMask = dep.srcStageMask;
    dep.srcAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    dep.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |
                        VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT |
                        VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;

    VkRenderPassCreateInfo rpci{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    rpci.attachmentCount = 2;
    rpci.pAttachments = att;
    rpci.subpassCount = 1;
    rpci.pSubpasses = &sub;
    rpci.dependencyCount = 1;
    rpci.pDependencies = &dep;
    VK_CHECK(vkCreateRenderPass(ctx_->device, &rpci, nullptr, &renderPass_));
}

VkPipeline Renderer::makePipeline(const uint32_t* vs, size_t vsSize, const uint32_t* fs,
                                  size_t fsSize, VkPipelineLayout layout,
                                  const std::vector<VkVertexInputBindingDescription>& bindings,
                                  const std::vector<VkVertexInputAttributeDescription>& attrs,
                                  bool depthTest, bool depthWrite, bool blend) {
    VkDevice dev = ctx_->device;
    VkShaderModule mods[2];
    const uint32_t* code[2] = {vs, fs};
    size_t sizes[2] = {vsSize, fsSize};
    for (int i = 0; i < 2; ++i) {
        VkShaderModuleCreateInfo smci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        smci.codeSize = sizes[i];
        smci.pCode = code[i];
        VK_CHECK(vkCreateShaderModule(dev, &smci, nullptr, &mods[i]));
    }
    VkPipelineShaderStageCreateInfo stages[2]{};
    for (int i = 0; i < 2; ++i) {
        stages[i].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        stages[i].stage = i == 0 ? VK_SHADER_STAGE_VERTEX_BIT : VK_SHADER_STAGE_FRAGMENT_BIT;
        stages[i].module = mods[i];
        stages[i].pName = "main";
    }

    VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    vi.vertexBindingDescriptionCount = (uint32_t)bindings.size();
    vi.pVertexBindingDescriptions = bindings.data();
    vi.vertexAttributeDescriptionCount = (uint32_t)attrs.size();
    vi.pVertexAttributeDescriptions = attrs.data();

    VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;

    VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    vp.viewportCount = 1;
    vp.scissorCount = 1;

    VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    rs.polygonMode = VK_POLYGON_MODE_FILL;
    rs.cullMode = VK_CULL_MODE_NONE;
    rs.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    rs.lineWidth = 1.0f;

    VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

    VkPipelineDepthStencilStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    ds.depthTestEnable = depthTest;
    ds.depthWriteEnable = depthWrite;
    ds.depthCompareOp = VK_COMPARE_OP_GREATER_OR_EQUAL;  // reverse-Z

    VkPipelineColorBlendAttachmentState cba{};
    cba.colorWriteMask = 0xF;
    if (blend) {
        cba.blendEnable = VK_TRUE;
        cba.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
        cba.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        cba.colorBlendOp = VK_BLEND_OP_ADD;
        cba.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
        cba.dstAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
        cba.alphaBlendOp = VK_BLEND_OP_ADD;
    }
    VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    cb.attachmentCount = 1;
    cb.pAttachments = &cba;

    VkDynamicState dyn[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dy{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    dy.dynamicStateCount = 2;
    dy.pDynamicStates = dyn;

    VkGraphicsPipelineCreateInfo gp{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    gp.stageCount = 2;
    gp.pStages = stages;
    gp.pVertexInputState = &vi;
    gp.pInputAssemblyState = &ia;
    gp.pViewportState = &vp;
    gp.pRasterizationState = &rs;
    gp.pMultisampleState = &ms;
    gp.pDepthStencilState = &ds;
    gp.pColorBlendState = &cb;
    gp.pDynamicState = &dy;
    gp.layout = layout;
    gp.renderPass = renderPass_;
    VkPipeline pipe;
    VK_CHECK(vkCreateGraphicsPipelines(dev, VK_NULL_HANDLE, 1, &gp, nullptr, &pipe));
    vkDestroyShaderModule(dev, mods[0], nullptr);
    vkDestroyShaderModule(dev, mods[1], nullptr);
    return pipe;
}

void Renderer::createPipelines() {
    VkPushConstantRange range{VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, 128};
    VkPipelineLayoutCreateInfo plci{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    plci.pushConstantRangeCount = 1;
    plci.pPushConstantRanges = &range;
    VK_CHECK(vkCreatePipelineLayout(ctx_->device, &plci, nullptr, &sceneLayout_));
    VK_CHECK(vkCreatePipelineLayout(ctx_->device, &plci, nullptr, &skyLayout_));

    skyPipeline_ = makePipeline(spv_sky_vert, sizeof(spv_sky_vert), spv_sky_frag,
                                sizeof(spv_sky_frag), skyLayout_, {}, {}, false, false, false);

    std::vector<VkVertexInputBindingDescription> tb = {
        {0, sizeof(TerrainVertex), VK_VERTEX_INPUT_RATE_VERTEX}};
    std::vector<VkVertexInputAttributeDescription> ta = {
        {0, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(TerrainVertex, pos)},
        {1, 0, VK_FORMAT_R8G8B8A8_SNORM, offsetof(TerrainVertex, normal)}};
    terrainPipeline_ = makePipeline(spv_terrain_vert, sizeof(spv_terrain_vert), spv_terrain_frag,
                                    sizeof(spv_terrain_frag), sceneLayout_, tb, ta, true, true, false);

    std::vector<VkVertexInputBindingDescription> wb = {
        {0, sizeof(WaterVertex), VK_VERTEX_INPUT_RATE_VERTEX}};
    std::vector<VkVertexInputAttributeDescription> wa = {
        {0, 0, VK_FORMAT_R32G32B32_SFLOAT, 0}};
    waterPipeline_ = makePipeline(spv_water_vert, sizeof(spv_water_vert), spv_water_frag,
                                  sizeof(spv_water_frag), sceneLayout_, wb, wa, true, false, true);
}

void Renderer::uploadTerrain(const Terrain& t) {
    // One shared index buffer with four detail levels (every 1st, 2nd, 4th, 8th vertex).
    std::vector<uint16_t> idx;
    lods_.clear();
    for (int step = 1; step <= 8; step *= 2) {
        Lod lod{(uint32_t)idx.size(), 0};
        auto g = [](int x, int z) { return (uint16_t)(z * kChunkVerts + x); };
        for (int z = 0; z < kChunkQuads; z += step)
            for (int x = 0; x < kChunkQuads; x += step) {
                uint16_t a = g(x, z), b = g(x + step, z), c = g(x, z + step), d = g(x + step, z + step);
                uint16_t tri[6] = {a, b, d, a, d, c};
                idx.insert(idx.end(), tri, tri + 6);
            }
        for (int e = 0; e < 4; ++e)
            for (int i = 0; i < kChunkQuads; i += step) {
                uint16_t a, b;
                if (e == 0) { a = g(i, 0); b = g(i + step, 0); }
                else if (e == 1) { a = g(i, kChunkQuads); b = g(i + step, kChunkQuads); }
                else if (e == 2) { a = g(0, i); b = g(0, i + step); }
                else { a = g(kChunkQuads, i); b = g(kChunkQuads, i + step); }
                uint16_t sa = (uint16_t)(kChunkGridVerts + e * kChunkVerts + i);
                uint16_t sb = (uint16_t)(sa + step);
                uint16_t tri[6] = {a, b, sb, a, sb, sa};
                idx.insert(idx.end(), tri, tri + 6);
            }
        lod.indexCount = (uint32_t)idx.size() - lod.firstIndex;
        lods_.push_back(lod);
    }
    terrainIB_ = ctx_->createDeviceBuffer(idx.data(), idx.size() * sizeof(uint16_t),
                                          VK_BUFFER_USAGE_INDEX_BUFFER_BIT);
    terrainVB_ = ctx_->createDeviceBuffer(t.vertices.data(),
                                          t.vertices.size() * sizeof(TerrainVertex),
                                          VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
    chunks_ = t.chunks;
    if (!t.waterIndices.empty()) {
        waterVB_ = ctx_->createDeviceBuffer(t.waterVertices.data(),
                                            t.waterVertices.size() * sizeof(WaterVertex),
                                            VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
        waterIB_ = ctx_->createDeviceBuffer(t.waterIndices.data(),
                                            t.waterIndices.size() * sizeof(uint32_t),
                                            VK_BUFFER_USAGE_INDEX_BUFFER_BIT);
        waterIndexCount_ = (uint32_t)t.waterIndices.size();
    }
}

void Renderer::record(VkCommandBuffer cmd, VkFramebuffer fb, VkExtent2D extent, const FrameInfo& f) {
    VkClearValue clears[2];
    clears[0].color = {{f.fogColor.x, f.fogColor.y, f.fogColor.z, 1}};
    clears[1].depthStencil = {0.0f, 0};  // reverse-Z: 0 is infinitely far
    VkRenderPassBeginInfo rbi{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    rbi.renderPass = renderPass_;
    rbi.framebuffer = fb;
    rbi.renderArea.extent = extent;
    rbi.clearValueCount = 2;
    rbi.pClearValues = clears;
    vkCmdBeginRenderPass(cmd, &rbi, VK_SUBPASS_CONTENTS_INLINE);

    VkViewport vp{0, 0, (float)extent.width, (float)extent.height, 0, 1};
    VkRect2D sc{{0, 0}, extent};
    vkCmdSetViewport(cmd, 0, 1, &vp);
    vkCmdSetScissor(cmd, 0, 1, &sc);

    // Sky
    SkyPC sky{};
    std::memcpy(sky.invViewProj, inverse(f.viewProj).m, 64);
    set4(sky.camPos, f.camPos);
    set4(sky.sunDir, f.sunDir);
    set4(sky.fogColor, f.fogColor);
    set4(sky.zenithColor, f.zenithColor);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, skyPipeline_);
    vkCmdPushConstants(cmd, skyLayout_, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                       0, sizeof(sky), &sky);
    vkCmdDraw(cmd, 3, 1, 0, 0);

    ScenePC pc{};
    std::memcpy(pc.viewProj, f.viewProj.m, 64);
    set4(pc.camPos, f.camPos);
    set4(pc.sunDir, f.sunDir);
    set4(pc.fogColor, f.fogColor);
    pc.params[0] = f.time;
    pc.params[1] = f.fogStart;
    pc.params[2] = f.fogEnd;

    stats_ = {};
    if (terrainVB_.buffer) {
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, terrainPipeline_);
        vkCmdPushConstants(cmd, sceneLayout_,
                           VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(pc), &pc);
        VkDeviceSize off = 0;
        vkCmdBindVertexBuffers(cmd, 0, 1, &terrainVB_.buffer, &off);
        vkCmdBindIndexBuffer(cmd, terrainIB_.buffer, 0, VK_INDEX_TYPE_UINT16);
        Plane planes[4];
        extractPlanes(f.viewProj, planes);
        float maxDist = f.fogEnd + 200.0f;
        for (const TerrainChunk& c : chunks_) {
            // Distance from the camera to the chunk's box, ignoring height.
            float dx = std::max({c.boundsMin.x - f.camPos.x, 0.0f, f.camPos.x - c.boundsMax.x});
            float dz = std::max({c.boundsMin.z - f.camPos.z, 0.0f, f.camPos.z - c.boundsMax.z});
            float d = std::sqrt(dx * dx + dz * dz);
            if (d > maxDist || !boxVisible(planes, c.boundsMin, c.boundsMax)) continue;
            int lod = d < 900 ? 0 : d < 2000 ? 1 : d < 4500 ? 2 : 3;
            vkCmdDrawIndexed(cmd, lods_[lod].indexCount, 1, lods_[lod].firstIndex,
                             (int32_t)c.firstVertex, 0);
            stats_.chunksDrawn++;
            stats_.triangles += (int)lods_[lod].indexCount / 3;
        }
    }
    if (waterIndexCount_) {
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, waterPipeline_);
        vkCmdPushConstants(cmd, sceneLayout_,
                           VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(pc), &pc);
        VkDeviceSize off = 0;
        vkCmdBindVertexBuffers(cmd, 0, 1, &waterVB_.buffer, &off);
        vkCmdBindIndexBuffer(cmd, waterIB_.buffer, 0, VK_INDEX_TYPE_UINT32);
        vkCmdDrawIndexed(cmd, waterIndexCount_, 1, 0, 0, 0);
    }
    vkCmdEndRenderPass(cmd);
}

void Renderer::destroy() {
    if (!ctx_) return;
    VkDevice dev = ctx_->device;
    vkDeviceWaitIdle(dev);
    ctx_->destroyBuffer(terrainVB_);
    ctx_->destroyBuffer(terrainIB_);
    ctx_->destroyBuffer(waterVB_);
    ctx_->destroyBuffer(waterIB_);
    vkDestroyPipeline(dev, skyPipeline_, nullptr);
    vkDestroyPipeline(dev, terrainPipeline_, nullptr);
    vkDestroyPipeline(dev, waterPipeline_, nullptr);
    vkDestroyPipelineLayout(dev, sceneLayout_, nullptr);
    vkDestroyPipelineLayout(dev, skyLayout_, nullptr);
    vkDestroyRenderPass(dev, renderPass_, nullptr);
    ctx_ = nullptr;
}

}  // namespace rpg
