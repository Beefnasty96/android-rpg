// Draws the world (sky, terrain, water) into a render pass. Platform layers own the
// swapchain or offscreen target and call record() each frame.
#pragma once
#include <vulkan/vulkan.h>

#include <vector>

#include "vecmath.h"
#include "terrain.h"
#include "ui.h"
#include "vegetation.h"
#include "vk_context.h"

namespace rpg {

struct FrameInfo {
    Mat4 viewProj;     // view-projection with the camera at the origin
    DVec3 camWorld;    // camera position in world coordinates
    Vec3 sunDir;
    Vec3 fogColor;     // linear
    Vec3 zenithColor;  // linear
    float time = 0;
    float fogStart = 400, fogEnd = 4000;
    const UiBatch* ui = nullptr;  // HUD / menus drawn over the world (optional)
};

struct RenderStats {
    int chunksDrawn = 0;
    int triangles = 0;
    int props = 0;       // trees, bushes and rocks drawn
    int propDraws = 0;   // draw calls spent on them
};

class Renderer {
public:
    // finalColorLayout: PRESENT_SRC_KHR for swapchains, TRANSFER_SRC_OPTIMAL for screenshots.
    void init(VkContext* ctx, VkFormat colorFormat, VkFormat depthFormat,
              VkImageLayout finalColorLayout);
    // Connects the streaming terrain (and optional vegetation). The renderer mirrors the
    // terrain's resident tiles on the GPU every frame, so both must outlive the renderer
    // or be re-uploaded.
    void uploadTerrain(const Terrain& terrain, Vegetation* vegetation = nullptr);
    void destroy();

    VkRenderPass renderPass() const { return renderPass_; }
    // Records the full frame: begins and ends the render pass on the given framebuffer.
    void record(VkCommandBuffer cmd, VkFramebuffer fb, VkExtent2D extent, const FrameInfo& f);
    const RenderStats& stats() const { return stats_; }
    // Makes the next record() upload every resident tile and prop cell at once instead of
    // spreading them over frames (used for screenshots).
    void loadEverythingNextFrame() { loadAll_ = true; }

private:
    void createRenderPass(VkImageLayout finalLayout);
    void createTextures();
    void createPropMeshes();
    void updatePropCells(const DVec3& camWorld);
    void syncTiles(bool all);
    void retire(Buffer& b);
    void drawProps(VkCommandBuffer cmd, const FrameInfo& f);
    void createPipelines();
    void buildFarTerrain(const WorldOverview& o);
    void drawFarTerrain(VkCommandBuffer cmd, const FrameInfo& f);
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
               waterPipeline_ = VK_NULL_HANDLE, propPipeline_ = VK_NULL_HANDLE,
               farPipeline_ = VK_NULL_HANDLE, uiPipeline_ = VK_NULL_HANDLE;

    // UI vertices: a few host-visible buffers used in turn, so frames in flight keep theirs.
    static constexpr int kUiBuffers = 3;
    static constexpr uint32_t kUiMaxVertices = 60000;
    Buffer uiBuf_[kUiBuffers];
    void* uiMapped_[kUiBuffers] = {};
    int uiNext_ = 0;
    void drawUi(VkCommandBuffer cmd, const UiBatch& ui);

    // Far terrain: the whole island at low detail, in blocks for frustum culling.
    struct FarBlock { uint32_t firstIndex, indexCount; Vec3 boundsMin, boundsMax; };
    Buffer farVB_, farIB_;
    std::vector<FarBlock> farBlocks_;

    // Ground / prop textures.
    Image textures_;
    VkSampler sampler_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout setLayout_ = VK_NULL_HANDLE;
    VkDescriptorPool descPool_ = VK_NULL_HANDLE;
    VkDescriptorSet texSet_ = VK_NULL_HANDLE;

    // Props: one mesh buffer for every type/LOD, and a pool of instance "slots", one per
    // prop cell near the camera, in host-visible memory written directly by the CPU.
    struct PropMeshRange { uint32_t firstIndex, indexCount; int32_t vertexOffset; };
    PropMeshRange propMeshes_[kPropModelCount][kPropLods]{};
    Buffer propVB_, propIB_, instanceBuf_;
    uint8_t* instanceMapped_ = nullptr;
    uint32_t slotCapacity_ = 0;
    struct ResidentCell {
        int cx, cz;
        uint32_t slot;
        uint32_t version;
        uint32_t ranges[kPropModelCount * kPropSubBlockCount + 1];
        Vec3 boundsMin, boundsMax;
    };
    std::vector<ResidentCell> resident_;
    struct FreeSlot { uint32_t slot; uint64_t freedAt; };
    std::vector<FreeSlot> freeSlots_;
    Vegetation* vegetation_ = nullptr;
    uint64_t frame_ = 0;
    bool loadAll_ = false;

    // Terrain: one shared LOD index buffer, and per-tile vertex / water buffers.
    Buffer terrainIB_;
    struct Lod { uint32_t firstIndex, indexCount; };
    std::vector<Lod> lods_;
    const Terrain* terrain_ = nullptr;
    struct GpuTile {
        int key = 0;
        uint64_t id = 0;
        DVec3 origin;
        std::vector<TerrainChunk> chunks;
        Buffer vb, wvb, wib;
        uint32_t waterIndexCount = 0;
    };
    std::vector<GpuTile> gpuTiles_;
    struct Retired { Buffer buffer; uint64_t frame; };
    std::vector<Retired> retired_;
    RenderStats stats_;
};

}  // namespace rpg
