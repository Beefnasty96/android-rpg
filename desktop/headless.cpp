// Renders the world from a few camera positions into PPM images, no window needed.
// Usage: rpg_screenshot island-v3.mwp out_prefix [width height]
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>
#include <chrono>
#include <cmath>
#include <thread>

#include "alchemy.h"
#include "biome.h"
#include "game.h"
#include "log.h"
#include "renderer.h"
#include "vk_context.h"

using namespace rpg;

int main(int argc, char** argv) {
    if (argc < 3) {
        std::fprintf(stderr, "usage: %s island-v3.mwp out_prefix [w h]\n", argv[0]);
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
    auto biomeHere = [&](double x, double z) {
        return biomeAt((float)x, (float)z, T.slopeAt(x, z), T.sandAt(x, z), T.heightAt(x, z),
                       (Region)T.regionAt(x, z));
    };
    auto forestAt = [&](double x, double z) { return biomeHere(x, z).forest; };
    // A spot inside the given region near a point on the map (fractions of the 840 km design
    // square, as in tools/island/layout.py), scored by `extra`.
    auto inRegion = [&](double fx, double fz, Region want, auto extra) {
        DVec3 around{fx * 840000.0, 0, fz * 840000.0};
        return find(around, [&](double x, double z, float h) {
            return (T.regionAt(x, z) == want ? 10.0f : 0.0f) + extra(x, z, h);
        });
    };
    auto flat = [&](double x, double z, float) { return -3 * T.slopeAt(x, z); };
    auto high = [&](double, double, float h) { return h * 0.004f; };

    const DVec3 spawn = game.spawnPoint();
    const float sy = game.spawnYaw();
    DVec3 meadow = find(spawn, [&](double x, double z, float) {
        return -2 * forestAt(x, z) - 3 * T.slopeAt(x, z) - 2 * T.sandAt(x, z) + forestAt(x + 300, z);
    });
    DVec3 beach = find(DVec3{0.60 * 840000, 0, 0.93 * 840000},
                       [&](double x, double z, float) { return T.sandAt(x, z) - T.slopeAt(x, z) * 2; });
    DVec3 forest = inRegion(0.56, 0.31, kRegionForest, [&](double x, double z, float) { return forestAt(x, z) - T.slopeAt(x, z); });
    DVec3 plains = inRegion(0.49, 0.50, kRegionPlains, flat);
    DVec3 arctic = inRegion(0.52, 0.16, kRegionArctic, high);
    DVec3 mountains = inRegion(0.355, 0.44, kRegionMountains, high);
    DVec3 mushroom = inRegion(0.585, 0.53, kRegionMushroom, flat);
    DVec3 swamp = inRegion(0.67, 0.65, kRegionSwamp, flat);
    DVec3 desert = inRegion(0.56, 0.74, kRegionDesert, high);
    DVec3 jungle = inRegion(0.55, 0.89, kRegionJungle, flat);

    // Species galleries: each biome's trees planted in rows on flat ground a few km from the
    // biome shot above, two species per row, each species' six models side by side
    // (gallery_<biome>_1, _2, _3). The camera stands south of the row looking north.
    struct Gallery { std::string name; DVec3 at; };
    std::vector<Gallery> galleries;
    auto gallery = [&](const char* name, double fx, double fz, Region r, std::vector<PropType> species) {
        for (size_t part = 0; part * 2 < species.size(); ++part) {
            double ox = part * 600.0 / 840000.0;
            DVec3 at = inRegion(fx + ox, fz, r, [&](double x, double z, float) {
                float worst = 0, wet = 0;  // flattest dry stretch along the row and in front of it
                for (int k = -4; k <= 4; ++k) {
                    worst = std::max(worst, T.slopeAt(x + k * 14.0, z));
                    for (double dz : {0.0, 30.0, 60.0})
                        if (T.waterAt(x + k * 14.0, z + dz) > T.heightAt(x + k * 14.0, z + dz) - 0.5f) wet += 1;
                }
                float taken = 0;  // keep clear of other galleries
                for (const Gallery& o : galleries)
                    if (std::fabs(o.at.x - x) < 450 && std::fabs(o.at.z - z) < 450) taken = 50;
                return -6 * worst - wet - taken - (T.roadEdgeDistance(x, z) < 120 ? 5.0f : 0.0f);
            });
            std::vector<uint32_t> models;
            for (size_t k = part * 2; k < std::min(species.size(), part * 2 + 2); ++k)
                for (uint32_t v = 0; v < kPropVariants; ++v) models.push_back(propModel(species[k], v));
            game.vegetation().addShowcase(at.x, at.z, models, 11.0f, 160.0f);
            galleries.push_back({std::string(name) + "_" + std::to_string(part + 1), at});
        }
    };
    gallery("gallery_forest", 0.545, 0.30, kRegionForest, {kTreeFir, kTreeMaple, kTreeBirch, kTreeBeech, kTreeElm, kTreeElder});
    gallery("gallery_plains", 0.50, 0.505, kRegionPlains, {kTreePoplar, kTreeBlossom, kTreeHawthorn, kTreeChestnut, kTreeGoldAsh});
    gallery("gallery_arctic", 0.50, 0.17, kRegionArctic,
            {kTreeFrostSpruce, kTreeKrummholz, kTreeLarch, kTreeWhitewood, kTreeIcebloom, kTreeJuniper});
    gallery("gallery_mountains", 0.36, 0.46, kRegionMountains,
            {kTreeCragPine, kTreeBristlecone, kTreeStoneCedar, kTreeRowan, kTreeEmberleaf});
    gallery("gallery_desert", 0.545, 0.75, kRegionDesert,
            {kTreeColumnCactus, kTreeSpikecrown, kTreeDatePalm, kTreeJugtree, kTreeThornAcacia, kTreePaddleCactus});
    gallery("gallery_swamp", 0.66, 0.66, kRegionSwamp, {kTreeCypress, kTreeWillow, kTreeMangrove, kTreeMossOak, kTreeTupelo});
    gallery("gallery_shared", 0.47, 0.49, kRegionPlains, {kTreeOak, kTreeWandererPine, kTreeSnag});
    gallery("gallery_jungle", 0.55, 0.885, kRegionJungle,
            {kTreeKapok, kTreeCoconutPalm, kTreeBanyan, kTreeFern, kTreeBamboo, kTreeFlameTree});
    gallery("gallery_mushroom", 0.595, 0.54, kRegionMushroom,
            {kTreeParasol, kTreeShelfTower, kTreePuffball, kTreeMorel, kTreeInkcap, kTreeGlowcap});
    // Plant galleries: three species per shot, each as two fresh plants and one picked
    // (plants_<biome>_1.._3). The camera stands 4.5 m south of the row.
    std::vector<Gallery> plantGalleries;
    auto plantGallery = [&](const char* name, double fx, double fz, Region r) {
        std::vector<uint32_t> species;
        for (uint32_t i = 0; i < kPlantCount; ++i)
            if (plantDef(i).home == (r == kRegionCount ? kAnyRegion : (uint8_t)r)) species.push_back(i);
        Region where = r == kRegionCount ? kRegionPlains : r;
        for (size_t part = 0; part * 3 < species.size(); ++part) {
            double ox = part * 300.0 / 840000.0;
            DVec3 at = inRegion(fx + ox, fz, where, [&](double x, double z, float) {
                float worst = 0, wet = 0;
                for (int k = -3; k <= 3; ++k) {
                    worst = std::max(worst, T.slopeAt(x + k * 3.0, z));
                    for (double dz : {0.0, 5.0})
                        if (T.waterAt(x + k * 3.0, z + dz) > T.heightAt(x + k * 3.0, z + dz) - 0.5f) wet += 1;
                }
                float taken = 0;
                for (const Gallery& o : galleries) if (std::fabs(o.at.x - x) < 450 && std::fabs(o.at.z - z) < 450) taken = 50;
                for (const Gallery& o : plantGalleries) if (std::fabs(o.at.x - x) < 200 && std::fabs(o.at.z - z) < 200) taken = 50;
                return -6 * worst - wet - taken - (T.roadEdgeDistance(x, z) < 60 ? 5.0f : 0.0f);
            });
            std::vector<uint32_t> models;
            for (size_t k = part * 3; k < std::min(species.size(), part * 3 + 3); ++k) {
                uint32_t t = kPlantFirst + species[k];
                models.push_back(propModel(t, 0));
                models.push_back(propModel(t, 1));
                models.push_back(propModel(t, kPickedVariant));
            }
            game.vegetation().addShowcase(at.x, at.z, models, 1.05f, 30.0f);
            plantGalleries.push_back({std::string(name) + "_" + std::to_string(part + 1), at});
        }
    };
    plantGallery("plants_shared", 0.47, 0.50, kRegionCount);
    plantGallery("plants_forest", 0.545, 0.305, kRegionForest);
    plantGallery("plants_plains", 0.50, 0.51, kRegionPlains);
    plantGallery("plants_arctic", 0.50, 0.175, kRegionArctic);
    plantGallery("plants_mountains", 0.36, 0.465, kRegionMountains);
    plantGallery("plants_desert", 0.545, 0.755, kRegionDesert);
    plantGallery("plants_swamp", 0.66, 0.665, kRegionSwamp);
    plantGallery("plants_jungle", 0.55, 0.89, kRegionJungle);
    plantGallery("plants_mushroom", 0.595, 0.545, kRegionMushroom);
    const float plantBack = std::getenv("RPG_PLANT_BACK") ? (float)std::atof(std::getenv("RPG_PLANT_BACK")) : 3.4f;

    const float galleryBack = std::getenv("RPG_GALLERY_BACK") ? (float)std::atof(std::getenv("RPG_GALLERY_BACK")) : 56.0f;

    // A dry spot about 150 m from inland water (a pond, lake or stream), and the yaw that faces it.
    auto inlandWater = [&](double x, double z) {
        float w = T.waterAt(x, z);
        return w > 2.0f && w > T.heightAt(x, z) + 0.3f;
    };
    auto byWater = [&](double fx, double fz, float& yaw) {
        DVec3 at = find(DVec3{fx * 840000.0, 0, fz * 840000.0}, [&](double x, double z, float) {
            int wet = 0;
            for (int k = 0; k < 16; ++k) {
                float a = k * kPi / 8;
                wet += inlandWater(x + 150 * std::sin(a), z - 150 * std::cos(a));
            }
            return (wet >= 2 && wet <= 7 ? 5.0f : 0.0f) - T.slopeAt(x, z);
        });
        float sx = 0, sz = 0;
        for (int k = 0; k < 16; ++k) {
            float a = k * kPi / 8;
            if (inlandWater(at.x + 150 * std::sin(a), at.z - 150 * std::cos(a))) { sx += std::sin(a); sz -= std::cos(a); }
        }
        yaw = std::atan2(sx, -sz);
        return at;
    };
    // A dry spot beside a river that runs downhill (water levels differ around it).
    auto byRiver = [&](double fx, double fz, float& yaw) {
        DVec3 at = find(DVec3{fx * 840000.0, 0, fz * 840000.0}, [&](double x, double z, float) {
            float lo = 1e9f, hi = -1e9f;
            int wet = 0;
            for (int k = 0; k < 16; ++k) {
                float a = k * kPi / 8;
                double px = x + 90 * std::sin(a), pz = z - 90 * std::cos(a);
                if (!inlandWater(px, pz)) continue;
                float w = T.waterAt(px, pz);
                lo = std::min(lo, w); hi = std::max(hi, w);
                ++wet;
            }
            return (wet >= 2 && wet <= 6 && hi - lo > 0.5f ? 5.0f + std::min(hi - lo, 5.0f) : 0.0f) - T.slopeAt(x, z);
        });
        float sx = 0, sz = 0;
        for (int k = 0; k < 16; ++k) {
            float a = k * kPi / 8;
            if (inlandWater(at.x + 90 * std::sin(a), at.z - 90 * std::cos(a))) { sx += std::sin(a); sz -= std::cos(a); }
        }
        yaw = std::atan2(sx, -sz);
        return at;
    };
    float yRiverF, yRiverJ, yRiverM;
    DVec3 riverForest = byRiver(383370.0 / 840000, 265770.0 / 840000, yRiverF);
    DVec3 riverJungle = byRiver(396570.0 / 840000, 692640.0 / 840000, yRiverJ);
    DVec3 riverMount = byRiver(329010.0 / 840000, 389550.0 / 840000, yRiverM);
    float yPondF, yPondA, yCreek, yPondJ;
    DVec3 pondForest = byWater(0.50, 0.33, yPondF);
    DVec3 pondArctic = byWater(0.55, 0.18, yPondA);
    DVec3 creekPlains = byWater(0.47, 0.47, yCreek);
    DVec3 pondJungle = byWater(0.50, 0.86, yPondJ);

    // The spawn faces a settlement spot about 850 m along the road (version 3 packs).
    const DVec3 town{spawn.x + std::sin(sy) * 850.0, 0.0, spawn.z - std::cos(sy) * 850.0};
    struct Shot { std::string name; DVec3 at; float yaw; float walk; float lift; float pitch; float flyAlt = 0; };
    std::vector<Shot> shots = {
        {"spawn", spawn, sy, 0.0f, 0.0f, -0.05f},
        {"road_down", spawn, sy, 0.0f, 0.0f, -0.45f},
        {"road_aerial", spawn, sy, 0.0f, 0.0f, -0.40f, 60.0f},
        {"road_behind", spawn, sy + kPi, 0.0f, 0.0f, -0.08f},
        {"town_aerial", town, sy, 0.0f, 0.0f, -0.9f, 700.0f},
        {"town_high", town, sy + 0.5f, 0.0f, 0.0f, -0.7f, 2500.0f},
        {"inland", spawn, sy + 3.1f, 0.0f, 0.0f, -0.05f},
        {"aerial", spawn, sy + 0.6f, 0.0f, 250.0f, -0.35f},
        {"meadow", meadow, kPi * 0.5f, 0.0f, 0.0f, -0.04f},
        {"edge", meadow, kPi * 0.5f, 240.0f, 0.0f, 0.02f},
        {"beach", beach, 0.0f, 0.0f, 0.0f, -0.08f},
        {"forest", forest, 0.4f, 0.0f, 0.0f, -0.03f},
        {"plains", plains, -kPi * 0.5f, 0.0f, 3.0f, -0.04f},
        {"arctic", arctic, 1.0f, 0.0f, 2.0f, -0.08f},
        {"mountains", mountains, kPi * 0.5f, 0.0f, 2.0f, -0.10f},
        {"mushroom", mushroom, 2.0f, 0.0f, 0.0f, 0.05f},
        {"mushroom_aerial", mushroom, 2.0f, 0.0f, 120.0f, -0.30f},
        {"swamp", swamp, 0.8f, 0.0f, 0.0f, -0.04f},
        {"swamp_aerial", swamp, 0.8f, 0.0f, 80.0f, -0.35f},
        {"mountains_far", mountains, -kPi * 0.5f, 0.0f, 2.0f, -0.05f},
        {"desert", desert, 2.5f, 0.0f, 2.0f, -0.06f},
        {"jungle", jungle, 0.0f, 0.0f, 0.0f, 0.04f},
        {"jungle_aerial", jungle, 0.0f, 0.0f, 150.0f, -0.30f},
        {"water_forest", pondForest, yPondF, 0.0f, 0.0f, -0.06f},
        {"water_forest_aerial", pondForest, yPondF, 0.0f, 300.0f, -0.45f},
        {"water_arctic", pondArctic, yPondA, 0.0f, 2.0f, -0.06f},
        {"water_plains", creekPlains, yCreek, 0.0f, 2.0f, -0.06f},
        {"water_plains_aerial", creekPlains, yCreek, 0.0f, 300.0f, -0.45f},
        {"water_jungle", pondJungle, yPondJ, 0.0f, 0.0f, -0.04f},
        {"river_forest", riverForest, yRiverF, 0.0f, 1.0f, -0.10f},
        {"river_forest_aerial", riverForest, yRiverF, 0.0f, 120.0f, -0.55f},
        {"river_jungle", riverJungle, yRiverJ, 0.0f, 1.0f, -0.10f},
        {"river_mountains", riverMount, yRiverM, 0.0f, 3.0f, -0.12f},
        {"river_mountains_aerial", riverMount, yRiverM, 0.0f, 150.0f, -0.55f},
        {"fly_low", spawn, sy + 2.5f, 0.0f, 0.0f, -0.12f, 400.0f},
        {"fly_high", spawn, sy + 2.5f, 0.0f, 0.0f, -0.25f, 3000.0f},
        {"fly_very_high", DVec3{0.45 * 840000, 0, 0.62 * 840000}, 0.0f, 0.0f, 0.0f, -0.55f, 12000.0f},
    };
    for (const Gallery& g : plantGalleries)
        shots.push_back({g.name, DVec3{g.at.x, 0, g.at.z + plantBack}, 0.0f, 0.0f, -0.5f, -0.32f});
    // Walking views of each biome's ground, looking a little down to show the plants.
    shots.push_back({"ground_forest", forest, 0.4f, 0.0f, 0.0f, -0.3f});
    shots.push_back({"ground_plains", plains, -kPi * 0.5f, 0.0f, 0.0f, -0.3f});
    shots.push_back({"ground_arctic", arctic, 1.0f, 0.0f, 0.0f, -0.3f});
    shots.push_back({"ground_mountains", mountains, kPi * 0.5f, 0.0f, 0.0f, -0.3f});
    shots.push_back({"ground_desert", desert, 2.5f, 0.0f, 0.0f, -0.3f});
    shots.push_back({"ground_swamp", swamp, 0.8f, 0.0f, 0.0f, -0.3f});
    shots.push_back({"ground_jungle", jungle, 0.0f, 0.0f, 0.0f, -0.3f});
    shots.push_back({"ground_mushroom", mushroom, 2.0f, 0.0f, 0.0f, -0.3f});
    for (const Gallery& g : galleries)
        shots.push_back({g.name, DVec3{g.at.x, 0, g.at.z + galleryBack}, 0.0f, 0.0f, 2.0f, 0.16f});
    InputState idle;
    const char* only = std::getenv("RPG_SHOTS");  // optional comma-separated list of shot names
    for (const Shot& s : shots) {
        if (only && !std::strstr((std::string(",") + only + ",").c_str(), (std::string(",") + s.name + ",").c_str()))
            continue;
        Player& p = game.player();
        p.pos = s.at;
        p.yaw = s.yaw;
        p.pitch = s.pitch;
        stream(p.pos.x, p.pos.z);
        p.flying = s.flyAlt > 0;
        if (p.flying) p.pos.y = T.heightAt(p.pos.x, p.pos.z) + s.flyAlt;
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
        if (s.lift != 0) p.pos.y -= s.lift;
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

    // ---- Alchemy UI views (ui_*): stand by a wild plant, pick it, fill the satchel, brew. ----
    auto wantShot = [&](const char* name) {
        return !only || std::strstr((std::string(",") + only + ",").c_str(), (std::string(",") + name + ",").c_str());
    };
    if (wantShot("ui_pick") || wantShot("ui_pick_touch") || wantShot("ui_satchel") || wantShot("ui_potions") ||
        wantShot("ui_effects")) {
        auto capture = [&](const std::string& name, bool touch) {
            InputState in;
            in.touchMode = touch;
            game.update(0.016f, in);
            UiBatch ui;
            game.buildUi(ui, (float)W, (float)H);
            FrameInfo f = game.frame((float)W / H);
            f.ui = &ui;
            for (int i = 0; i < 4; ++i) {
                renderer.loadEverythingNextFrame();
                ctx.immediate([&](VkCommandBuffer cmd) { renderer.record(cmd, fb, {W, H}, f); });
            }
            ctx.immediate([&](VkCommandBuffer cmd) {
                renderer.record(cmd, fb, {W, H}, f);
                VkBufferImageCopy region{};
                region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
                region.imageExtent = {W, H, 1};
                vkCmdCopyImageToBuffer(cmd, color.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readback.buffer, 1, &region);
            });
            void* mapped;
            VK_CHECK(vkMapMemory(ctx.device, readback.memory, 0, VK_WHOLE_SIZE, 0, &mapped));
            std::string path = std::string(argv[2]) + "_" + name + ".ppm";
            FILE* out = std::fopen(path.c_str(), "wb");
            std::fprintf(out, "P6\n%u %u\n255\n", W, H);
            const uint8_t* px = (const uint8_t*)mapped;
            for (size_t i = 0; i < (size_t)W * H; ++i) std::fwrite(px + i * 4, 1, 3, out);
            std::fclose(out);
            vkUnmapMemory(ctx.device, readback.memory);
            LOGI("%s written", path.c_str());
        };
        // A wild flower in the Sunmeadows: stand 1.8 m from it and look at it.
        Player& p = game.player();
        p.flying = false;
        stream(plains.x, plains.z);
        Vegetation& veg = game.vegetation();
        int cx = (int)(plains.x / veg.cellSize()), cz = (int)(plains.z / veg.cellSize());
        const PlantSpot* spot = nullptr;
        double sx = 0, sz = 0;
        for (int r = 0; r < 3 && !spot; ++r)
            for (int dz = -r; dz <= r && !spot; ++dz)
                for (int dx = -r; dx <= r && !spot; ++dx) {
                    const PropCell& c = veg.cell(cx + dx, cz + dz);
                    for (const PlantSpot& ps : c.plants)
                        if (!ps.picked && plantDef(ps.plant).look.bloom != kBloomNone && plantDef(ps.plant).look.height > 0.4f) {
                            spot = &ps;
                            sx = veg.cellOriginX(cx + dx) + ps.pos[0];
                            sz = veg.cellOriginZ(cz + dz) + ps.pos[2];
                            break;
                        }
                }
        if (spot) {
            float sy = spot->pos[1], size = spot->size;
            p.pos = DVec3{sx, sy, sz + 1.8};
            p.yaw = 0;
            for (int i = 0; i < 4; ++i) game.update(0.05f, idle);
            float eye = (float)(p.pos.y + 1.7 - (sy + size * 0.5f));
            p.pitch = -std::atan2(eye, 1.8f);
            if (wantShot("ui_pick")) capture("ui_pick", false);
            if (wantShot("ui_pick_touch")) capture("ui_pick_touch", true);
            InputState pick;
            pick.interact = true;
            game.update(0.016f, pick);
        }
        // A satchel as after a few hours of gathering.
        Satchel& bag = game.satchel();
        const char* gathered[] = {"Bluebell", "Sun Poppy", "Cornflower", "Lavender", "Wild Strawberry", "Snowdrop",
                                  "Goatberry", "Toadstool", "Blowball", "Chanterelle", "Glimmer Moss", "Fire Thistle"};
        for (const char* n : gathered)
            for (uint32_t i = 0; i < kPlantCount; ++i)
                if (std::string(plantDef(i).name) == n) { bag.add(i, 3 + i % 5); bag.learn(i, 0); }
        std::vector<ActiveEffect> fx;
        for (uint32_t i = 0; i < kPlantCount; ++i)
            if (std::string(plantDef(i).name) == "Wild Strawberry") bag.eat(i, fx);
        auto id = [&](const char* n) { for (uint32_t i = 0; i < kPlantCount; ++i) if (std::string(plantDef(i).name) == n) return i; return 0u; };
        bag.add(id("Blowball"), 2); bag.add(id("Wild Strawberry"), 2); bag.add(id("Goatberry"), 2);
        bag.brew({id("Blowball"), id("Wild Strawberry")});        // swiftness
        bag.brew({id("Goatberry"), id("Wild Strawberry")});        // restore stamina + swiftness
        bag.brew({id("Toadstool"), id("Fire Thistle")});           // damage health + frenzy: a poison
        game.openMenu(true);
        InputState nav;
        nav.confirm = true;                 // put the first ingredient in the mortar
        game.update(0.016f, nav);
        nav = {};
        nav.navY = 1;
        game.update(0.016f, nav);
        game.update(0.016f, nav);
        nav = {};
        nav.confirm = true;                 // and the third
        game.update(0.016f, nav);
        if (wantShot("ui_satchel")) capture("ui_satchel", false);
        nav = {};
        nav.navX = 1;                       // potions tab
        game.update(0.016f, nav);
        if (wantShot("ui_potions")) capture("ui_potions", true);
        nav = {};
        nav.confirm = true;                 // drink the first potion
        game.update(0.016f, nav);
        nav = {};
        nav.back = true;
        game.update(0.016f, nav);
        p.pitch = 0.05f;
        if (wantShot("ui_effects")) capture("ui_effects", false);
        std::printf("save file:\n%s", game.saveState().c_str());
    }

    vkDestroyFramebuffer(ctx.device, fb, nullptr);
    ctx.destroyBuffer(readback);
    ctx.destroyImage(color);
    ctx.destroyImage(depth);
    renderer.destroy();
    ctx.destroy();
    return 0;
}
