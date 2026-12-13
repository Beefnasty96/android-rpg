#include "renderer.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "biome.h"
#include "log.h"
#include "shaders/gen/far_frag.h"
#include "shaders/gen/far_vert.h"
#include "shaders/gen/props_frag.h"
#include "shaders/gen/props_vert.h"
#include "shaders/gen/ui_frag.h"
#include "shaders/gen/ui_vert.h"
#include "shaders/gen/sky_frag.h"
#include "shaders/gen/sky_vert.h"
#include "shaders/gen/terrain_frag.h"
#include "shaders/gen/terrain_vert.h"
#include "shaders/gen/water_frag.h"
#include "shaders/gen/water_vert.h"
#include "textures.h"

namespace rpg {

namespace {

// Must match engine/shaders/scene_pc.glsl.
struct ScenePC {
    float viewProj[16];     // camera at the origin
    float offsetTime[4];    // xyz: draw origin minus camera, w: time
    float sunFogStart[4];   // xyz: towards the sun, w: fog start
    float fogColorEnd[4];   // rgb: fog colour, w: fog end
    float texOrigin[4];     // xy: draw origin x/z modulo the texture period, z: camera height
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

ScenePC scenePC(const FrameInfo& f) {
    ScenePC pc{};
    std::memcpy(pc.viewProj, f.viewProj.m, 64);
    set4(pc.sunFogStart, f.sunDir, f.fogStart);
    set4(pc.fogColorEnd, f.fogColor, f.fogEnd);
    pc.offsetTime[3] = f.time;
    pc.texOrigin[2] = (float)f.camWorld.y;
    return pc;
}

// Points this draw at a world-space origin: geometry is stored relative to it.
void setDrawOrigin(ScenePC& pc, const FrameInfo& f, const DVec3& origin) {
    pc.offsetTime[0] = (float)(origin.x - f.camWorld.x);
    pc.offsetTime[1] = (float)(origin.y - f.camWorld.y);
    pc.offsetTime[2] = (float)(origin.z - f.camWorld.z);
    pc.texOrigin[0] = (float)std::fmod(origin.x, kTexturePeriod);
    pc.texOrigin[1] = (float)std::fmod(origin.z, kTexturePeriod);
}

Vec3 add(const Vec3& a, const Vec3& b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }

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

struct FarVertex {
    float pos[3];
    int8_t normal[4];   // xyz normal, w: 127 = water
    uint8_t color[4];   // sRGB albedo
};

constexpr uint32_t kPropSlots = 128;      // prop cells resident on the GPU at once
constexpr int kNewCellsPerFrame = 2;      // spreads generation work over frames
constexpr uint64_t kSlotReuseDelay = 4;   // frames before a freed slot may be overwritten
constexpr uint64_t kBufferRetireDelay = 4;  // frames before a dropped tile's buffers are freed
constexpr int kTileUploadsPerFrame = 1;    // new terrain tiles sent to the GPU per frame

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
    createTextures();
    createPipelines();
    createPropMeshes();
}

void Renderer::createTextures() {
    TextureArrayData data = generateWorldTextures();
    textures_ = ctx_->createTextureArray(data);

    VkSamplerCreateInfo sci{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    sci.magFilter = VK_FILTER_LINEAR;
    sci.minFilter = VK_FILTER_LINEAR;
    sci.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
    sci.addressModeU = sci.addressModeV = sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_REPEAT;
    sci.maxLod = (float)data.mipLevels;
    if (ctx_->anisotropy) {
        sci.anisotropyEnable = VK_TRUE;
        sci.maxAnisotropy = std::min(8.0f, ctx_->properties.limits.maxSamplerAnisotropy);
    }
    VK_CHECK(vkCreateSampler(ctx_->device, &sci, nullptr, &sampler_));

    VkDescriptorSetLayoutBinding b{0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1,
                                   VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
    VkDescriptorSetLayoutCreateInfo dl{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    dl.bindingCount = 1;
    dl.pBindings = &b;
    VK_CHECK(vkCreateDescriptorSetLayout(ctx_->device, &dl, nullptr, &setLayout_));

    VkDescriptorPoolSize ps{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1};
    VkDescriptorPoolCreateInfo dp{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    dp.maxSets = 1;
    dp.poolSizeCount = 1;
    dp.pPoolSizes = &ps;
    VK_CHECK(vkCreateDescriptorPool(ctx_->device, &dp, nullptr, &descPool_));

    VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    ai.descriptorPool = descPool_;
    ai.descriptorSetCount = 1;
    ai.pSetLayouts = &setLayout_;
    VK_CHECK(vkAllocateDescriptorSets(ctx_->device, &ai, &texSet_));

    VkDescriptorImageInfo ii{sampler_, textures_.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    w.dstSet = texSet_;
    w.dstBinding = 0;
    w.descriptorCount = 1;
    w.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    w.pImageInfo = &ii;
    vkUpdateDescriptorSets(ctx_->device, 1, &w, 0, nullptr);
}

void Renderer::createPropMeshes() {
    static PropMesh meshes[kPropModelCount][kPropLods];  // big: keep it off the stack
    buildPropMeshes(meshes);
    std::vector<PropVertex> verts;
    std::vector<uint16_t> idx;
    for (int t = 0; t < (int)kPropModelCount; ++t)
        for (int l = 0; l < kPropLods; ++l) {
            const PropMesh& m = meshes[t][l];
            propMeshes_[t][l] = {(uint32_t)idx.size(), (uint32_t)m.indices.size(), (int32_t)verts.size()};
            verts.insert(verts.end(), m.vertices.begin(), m.vertices.end());
            idx.insert(idx.end(), m.indices.begin(), m.indices.end());
        }
    propVB_ = ctx_->createDeviceBuffer(verts.data(), verts.size() * sizeof(PropVertex),
                                       VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
    propIB_ = ctx_->createDeviceBuffer(idx.data(), idx.size() * sizeof(uint16_t),
                                       VK_BUFFER_USAGE_INDEX_BUFFER_BIT);
    uint32_t tris[kPropLods] = {};
    for (int t = 0; t < (int)kPropModelCount; ++t)
        for (int l = 0; l < kPropLods; ++l) tris[l] += propMeshes_[t][l].indexCount / 3;
    LOGI("Prop meshes: %u types x %u models, average %u/%u/%u triangles per detail level, %zu vertices",
         (uint32_t)kPropTypeCount, kPropVariants, tris[0] / kPropModelCount, tris[1] / kPropModelCount,
         tris[2] / kPropModelCount, verts.size());
    for (auto& row : meshes)
        for (PropMesh& m : row) m = {};  // free the CPU copies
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
    VK_CHECK(vkCreatePipelineLayout(ctx_->device, &plci, nullptr, &skyLayout_));
    plci.setLayoutCount = 1;
    plci.pSetLayouts = &setLayout_;
    VK_CHECK(vkCreatePipelineLayout(ctx_->device, &plci, nullptr, &sceneLayout_));

    skyPipeline_ = makePipeline(spv_sky_vert, sizeof(spv_sky_vert), spv_sky_frag,
                                sizeof(spv_sky_frag), skyLayout_, {}, {}, false, false, false);

    std::vector<VkVertexInputBindingDescription> tb = {
        {0, sizeof(TerrainVertex), VK_VERTEX_INPUT_RATE_VERTEX}};
    std::vector<VkVertexInputAttributeDescription> ta = {
        {0, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(TerrainVertex, pos)},
        {1, 0, VK_FORMAT_R8G8B8A8_SNORM, offsetof(TerrainVertex, normal)},
        {2, 0, VK_FORMAT_R8G8B8A8_UNORM, offsetof(TerrainVertex, material)},
        {3, 0, VK_FORMAT_R8G8B8A8_UNORM, offsetof(TerrainVertex, material2)},
        {4, 0, VK_FORMAT_R8G8B8A8_UNORM, offsetof(TerrainVertex, material3)}};
    terrainPipeline_ = makePipeline(spv_terrain_vert, sizeof(spv_terrain_vert), spv_terrain_frag,
                                    sizeof(spv_terrain_frag), sceneLayout_, tb, ta, true, true, false);

    std::vector<VkVertexInputBindingDescription> wb = {
        {0, sizeof(WaterVertex), VK_VERTEX_INPUT_RATE_VERTEX}};
    std::vector<VkVertexInputAttributeDescription> wa = {
        {0, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(WaterVertex, pos)},
        {1, 0, VK_FORMAT_R32_SFLOAT, offsetof(WaterVertex, depth)}};
    waterPipeline_ = makePipeline(spv_water_vert, sizeof(spv_water_vert), spv_water_frag,
                                  sizeof(spv_water_frag), sceneLayout_, wb, wa, true, false, true);

    std::vector<VkVertexInputBindingDescription> fb = {{0, sizeof(FarVertex), VK_VERTEX_INPUT_RATE_VERTEX}};
    std::vector<VkVertexInputAttributeDescription> fa = {
        {0, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(FarVertex, pos)},
        {1, 0, VK_FORMAT_R8G8B8A8_SNORM, offsetof(FarVertex, normal)},
        {2, 0, VK_FORMAT_R8G8B8A8_UNORM, offsetof(FarVertex, color)}};
    farPipeline_ = makePipeline(spv_far_vert, sizeof(spv_far_vert), spv_far_frag, sizeof(spv_far_frag),
                                sceneLayout_, fb, fa, true, true, false);

    std::vector<VkVertexInputBindingDescription> pb = {
        {0, sizeof(PropVertex), VK_VERTEX_INPUT_RATE_VERTEX},
        {1, sizeof(PropInstance), VK_VERTEX_INPUT_RATE_INSTANCE}};
    std::vector<VkVertexInputAttributeDescription> pa = {
        {0, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(PropVertex, pos)},
        {1, 0, VK_FORMAT_R8G8B8A8_SNORM, offsetof(PropVertex, normal)},
        {2, 0, VK_FORMAT_R8G8B8A8_UNORM, offsetof(PropVertex, color)},
        {3, 1, VK_FORMAT_R32G32B32_SFLOAT, offsetof(PropInstance, pos)},
        {4, 1, VK_FORMAT_R32G32_SFLOAT, offsetof(PropInstance, rotation)},
        {5, 1, VK_FORMAT_R8G8B8A8_UNORM, offsetof(PropInstance, tint)},
        {6, 1, VK_FORMAT_R8G8B8A8_UNORM, offsetof(PropInstance, extra)}};
    propPipeline_ = makePipeline(spv_props_vert, sizeof(spv_props_vert), spv_props_frag,
                                 sizeof(spv_props_frag), sceneLayout_, pb, pa, true, true, false);

    std::vector<VkVertexInputBindingDescription> ub = {{0, sizeof(UiVertex), VK_VERTEX_INPUT_RATE_VERTEX}};
    std::vector<VkVertexInputAttributeDescription> ua = {
        {0, 0, VK_FORMAT_R32G32_SFLOAT, offsetof(UiVertex, pos)},
        {1, 0, VK_FORMAT_R32G32_SFLOAT, offsetof(UiVertex, uv)},
        {2, 0, VK_FORMAT_R32_SFLOAT, offsetof(UiVertex, layer)},
        {3, 0, VK_FORMAT_R8G8B8A8_UNORM, offsetof(UiVertex, color)}};
    uiPipeline_ = makePipeline(spv_ui_vert, sizeof(spv_ui_vert), spv_ui_frag, sizeof(spv_ui_frag), sceneLayout_, ub,
                               ua, false, false, true);
    for (int i = 0; i < kUiBuffers; ++i) {
        uiBuf_[i] = ctx_->createBuffer((VkDeviceSize)kUiMaxVertices * sizeof(UiVertex), VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,
                                       VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        VK_CHECK(vkMapMemory(ctx_->device, uiBuf_[i].memory, 0, VK_WHOLE_SIZE, 0, &uiMapped_[i]));
    }
}

void Renderer::uploadTerrain(const Terrain& t, Vegetation* vegetation) {
    // Instance slots for prop cells (released and rebuilt if the world is re-uploaded).
    ctx_->destroyBuffer(instanceBuf_);
    instanceMapped_ = nullptr;
    resident_.clear();
    freeSlots_.clear();
    vegetation_ = vegetation;
    if (vegetation_) {
        slotCapacity_ = vegetation_->maxPerCell();
        instanceBuf_ = ctx_->createBuffer((VkDeviceSize)kPropSlots * slotCapacity_ * sizeof(PropInstance),
                                          VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,
                                          VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                              VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        void* mapped = nullptr;
        VK_CHECK(vkMapMemory(ctx_->device, instanceBuf_.memory, 0, VK_WHOLE_SIZE, 0, &mapped));
        instanceMapped_ = (uint8_t*)mapped;
        for (uint32_t i = 0; i < kPropSlots; ++i) freeSlots_.push_back({kPropSlots - 1 - i, 0});
    }
    ctx_->destroyBuffer(terrainIB_);
    ctx_->destroyBuffer(farVB_);
    ctx_->destroyBuffer(farIB_);
    farBlocks_.clear();
    for (GpuTile& g : gpuTiles_) {
        ctx_->destroyBuffer(g.vb);
        ctx_->destroyBuffer(g.wvb);
        ctx_->destroyBuffer(g.wib);
    }
    gpuTiles_.clear();
    for (Retired& r : retired_) ctx_->destroyBuffer(r.buffer);
    retired_.clear();
    terrain_ = nullptr;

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
    terrain_ = &t;
    syncTiles(true);
    buildFarTerrain(t.overview());
}

// The far terrain mesh: every 2nd overview sample (~1 km), coloured by region, plus a wide
// ring of open sea around the map so the horizon is water, not the edge of the world.
void Renderer::buildFarTerrain(const WorldOverview& o) {
    ctx_->destroyBuffer(farVB_);
    ctx_->destroyBuffer(farIB_);
    farBlocks_.clear();
    if (o.width < 3 || o.height < 3) return;
    const int stride = 2;
    const int W = (o.width - 1) / stride + 1, H = (o.height - 1) / stride + 1;
    const float sp = o.spacing * stride;
    auto at = [&](const std::vector<float>& v, int x, int z) {
        x = std::clamp(x, 0, W - 1);
        z = std::clamp(z, 0, H - 1);
        return v[(size_t)(z * stride) * o.width + x * stride];
    };
    auto surf = [&](int x, int z) { return std::max(at(o.height_, x, z), at(o.water, x, z)); };
    // sRGB albedo per region, roughly matching the near ground textures from afar.
    static const uint8_t kRegionColor[kRegionCount][3] = {
        {60, 80, 90},     // ocean floor (unused: shown as water)
        {222, 228, 234},  // arctic
        {68, 94, 44},     // forest
        {136, 140, 68},   // plains
        {70, 80, 50},     // swamp
        {110, 70, 120},   // mushroom forest
        {206, 176, 120},  // desert
        {46, 104, 46},    // jungle
        {112, 104, 94},   // mountains
    };
    std::vector<FarVertex> verts;
    verts.reserve((size_t)W * H + 8);
    for (int z = 0; z < H; ++z)
        for (int x = 0; x < W; ++x) {
            float h = at(o.height_, x, z), w = at(o.water, x, z);
            bool wet = w > h + 0.3f;
            FarVertex v{};
            v.pos[0] = x * sp;
            v.pos[1] = wet ? w : h;
            v.pos[2] = z * sp;
            Vec3 n = wet ? Vec3{0, 1, 0}
                         : normalize(Vec3{surf(x - 1, z) - surf(x + 1, z), 2 * sp, surf(x, z - 1) - surf(x, z + 1)});
            v.normal[0] = (int8_t)(n.x * 127);
            v.normal[1] = (int8_t)(n.y * 127);
            v.normal[2] = (int8_t)(n.z * 127);
            v.normal[3] = wet ? 127 : 0;
            float c[3];
            if (wet) {
                bool sea = w < 1.0f;
                c[0] = sea ? 18 : 22; c[1] = sea ? 52 : 60; c[2] = sea ? 70 : 74;
            } else {
                int r = o.region[(size_t)(z * stride) * o.width + x * stride];
                for (int k = 0; k < 3; ++k) c[k] = kRegionColor[r][k];
                // Bare rock on steep slopes, snow up high.
                float rock = std::clamp((0.93f - n.y) / 0.12f, 0.0f, 1.0f);
                if (r == kRegionArctic) rock *= 0.4f;
                float snow = std::clamp((h - 2250.0f) / 300.0f, 0.0f, 1.0f) * (1.0f - 0.6f * rock);
                for (int k = 0; k < 3; ++k) {
                    c[k] += (kRegionColor[kRegionMountains][k] - c[k]) * rock;
                    c[k] += (kRegionColor[kRegionArctic][k] - c[k]) * snow;
                }
            }
            for (int k = 0; k < 3; ++k) v.color[k] = (uint8_t)std::clamp(c[k], 0.0f, 255.0f);
            v.color[3] = 255;
            verts.push_back(v);
        }
    std::vector<uint32_t> idx;
    const int kBlock = 55;
    for (int bz = 0; bz < H - 1; bz += kBlock)
        for (int bx = 0; bx < W - 1; bx += kBlock) {
            FarBlock b{(uint32_t)idx.size(), 0, Vec3{1e30f, 1e30f, 1e30f}, Vec3{-1e30f, -1e30f, -1e30f}};
            for (int z = bz; z < std::min(bz + kBlock, H - 1); ++z)
                for (int x = bx; x < std::min(bx + kBlock, W - 1); ++x) {
                    uint32_t a = z * W + x, bb = a + 1, c = a + W, d = c + 1;
                    uint32_t tri[6] = {a, bb, d, a, d, c};
                    idx.insert(idx.end(), tri, tri + 6);
                    for (uint32_t i : {a, d}) {
                        const float* p = verts[i].pos;
                        b.boundsMin = Vec3{std::min(b.boundsMin.x, p[0]), std::min(b.boundsMin.y, p[1]), std::min(b.boundsMin.z, p[2])};
                        b.boundsMax = Vec3{std::max(b.boundsMax.x, p[0]), std::max(b.boundsMax.y, p[1]), std::max(b.boundsMax.z, p[2])};
                    }
                }
            for (uint32_t i : {(uint32_t)(bz * W + bx), (uint32_t)(std::min(bz + kBlock, H - 1) * W + std::min(bx + kBlock, W - 1))}) {
                const float* p = verts[i].pos;
                b.boundsMin = Vec3{std::min(b.boundsMin.x, p[0]), b.boundsMin.y, std::min(b.boundsMin.z, p[2])};
                b.boundsMax = Vec3{std::max(b.boundsMax.x, p[0]), b.boundsMax.y, std::max(b.boundsMax.z, p[2])};
            }
            b.indexCount = (uint32_t)idx.size() - b.firstIndex;
            farBlocks_.push_back(b);
        }
    // Sea ring: an outer square 600 km beyond the map, joined to the map's edge.
    const float x1 = (W - 1) * sp, z1 = (H - 1) * sp, m = 600000.0f;
    const float ring[8][2] = {{0, 0}, {x1, 0}, {x1, z1}, {0, z1}, {-m, -m}, {x1 + m, -m}, {x1 + m, z1 + m}, {-m, z1 + m}};
    uint32_t base = (uint32_t)verts.size();
    for (auto& r : ring) {
        FarVertex v{};
        v.pos[0] = r[0];
        v.pos[1] = 0.09f;
        v.pos[2] = r[1];
        v.normal[1] = 127;
        v.normal[3] = 127;
        v.color[0] = 18; v.color[1] = 52; v.color[2] = 70; v.color[3] = 255;
        verts.push_back(v);
    }
    FarBlock rb{(uint32_t)idx.size(), 0, Vec3{-m, 0, -m}, Vec3{x1 + m, 1, z1 + m}};
    for (int e = 0; e < 4; ++e) {
        uint32_t a = base + e, b = base + (e + 1) % 4, c = base + 4 + e, d = base + 4 + (e + 1) % 4;
        uint32_t tri[6] = {a, c, d, a, d, b};
        idx.insert(idx.end(), tri, tri + 6);
    }
    rb.indexCount = (uint32_t)idx.size() - rb.firstIndex;
    farBlocks_.push_back(rb);
    farVB_ = ctx_->createDeviceBuffer(verts.data(), verts.size() * sizeof(FarVertex), VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
    farIB_ = ctx_->createDeviceBuffer(idx.data(), idx.size() * sizeof(uint32_t), VK_BUFFER_USAGE_INDEX_BUFFER_BIT);
    LOGI("Far terrain: %dx%d vertices, %zu blocks", W, H, farBlocks_.size());
}

void Renderer::drawFarTerrain(VkCommandBuffer cmd, const FrameInfo& f) {
    if (farBlocks_.empty() || f.fogEnd < 6000.0f) return;  // hidden in the fog when walking
    ScenePC pc = scenePC(f);
    setDrawOrigin(pc, f, DVec3{0, 0, 0});
    // Hole where the detailed tiles are drawn: the full block of resident tiles around the
    // camera, or just the camera's own tile while the neighbours are still uploading.
    pc.texOrigin[0] = pc.texOrigin[1] = 1e9f;
    pc.texOrigin[2] = pc.texOrigin[3] = -1e9f;
    if (terrain_ && !gpuTiles_.empty()) {
        const double ts = terrain_->tileSize();
        int ctx = (int)std::floor(f.camWorld.x / ts), ctz = (int)std::floor(f.camWorld.z / ts);
        auto uploaded = [&](int tx, int tz) {
            if (tx < 0 || tz < 0 || tx >= terrain_->tilesX() || tz >= terrain_->tilesZ()) return true;
            for (const GpuTile& g : gpuTiles_)
                if (g.key == tz * terrain_->tilesX() + tx) return true;
            return false;
        };
        bool all = true;
        for (int dz = -1; dz <= 1; ++dz)
            for (int dx = -1; dx <= 1; ++dx) all &= uploaded(ctx + dx, ctz + dz);
        int r = all ? 1 : uploaded(ctx, ctz) ? 0 : -1;
        if (r >= 0) {
            // Slightly inside the tiles' edges so no sky shows through the seam.
            pc.texOrigin[0] = (float)((ctx - r) * ts - f.camWorld.x) + 15.0f;
            pc.texOrigin[1] = (float)((ctz - r) * ts - f.camWorld.z) + 15.0f;
            pc.texOrigin[2] = (float)((ctx + r + 1) * ts - f.camWorld.x) - 15.0f;
            pc.texOrigin[3] = (float)((ctz + r + 1) * ts - f.camWorld.z) - 15.0f;
        }
    }
    Plane planes[4];
    extractPlanes(f.viewProj, planes);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, farPipeline_);
    vkCmdPushConstants(cmd, sceneLayout_, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                       sizeof(pc), &pc);
    VkDeviceSize zero = 0;
    vkCmdBindVertexBuffers(cmd, 0, 1, &farVB_.buffer, &zero);
    vkCmdBindIndexBuffer(cmd, farIB_.buffer, 0, VK_INDEX_TYPE_UINT32);
    Vec3 off{pc.offsetTime[0], pc.offsetTime[1], pc.offsetTime[2]};
    for (const FarBlock& b : farBlocks_) {
        if (!boxVisible(planes, add(b.boundsMin, off), add(b.boundsMax, off))) continue;
        vkCmdDrawIndexed(cmd, b.indexCount, 1, b.firstIndex, 0, 0);
        stats_.triangles += (int)b.indexCount / 3;
    }
}

void Renderer::retire(Buffer& b) {
    if (b.buffer) retired_.push_back({b, frame_});
    b = Buffer{};
}

// Mirrors the terrain's resident tiles on the GPU: uploads new ones (a few per frame so
// streaming doesn't stall) and retires buffers of tiles the terrain dropped.
void Renderer::syncTiles(bool all) {
    const auto& tiles = terrain_->tiles();
    for (size_t i = 0; i < gpuTiles_.size();) {
        auto it = tiles.find(gpuTiles_[i].key);
        if (it == tiles.end() || it->second->id != gpuTiles_[i].id) {
            retire(gpuTiles_[i].vb);
            retire(gpuTiles_[i].wvb);
            retire(gpuTiles_[i].wib);
            gpuTiles_[i] = std::move(gpuTiles_.back());
            gpuTiles_.pop_back();
        } else {
            ++i;
        }
    }
    int budget = all || gpuTiles_.empty() ? 1 << 30 : kTileUploadsPerFrame;
    for (const auto& kv : tiles) {
        if (budget <= 0) break;
        const TerrainTile& t = *kv.second;
        bool have = false;
        for (const GpuTile& g : gpuTiles_) have |= g.id == t.id;
        if (have) continue;
        GpuTile g;
        g.key = kv.first;
        g.id = t.id;
        g.origin = t.origin;
        g.chunks = t.chunks;
        g.vb = ctx_->createDeviceBuffer(t.vertices.data(), t.vertices.size() * sizeof(TerrainVertex),
                                        VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
        if (!t.waterIndices.empty()) {
            g.wvb = ctx_->createDeviceBuffer(t.waterVertices.data(),
                                             t.waterVertices.size() * sizeof(WaterVertex),
                                             VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
            g.wib = ctx_->createDeviceBuffer(t.waterIndices.data(),
                                             t.waterIndices.size() * sizeof(uint32_t),
                                             VK_BUFFER_USAGE_INDEX_BUFFER_BIT);
            g.waterIndexCount = (uint32_t)t.waterIndices.size();
        }
        gpuTiles_.push_back(std::move(g));
        --budget;
    }
    // Free retired buffers once no frame in flight can still use them.
    for (size_t i = 0; i < retired_.size();) {
        if (retired_[i].frame + kBufferRetireDelay <= frame_) {
            ctx_->destroyBuffer(retired_[i].buffer);
            retired_[i] = retired_.back();
            retired_.pop_back();
        } else {
            ++i;
        }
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
    set4(sky.camPos, Vec3{0, 0, 0});  // the camera is at the origin
    set4(sky.sunDir, f.sunDir);
    set4(sky.fogColor, f.fogColor);
    set4(sky.zenithColor, f.zenithColor);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, skyPipeline_);
    vkCmdPushConstants(cmd, skyLayout_, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                       0, sizeof(sky), &sky);
    vkCmdDraw(cmd, 3, 1, 0, 0);

    ScenePC pc = scenePC(f);

    stats_ = {};
    ++frame_;
    if (terrain_) syncTiles(loadAll_);
    if (vegetation_) updatePropCells(f.camWorld);
    loadAll_ = false;
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, sceneLayout_, 0, 1, &texSet_, 0,
                            nullptr);
    Plane planes[4];
    extractPlanes(f.viewProj, planes);
    const VkShaderStageFlags stages = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
    drawFarTerrain(cmd, f);
    // With far terrain behind them, all resident tiles are drawn (else the hole would show).
    const float maxDist = farBlocks_.empty() ? f.fogEnd + 200.0f : 1e9f;
    if (!gpuTiles_.empty()) {
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, terrainPipeline_);
        vkCmdBindIndexBuffer(cmd, terrainIB_.buffer, 0, VK_INDEX_TYPE_UINT16);
        for (const GpuTile& g : gpuTiles_) {
            setDrawOrigin(pc, f, g.origin);
            Vec3 off{pc.offsetTime[0], pc.offsetTime[1], pc.offsetTime[2]};
            bool bound = false;
            for (const TerrainChunk& c : g.chunks) {
                Vec3 mn = add(c.boundsMin, off), mx = add(c.boundsMax, off);
                // Distance from the camera (the origin) to the chunk's box, ignoring height.
                float dx = std::max({mn.x, 0.0f, -mx.x});
                float dz = std::max({mn.z, 0.0f, -mx.z});
                float d = std::sqrt(dx * dx + dz * dz);
                if (d > maxDist || !boxVisible(planes, mn, mx)) continue;
                if (!bound) {
                    vkCmdPushConstants(cmd, sceneLayout_, stages, 0, sizeof(pc), &pc);
                    VkDeviceSize zero = 0;
                    vkCmdBindVertexBuffers(cmd, 0, 1, &g.vb.buffer, &zero);
                    bound = true;
                }
                int lod = d < 900 ? 0 : d < 2000 ? 1 : d < 4500 ? 2 : 3;
                vkCmdDrawIndexed(cmd, lods_[lod].indexCount, 1, lods_[lod].firstIndex,
                                 (int32_t)c.firstVertex, 0);
                stats_.chunksDrawn++;
                stats_.triangles += (int)lods_[lod].indexCount / 3;
            }
        }
    }
    if (vegetation_ && !resident_.empty()) drawProps(cmd, f);
    bool waterBound = false;
    for (const GpuTile& g : gpuTiles_) {
        if (!g.waterIndexCount) continue;
        setDrawOrigin(pc, f, g.origin);
        float dx = std::max({pc.offsetTime[0], 0.0f, -(pc.offsetTime[0] + (float)kTexturePeriod)});
        float dz = std::max({pc.offsetTime[2], 0.0f, -(pc.offsetTime[2] + (float)kTexturePeriod)});
        if (std::sqrt(dx * dx + dz * dz) > maxDist) continue;
        if (!waterBound) {
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, waterPipeline_);
            waterBound = true;
        }
        vkCmdPushConstants(cmd, sceneLayout_, stages, 0, sizeof(pc), &pc);
        VkDeviceSize zero = 0;
        vkCmdBindVertexBuffers(cmd, 0, 1, &g.wvb.buffer, &zero);
        vkCmdBindIndexBuffer(cmd, g.wib.buffer, 0, VK_INDEX_TYPE_UINT32);
        vkCmdDrawIndexed(cmd, g.waterIndexCount, 1, 0, 0, 0);
    }
    if (f.ui && !f.ui->vertices().empty()) drawUi(cmd, *f.ui);
    vkCmdEndRenderPass(cmd);
}

void Renderer::drawUi(VkCommandBuffer cmd, const UiBatch& ui) {
    int b = uiNext_;
    uiNext_ = (uiNext_ + 1) % kUiBuffers;
    uint32_t n = std::min<uint32_t>((uint32_t)ui.vertices().size(), kUiMaxVertices);
    std::memcpy(uiMapped_[b], ui.vertices().data(), n * sizeof(UiVertex));
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, uiPipeline_);
    VkDeviceSize zero = 0;
    vkCmdBindVertexBuffers(cmd, 0, 1, &uiBuf_[b].buffer, &zero);
    vkCmdDraw(cmd, n, 1, 0, 0);
}

void Renderer::updatePropCells(const DVec3& cam) {
    Vegetation& veg = *vegetation_;
    const float range = kMaxPropDistance;
    const float keep = range + 300.0f;  // hysteresis so cells don't flicker in and out
    const float cs = veg.cellSize();
    auto cellDist = [&](int cx, int cz) {
        double x0 = veg.cellOriginX(cx), z0 = veg.cellOriginZ(cz);
        double dx = std::max({x0 - cam.x, 0.0, cam.x - (x0 + cs)});
        double dz = std::max({z0 - cam.z, 0.0, cam.z - (z0 + cs)});
        return (float)std::sqrt(dx * dx + dz * dz);
    };

    // Release cells that are now far away, or changed (a plant picked or grown back): those
    // are uploaded again below, into a fresh slot so frames in flight keep the old one.
    for (size_t i = 0; i < resident_.size();) {
        if (cellDist(resident_[i].cx, resident_[i].cz) > keep ||
            resident_[i].version != veg.cellVersion(resident_[i].cx, resident_[i].cz)) {
            freeSlots_.push_back({resident_[i].slot, frame_});
            resident_[i] = resident_.back();
            resident_.pop_back();
        } else {
            ++i;
        }
    }

    // Find wanted cells that are missing, nearest first.
    int ccx = (int)std::floor((cam.x - veg.cellOriginX(0)) / cs);
    int ccz = (int)std::floor((cam.z - veg.cellOriginZ(0)) / cs);
    int r = (int)std::ceil(range / cs) + 1;
    std::vector<std::pair<float, int>> wanted;
    for (int cz = std::max(0, ccz - r); cz <= std::min(veg.cellsZ() - 1, ccz + r); ++cz)
        for (int cx = std::max(0, ccx - r); cx <= std::min(veg.cellsX() - 1, ccx + r); ++cx) {
            float d = cellDist(cx, cz);
            if (d > range || !veg.cellReady(cx, cz)) continue;
            bool have = false;
            for (const ResidentCell& rc : resident_)
                if (rc.cx == cx && rc.cz == cz) { have = true; break; }
            if (!have) wanted.push_back({d, cz * veg.cellsX() + cx});
        }
    std::sort(wanted.begin(), wanted.end());

    // On the first frame load everything in view; afterwards a few cells per frame.
    size_t budget = resident_.empty() || loadAll_ ? wanted.size() : (size_t)kNewCellsPerFrame;
    for (size_t i = 0; i < wanted.size() && i < budget; ++i) {
        // Oldest free slot that no in-flight frame can still be reading.
        int pick = -1;
        for (size_t s = 0; s < freeSlots_.size(); ++s)
            if (freeSlots_[s].freedAt == 0 || freeSlots_[s].freedAt + kSlotReuseDelay <= frame_) {
                pick = (int)s;
                break;
            }
        if (pick < 0) break;
        uint32_t slot = freeSlots_[pick].slot;
        freeSlots_.erase(freeSlots_.begin() + pick);

        int cx = wanted[i].second % veg.cellsX(), cz = wanted[i].second / veg.cellsX();
        const PropCell& c = veg.cell(cx, cz);
        ResidentCell rc;
        rc.cx = cx;
        rc.cz = cz;
        rc.slot = slot;
        rc.version = c.version;
        uint32_t n = std::min<uint32_t>((uint32_t)c.instances.size(), slotCapacity_);
        for (size_t k = 0; k <= kPropModelCount * kPropSubBlockCount; ++k)
            rc.ranges[k] = std::min(c.ranges[k], n);
        rc.boundsMin = c.boundsMin;
        rc.boundsMax = c.boundsMax;
        std::memcpy(instanceMapped_ + (size_t)slot * slotCapacity_ * sizeof(PropInstance),
                    c.instances.data(), n * sizeof(PropInstance));
        resident_.push_back(rc);
    }
    // Keep resident cells warm in the vegetation cache (used for trunk collisions too).
    for (const ResidentCell& rc : resident_) veg.cell(rc.cx, rc.cz);
}

void Renderer::drawProps(VkCommandBuffer cmd, const FrameInfo& f) {
    ScenePC pc = scenePC(f);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, propPipeline_);
    VkBuffer bufs[2] = {propVB_.buffer, instanceBuf_.buffer};
    VkDeviceSize offs[2] = {0, 0};
    vkCmdBindVertexBuffers(cmd, 0, 2, bufs, offs);
    vkCmdBindIndexBuffer(cmd, propIB_.buffer, 0, VK_INDEX_TYPE_UINT16);

    Plane planes[4];
    extractPlanes(f.viewProj, planes);
    const float sub = vegetation_->cellSize() / kPropSubBlocks;
    auto lodFor = [](PropType t, float d) {
        if (isPlantType(t)) return d < 40.0f ? 0 : 1;  // the full detail only up close
        if (isSmallProp(t)) return d < 90.0f ? 0 : 1;
        return d < 110.0f ? 0 : d < 450.0f ? 1 : 2;
    };
    // Boxes here are camera-relative, so the camera sits at the origin.
    auto boxDist = [&](float x0, float z0, float x1, float z1) {
        float dx = std::max({x0, 0.0f, -x1});
        float dz = std::max({z0, 0.0f, -z1});
        return std::sqrt(dx * dx + dz * dz);
    };
    auto draw = [&](uint32_t model, int lod, uint32_t first, uint32_t count, uint32_t slot) {
        const PropMeshRange& m = propMeshes_[model][lod];
        vkCmdDrawIndexed(cmd, m.indexCount, count, m.firstIndex, m.vertexOffset,
                         slot * slotCapacity_ + first);
        stats_.props += (int)count;
        stats_.propDraws++;
        stats_.triangles += (int)(m.indexCount / 3 * count);
    };

    for (const ResidentCell& rc : resident_) {
        // Instances are stored relative to the cell corner; draw from there.
        DVec3 origin{vegetation_->cellOriginX(rc.cx), 0.0, vegetation_->cellOriginZ(rc.cz)};
        setDrawOrigin(pc, f, origin);
        Vec3 off{pc.offsetTime[0], pc.offsetTime[1], pc.offsetTime[2]};
        if (!boxVisible(planes, add(rc.boundsMin, off), add(rc.boundsMax, off))) continue;
        vkCmdPushConstants(cmd, sceneLayout_, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                           0, sizeof(pc), &pc);
        float ox = off.x, oz = off.z;
        float cellD = boxDist(ox, oz, ox + vegetation_->cellSize(), oz + vegetation_->cellSize());
        for (uint32_t t = 0; t < kPropTypeCount; ++t) {
            PropType type = (PropType)t;
            float maxD = Vegetation::drawDistance(type);
            if (cellD > maxD) continue;
            uint32_t tb = rc.ranges[propBucket(t, 0, 0)], te = rc.ranges[propBucket(t + 1, 0, 0)];
            if (tb == te) continue;
            const uint32_t model0 = propModel(t, 0);
            const int shared = sharedPropLod(isSmallProp(type));
            if (lodFor(type, cellD) >= shared) {
                // Whole cell is far: the species' three models share one far mesh, so a single
                // draw covers every instance of the species in the cell.
                draw(model0, shared, tb, te - tb, rc.slot);
                continue;
            }
            // Near cell: per sub-block, so close trees get detail and far ones don't.
            for (int b = 0; b < kPropSubBlockCount; ++b) {
                uint32_t first = rc.ranges[propBucket(t, b, 0)];
                uint32_t last = rc.ranges[propBucket(t, b + 1, 0)];
                if (first == last) continue;
                float x0 = ox + (b % kPropSubBlocks) * sub, z0 = oz + (b / kPropSubBlocks) * sub;
                float d = boxDist(x0 - 6, z0 - 6, x0 + sub + 6, z0 + sub + 6);
                if (d > maxD) continue;
                Vec3 mn{x0 - 6, rc.boundsMin.y + off.y, z0 - 6},
                     mx{x0 + sub + 6, rc.boundsMax.y + off.y, z0 + sub + 6};
                if (!boxVisible(planes, mn, mx)) continue;
                int lod = lodFor(type, d);
                if (lod >= shared) {
                    draw(model0, shared, first, last - first, rc.slot);
                    continue;
                }
                for (uint32_t v = 0; v < kPropVariants; ++v) {
                    uint32_t f0 = rc.ranges[propBucket(t, b, v)], f1 = rc.ranges[propBucket(t, b, v) + 1];
                    if (f1 > f0) draw(propModel(t, v), lod, f0, f1 - f0, rc.slot);
                }
            }
        }
    }
}

void Renderer::destroy() {
    if (!ctx_) return;
    VkDevice dev = ctx_->device;
    vkDeviceWaitIdle(dev);
    ctx_->destroyBuffer(terrainIB_);
    ctx_->destroyBuffer(farVB_);
    ctx_->destroyBuffer(farIB_);
    farBlocks_.clear();
    for (GpuTile& g : gpuTiles_) {
        ctx_->destroyBuffer(g.vb);
        ctx_->destroyBuffer(g.wvb);
        ctx_->destroyBuffer(g.wib);
    }
    gpuTiles_.clear();
    for (Retired& r : retired_) ctx_->destroyBuffer(r.buffer);
    retired_.clear();
    terrain_ = nullptr;
    ctx_->destroyBuffer(propVB_);
    ctx_->destroyBuffer(propIB_);
    ctx_->destroyBuffer(instanceBuf_);  // freeing the memory also unmaps it
    instanceMapped_ = nullptr;
    resident_.clear();
    freeSlots_.clear();
    vegetation_ = nullptr;
    ctx_->destroyImage(textures_);
    vkDestroySampler(dev, sampler_, nullptr);
    vkDestroyDescriptorPool(dev, descPool_, nullptr);
    vkDestroyDescriptorSetLayout(dev, setLayout_, nullptr);
    vkDestroyPipeline(dev, propPipeline_, nullptr);
    vkDestroyPipeline(dev, uiPipeline_, nullptr);
    for (int i = 0; i < kUiBuffers; ++i) {
        if (uiMapped_[i]) vkUnmapMemory(dev, uiBuf_[i].memory);
        uiMapped_[i] = nullptr;
        ctx_->destroyBuffer(uiBuf_[i]);
    }
    vkDestroyPipeline(dev, skyPipeline_, nullptr);
    vkDestroyPipeline(dev, terrainPipeline_, nullptr);
    vkDestroyPipeline(dev, waterPipeline_, nullptr);
    vkDestroyPipeline(dev, farPipeline_, nullptr);
    vkDestroyPipelineLayout(dev, sceneLayout_, nullptr);
    vkDestroyPipelineLayout(dev, skyLayout_, nullptr);
    vkDestroyRenderPass(dev, renderPass_, nullptr);
    ctx_ = nullptr;
}

}  // namespace rpg
