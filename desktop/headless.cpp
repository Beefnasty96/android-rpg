// Renders the world from a few camera positions into PPM images, no window needed.
// Usage: rpg_screenshot terrain.mtl out_prefix [width height]
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>
#include <chrono>
#include <cmath>
#include <thread>

#include "biome.h"
#include "game.h"
#include "log.h"
#include "renderer.h"
#include "vk_context.h"

using namespace rpg;

int main(int argc, char** argv) {
    if (argc < 3) {
        std::fprintf(stderr, "usage: %s michigan.mwp out_prefix [w h]\n", argv[0]);
        return 1;
    }
    uint32_t W = argc > 4 ? (uint32_t)std::atoi(argv[3]) : 1280;
    uint32_t H = argc > 4 ? (uint32_t)std::atoi(argv[4]) : 720;
    Game game;
    if (!game.init(argv[1])) return 1;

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

    Terrain& T = game.terrain();
    // Loads the 3 x 3 tiles around a point (the loader thread works in the background).
    auto stream = [&](double x, double z) {
        T.ensureLoaded(x, z);
        for (int i = 0; i < 400; ++i) {
            T.update(x, z);
            size_t want = 0;
            int tx = (int)std::floor(x / T.tileSize()), tz = (int)std::floor(z / T.tileSize());
            for (int dz = -1; dz <= 1; ++dz)
                for (int dx = -1; dx <= 1; ++dx) {
                    int ax = tx + dx, az = tz + dz;
                    if (ax >= 0 && az >= 0 && ax < T.tilesX() && az < T.tilesZ()) ++want;
                }
            if (T.tiles().size() >= want) return;
            std::this_thread::sleep_for(std::chrono::milliseconds(25));
        }
    };

    // Search near a point for a spot that scores best (dry land only).
    auto find = [&](DVec3 around, auto score) {
        stream(around.x, around.z);
        DVec3 best = around;
        float bestS = -1e9f;
        for (int j = -40; j <= 40; ++j)
            for (int i = -40; i <= 40; ++i) {
                double x = around.x + i * 60.0, z = around.z + j * 60.0;
                if (!T.isLoaded(x, z)) continue;
                float h = T.heightAt(x, z);
                if (T.waterAt(x, z) > h - 0.5f) continue;
                float sc = score(x, z, h) - 0.0001f * (std::fabs(i) + std::fabs(j));
                if (sc > bestS) { bestS = sc; best = DVec3{x, h, z}; }
            }
        return best;
    };
    auto forestAt = [&](double x, double z) {
        return biomeAt((float)x, (float)z, T.slopeAt(x, z), T.sandAt(x, z), T.heightAt(x, z)).forest;
    };

    const DVec3 spawn = game.spawnPoint();
    const float sy = game.spawnYaw();
    DVec3 meadow = find(spawn, [&](double x, double z, float) {
        return -2 * forestAt(x, z) - 3 * T.slopeAt(x, z) - 2 * T.sandAt(x, z) + forestAt(x + 300, z);
    });
    DVec3 beach = find(spawn, [&](double x, double z, float) { return T.sandAt(x, z) - T.slopeAt(x, z) * 2; });
    // Landmarks across the state (game coordinates from tools/build_world.py's projection).
    DVec3 mackinac = find(DVec3{474506, 0, 300415}, [&](double x, double z, float h) {
        return T.sandAt(x, z) * 0.5f + h * 0.01f;
    });
    DVec3 porcupine = find(DVec3{93432, 0, 184499}, [&](double, double, float h) { return h; });
    DVec3 pictured = find(DVec3{340932, 0, 215520}, [&](double x, double z, float h) {
        return h * 0.02f - std::fabs(T.waterAt(x, z + 400) > 0 ? 0.0f : 3.0f);
    });

    struct Shot { const char* name; DVec3 at; float yaw; float walk; float lift; float pitch; };
    const Shot shots[] = {
        {"spawn", spawn, sy, 0.0f, 0.0f, -0.05f},
        {"inland", spawn, sy + 3.1f, 0.0f, 0.0f, -0.05f},
        {"aerial", spawn, sy + 0.6f, 0.0f, 250.0f, -0.35f},
        {"meadow", meadow, kPi * 0.5f, 0.0f, 0.0f, -0.04f},
        {"beach", beach, sy + 1.2f, 0.0f, 0.0f, -0.08f},
        {"edge", meadow, kPi * 0.5f, 240.0f, 0.0f, 0.02f},
        {"mackinac", mackinac, kPi * 0.6f, 0.0f, 60.0f, -0.08f},
        {"porcupine", porcupine, -kPi * 0.5f, 0.0f, 20.0f, -0.10f},
        {"pictured_rocks", pictured, kPi, 0.0f, 30.0f, -0.12f},
    };
    InputState idle;
    for (const Shot& s : shots) {
        Player& p = game.player();
        p.pos = s.at;
        p.yaw = s.yaw;
        p.pitch = s.pitch;
        stream(p.pos.x, p.pos.z);
        for (int i = 0; i < 4; ++i) game.update(0.05f, idle);  // settle on the ground
        if (s.walk > 0) {
            InputState walk;
            walk.moveY = 1;
            walk.travel = true;
            for (int i = 0; i < 20; ++i) game.update(s.walk / (80.0f * 20.0f), walk);
            game.update(0.05f, idle);
        }
        stream(p.pos.x, p.pos.z);
        p.pos.y += s.lift;
        FrameInfo f = game.frame((float)W / H);
        if (s.lift > 0) p.pos.y -= s.lift;
        // A few warm-up frames so every nearby tile and prop cell is on the GPU.
        for (int i = 0; i < 6; ++i) {
            renderer.loadEverythingNextFrame();
            ctx.immediate([&](VkCommandBuffer cmd) { renderer.record(cmd, fb, {W, H}, f); });
        }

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
