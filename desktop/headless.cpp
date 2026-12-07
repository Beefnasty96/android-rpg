// Renders the world from a few camera positions into PPM images, no window needed.
// Usage: rpg_screenshot terrain.mtl out_prefix [width height]
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "biome.h"
#include "game.h"
#include "log.h"
#include "renderer.h"
#include "vk_context.h"

using namespace rpg;

int main(int argc, char** argv) {
    if (argc < 3) {
        std::fprintf(stderr, "usage: %s terrain.mtl out_prefix [w h]\n", argv[0]);
        return 1;
    }
    uint32_t W = argc > 4 ? (uint32_t)std::atoi(argv[3]) : 1280;
    uint32_t H = argc > 4 ? (uint32_t)std::atoi(argv[4]) : 720;
    std::ifstream file(argv[1], std::ios::binary);
    std::vector<uint8_t> data((std::istreambuf_iterator<char>(file)), {});
    Game game;
    if (!game.init(data.data(), data.size())) return 1;

    VkContext ctx;
    ctx.createInstance({});
    ctx.createDevice(VK_NULL_HANDLE, false);
    const VkFormat colorFormat = VK_FORMAT_R8G8B8A8_SRGB;
    VkFormat depthFormat = ctx.pickDepthFormat();
    Renderer renderer;
    renderer.init(&ctx, colorFormat, depthFormat, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    renderer.uploadTerrain(game.terrain(), &game.vegetation());

    Image color = ctx.createImage(W, H, colorFormat,
                                  VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
                                  VK_IMAGE_ASPECT_COLOR_BIT);
    Image depth = ctx.createImage(W, H, depthFormat, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT,
                                  VK_IMAGE_ASPECT_DEPTH_BIT);
    VkImageView views[2] = {color.view, depth.view};
    VkFramebufferCreateInfo fci{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
    fci.renderPass = renderer.renderPass();
    fci.attachmentCount = 2;
    fci.pAttachments = views;
    fci.width = W;
    fci.height = H;
    fci.layers = 1;
    VkFramebuffer fb;
    VK_CHECK(vkCreateFramebuffer(ctx.device, &fci, nullptr, &fb));
    Buffer readback = ctx.createBuffer((VkDeviceSize)W * H * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                                       VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                           VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);

    // Extra viewpoints found by searching near spawn: an open meadow, a forest edge seen
    // from outside, and a beach looking along the shore.
    const Terrain& T = game.terrain();
    auto find = [&](auto score) {
        Vec3 best = T.spawn();
        float bestS = -1e9f;
        for (int j = -60; j <= 60; ++j)
            for (int i = -60; i <= 60; ++i) {
                float x = T.spawn().x + i * 60.0f, z = T.spawn().z + j * 60.0f;
                if (std::fabs(x) > T.halfExtentX() - 50 || std::fabs(z) > T.halfExtentZ() - 50) continue;
                float h = T.heightAt(x, z);
                if (T.waterAt(x, z) > h - 0.5f) continue;
                float s = score(x, z, h) - 0.0001f * (std::fabs(i) + std::fabs(j));
                if (s > bestS) { bestS = s; best = Vec3{x, h, z}; }
            }
        return best;
    };
    auto forestAt = [&](float x, float z) {
        return biomeAt(x, z, T.slopeAt(x, z), T.sandAt(x, z), T.heightAt(x, z)).forest;
    };
    Vec3 meadow = find([&](float x, float z, float) {
        return -2 * forestAt(x, z) - 3 * T.slopeAt(x, z) - 2 * T.sandAt(x, z) + forestAt(x + 300, z);
    });
    Vec3 beach = find([&](float x, float z, float) {
        return T.sandAt(x, z) - T.slopeAt(x, z) * 2;
    });

    struct Shot { const char* name; Vec3 at; float yaw; float walk; float lift; float pitch; };
    const float sy = T.spawnYaw();
    const Shot shots[] = {
        {"spawn", T.spawn(), sy, 0.0f, 0.0f, -0.05f},
        {"inland", T.spawn(), sy + 3.1f, 0.0f, 0.0f, -0.05f},
        {"walked", T.spawn(), sy + 3.1f, 60.0f, 0.0f, -0.02f},
        {"aerial", T.spawn(), sy + 0.6f, 0.0f, 250.0f, -0.35f},
        {"meadow", meadow, kPi * 0.5f, 0.0f, 0.0f, -0.04f},
        {"beach", beach, sy + 1.2f, 0.0f, 0.0f, -0.08f},
        {"hilltop", meadow, kPi * 0.5f, 0.0f, 40.0f, -0.12f},
        {"edge", meadow, kPi * 0.5f, 240.0f, 0.0f, 0.02f},
    };
    InputState idle;
    for (const Shot& s : shots) {
        Player& p = game.player();
        p.pos = s.at;
        p.yaw = s.yaw;
        p.pitch = s.pitch;
        for (int i = 0; i < 4; ++i) game.update(0.05f, idle);  // settle on the ground
        if (s.walk > 0) {
            InputState walk;
            walk.moveY = 1;
            walk.travel = true;
            for (int i = 0; i < 20; ++i) game.update(s.walk / (80.0f * 20.0f), walk);
            game.update(0.05f, idle);
        }
        p.pos.y += s.lift;
        FrameInfo f = game.frame((float)W / H);
        if (s.lift > 0) p.pos.y -= s.lift;

        ctx.immediate([&](VkCommandBuffer cmd) {
            renderer.record(cmd, fb, {W, H}, f);
            VkBufferImageCopy region{};
            region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            region.imageExtent = {W, H, 1};
            vkCmdCopyImageToBuffer(cmd, color.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                   readback.buffer, 1, &region);
        });
        void* mapped;
        VK_CHECK(vkMapMemory(ctx.device, readback.memory, 0, VK_WHOLE_SIZE, 0, &mapped));
        std::string path = std::string(argv[2]) + "_" + s.name + ".ppm";
        FILE* out = std::fopen(path.c_str(), "wb");
        std::fprintf(out, "P6\n%u %u\n255\n", W, H);
        const uint8_t* px = (const uint8_t*)mapped;
        for (size_t i = 0; i < (size_t)W * H; ++i) std::fwrite(px + i * 4, 1, 3, out);
        std::fclose(out);
        vkUnmapMemory(ctx.device, readback.memory);
        const RenderStats& st = renderer.stats();
        LOGI("%s: %d chunks, %d props in %d draws, %d triangles, player at (%.0f, %.1f, %.0f)%s",
             path.c_str(), st.chunksDrawn, st.props, st.propDraws, st.triangles, p.pos.x, p.pos.y, p.pos.z, p.swimming ? " swimming" : "");
    }

    vkDestroyFramebuffer(ctx.device, fb, nullptr);
    ctx.destroyBuffer(readback);
    ctx.destroyImage(color);
    ctx.destroyImage(depth);
    renderer.destroy();
    ctx.destroy();
    return 0;
}
