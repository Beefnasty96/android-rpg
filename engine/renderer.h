// Draws the world (sky, terrain, water) into a render pass. Platform layers own the
// swapchain or offscreen target and call record() each frame.
#pragma once
#include <vulkan/vulkan.h>

#include <vector>

#include "vecmath.h"
#include "terrain.h"
#include "vk_context.h"

namespace rpg {

struct FrameInfo {
    Mat4 viewProj;
    Vec3 camPos;
    Vec3 sunDir;
    Vec3 fogColor;     // linear
    Vec3 zenithColor;  // linear
    float time = 0;
    float fogStart = 400, fogEnd = 4000;
};

struct RenderStats {
    int chunksDrawn = 0;
    int triangles = 0;
};

class Renderer {
public:
    // finalColorLayout: PRESENT_SRC_KHR for swapchains, TRANSFER_SRC_OPTIMAL for screenshots.
    void init(VkContext* ctx, VkFormat colorFormat, VkFormat depthFormat,
              VkImageLayout finalColorLayout);
    void uploadTerrain(const Terrain& terrain);
    void destroy();

    VkRenderPass renderPass() const { return renderPass_; }
    // Records the full frame: begins and ends the render pass on the given framebuffer.
    void record(VkCommandBuffer cmd, VkFramebuffer fb, VkExtent2D extent, const FrameInfo& f);
    const RenderStats& stats() const { return stats_; }

private:
    void createRenderPass(VkImageLayout finalLayout);
    void createPipelines();
    VkPipeline makePipeline(const uint32_t* vs, size_t vsSize, const uint32_t* fs, size_t fsSize,
                            VkPipelineLayout layout,
                            const std::vector<VkVertexInputBindingDescription>& bindings,
                            const std::vector<VkVertexInputAttributeDescription>& attrs,
                            bool depthTest, bool depthWrite, bool blend);

    VkContext* ctx_ = nullptr;
    VkFormat colorFormat_{}, depthFormat_{};
    VkRenderPass renderPass_ = VK_NULL_HANDLE;
    VkPipelineLayout sceneLayout_ = VK_NULL_HANDLE, skyLayout_ = VK_NULL_HANDLE;
    VkPipeline skyPipeline_ = VK_NULL_HANDLE, terrainPipeline_ = VK_NULL_HANDLE,
               waterPipeline_ = VK_NULL_HANDLE;

    Buffer terrainVB_, terrainIB_, waterVB_, waterIB_;
    struct Lod { uint32_t firstIndex, indexCount; };
    std::vector<Lod> lods_;
    std::vector<TerrainChunk> chunks_;
    uint32_t waterIndexCount_ = 0;
    RenderStats stats_;
};

}  // namespace rpg
