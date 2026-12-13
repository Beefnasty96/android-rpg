#include "vegetation.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <tuple>

#include "alchemy.h"
#include "biome.h"
#include "noise.h"
#include "terrain.h"
#include "textures.h"

namespace rpg {

// ---------------------------------------------------------------------------------------
// Which species grow where
// ---------------------------------------------------------------------------------------
namespace {
constexpr int kCellSamples = 16;       // terrain samples per prop cell side
constexpr float kGridStep = 7.5f;      // candidate spacing in meters
constexpr size_t kMaxCachedCells = 260;

struct Weighted { PropType type; float weight; };
struct Flora { Weighted trees[10]; int count; };

// Each biome's mix of trees: its own five or six natives, plus a small share of the three
// species found everywhere (wayside oak, wanderer pine, dead snags).
Flora floraFor(Region r) {
    switch (r) {
        case kRegionPlains:
            return {{{kTreePoplar, 0.18f}, {kTreeBlossom, 0.13f}, {kTreeHawthorn, 0.19f}, {kTreeChestnut, 0.18f},
                     {kTreeGoldAsh, 0.14f}, {kTreeOak, 0.11f}, {kTreeWandererPine, 0.04f}, {kTreeSnag, 0.03f}}, 8};
        case kRegionArctic:
            return {{{kTreeFrostSpruce, 0.30f}, {kTreeKrummholz, 0.13f}, {kTreeLarch, 0.14f}, {kTreeWhitewood, 0.12f},
                     {kTreeIcebloom, 0.04f}, {kTreeJuniper, 0.13f}, {kTreeWandererPine, 0.08f}, {kTreeOak, 0.02f},
                     {kTreeSnag, 0.04f}}, 9};
        case kRegionMountains:
            return {{{kTreeCragPine, 0.24f}, {kTreeBristlecone, 0.11f}, {kTreeStoneCedar, 0.2f}, {kTreeRowan, 0.14f},
                     {kTreeEmberleaf, 0.06f}, {kTreeWandererPine, 0.12f}, {kTreeOak, 0.04f}, {kTreeSnag, 0.07f}}, 8};
        case kRegionDesert:
            return {{{kTreeColumnCactus, 0.28f}, {kTreeSpikecrown, 0.18f}, {kTreeDatePalm, 0.1f}, {kTreeJugtree, 0.08f},
                     {kTreeThornAcacia, 0.14f}, {kTreePaddleCactus, 0.16f}, {kTreeSnag, 0.04f}, {kTreeWandererPine, 0.01f},
                     {kTreeOak, 0.01f}}, 9};
        case kRegionSwamp:
            return {{{kTreeCypress, 0.24f}, {kTreeWillow, 0.16f}, {kTreeMangrove, 0.13f}, {kTreeMossOak, 0.16f},
                     {kTreeTupelo, 0.14f}, {kTreeSnag, 0.12f}, {kTreeOak, 0.03f}, {kTreeWandererPine, 0.02f}}, 8};
        case kRegionJungle:
            return {{{kTreeKapok, 0.26f}, {kTreeCoconutPalm, 0.12f}, {kTreeBanyan, 0.11f}, {kTreeFern, 0.17f},
                     {kTreeBamboo, 0.13f}, {kTreeFlameTree, 0.045f}, {kTreeOak, 0.05f}, {kTreeWandererPine, 0.02f},
                     {kTreeSnag, 0.02f}}, 9};
        case kRegionMushroom:
            return {{{kTreeParasol, 0.30f}, {kTreeShelfTower, 0.13f}, {kTreePuffball, 0.12f}, {kTreeMorel, 0.12f},
                     {kTreeInkcap, 0.12f}, {kTreeGlowcap, 0.13f}, {kTreeSnag, 0.06f}, {kTreeOak, 0.01f},
                     {kTreeWandererPine, 0.01f}}, 9};
        case kRegionForest:
        default:
            return {{{kTreeFir, 0.22f}, {kTreeMaple, 0.17f}, {kTreeBirch, 0.13f}, {kTreeBeech, 0.13f}, {kTreeElm, 0.1f},
                     {kTreeElder, 0.025f}, {kTreeOak, 0.09f}, {kTreeWandererPine, 0.07f}, {kTreeSnag, 0.04f}}, 9};
    }
}

// ---------------------------------------------------------------------------------------
// Pickable plants
// ---------------------------------------------------------------------------------------
constexpr float kPatchChance = 0.15f;   // chance per 7.5 m candidate of a patch of plants
constexpr uint32_t kMaxPlantsPerCell = 2600;
constexpr float kPlantDrawDistance = 140.0f;
// Plants are drawn larger than life (as games do) so they are easy to spot and pick.
constexpr float kPlantScale = 1.45f;

// Plants native to each region plus the ones that grow everywhere.
struct PlantChoice { uint32_t plant; float weight; };
const std::vector<PlantChoice>& plantsFor(Region r) {
    static std::vector<PlantChoice> lists[kRegionCount];
    static bool built = false;
    if (!built) {
        for (uint32_t reg = 1; reg < kRegionCount; ++reg)
            for (uint32_t i = 0; i < kPlantCount; ++i) {
                const PlantDef& p = plantDef(i);
                if (p.home == reg || p.home == kAnyRegion) lists[reg].push_back({i, p.weight});
            }
        built = true;
    }
    return lists[r < kRegionCount ? r : kRegionForest];
}

// How thickly plants grow in each region.
float plantDensity(Region r) {
    switch (r) {
        case kRegionDesert: return 0.45f;
        case kRegionArctic: return 0.7f;
        case kRegionMountains: return 0.8f;
        case kRegionJungle: case kRegionMushroom: case kRegionSwamp: return 1.25f;
        default: return 1.0f;
    }
}

// Stable id of a plant: its 7.5 m candidate spot and its place in the patch.
uint64_t plantKey(int gx, int gz, int k) { return (((uint64_t)(uint32_t)gx << 20 | (uint32_t)gz) << 3) | (uint32_t)k; }

bool isConifer(PropType t) {
    switch (t) {
        case kTreeWandererPine: case kTreeFir: case kTreeFrostSpruce: case kTreeLarch: case kTreeKrummholz:
        case kTreeJuniper: case kTreeCragPine: case kTreeBristlecone: case kTreeStoneCedar: return true;
        default: return false;
    }
}
bool isPalm(PropType t) { return t == kTreeCoconutPalm || t == kTreeDatePalm; }

void setTint(PropInstance& in, float r, float g, float b) {
    in.tint[0] = (uint8_t)std::clamp(r * 128.0f, 0.0f, 255.0f);
    in.tint[1] = (uint8_t)std::clamp(g * 128.0f, 0.0f, 255.0f);
    in.tint[2] = (uint8_t)std::clamp(b * 128.0f, 0.0f, 255.0f);
}

// Size and colour of one tree. v, sizeR: random 0..1; hue: small random shift; bright ~1.
void dressTree(PropInstance& in, PropType type, Region region, const Biome& b, float v, float sizeR, float hue,
               float bright) {
    in.scale = 0.75f + 0.5f * sizeR;
    float r = 1.0f + hue, g = 1.0f, bl = 1.0f - hue * 0.5f;
    switch (type) {
        case kTreeElder: in.scale = 0.8f + 0.4f * sizeR; break;
        case kTreeKrummholz: case kTreeJuniper: case kTreePaddleCactus: in.scale = 0.6f + 0.8f * sizeR; break;
        case kTreeMaple:  // a hint of autumn in the Elderwood
            if (v < 0.08f) { r = 1.9f; g = 1.0f; bl = 0.45f; }
            else if (v < 0.12f) { r = 2.0f; g = 0.62f; bl = 0.45f; }
            else if (v < 0.2f) { r = 1.25f; g = 1.12f; bl = 0.75f; }
            break;
        case kTreeBlossom:
            in.scale = 0.8f + 0.4f * sizeR;
            if (v < 0.45f) { r = 1.0f; g = 1.22f; bl = 1.18f; }      // white
            else if (v < 0.6f) { r = 1.08f; g = 0.82f; bl = 1.02f; }  // deep pink
            break;
        case kTreeGoldAsh: if (v < 0.3f) { r = 1.2f; g = 1.0f; bl = 0.8f; } break;
        case kTreeLarch: if (v < 0.3f) { r = 0.7f; g = 1.0f; bl = 1.0f; } break;  // still green
        case kTreeEmberleaf: if (v < 0.45f) { r = 0.95f; g = 0.55f; bl = 0.9f; } break;  // crimson
        case kTreeFlameTree: if (v < 0.35f) { r = 1.0f; g = 1.6f; bl = 1.0f; } break;    // golden
        case kTreeParasol:
            // Caps from violet through magenta to teal and the odd orange; a few true giants.
            in.scale = 0.55f + 0.9f * sizeR + (v > 0.92f ? 0.9f : 0.0f);
            if (v < 0.55f) { r = 1.0f; g = 0.9f; bl = 1.1f; }
            else if (v < 0.78f) { r = 1.35f; g = 0.75f; bl = 1.0f; }
            else if (v < 0.94f) { r = 0.45f; g = 1.45f; bl = 1.3f; }
            else { r = 1.7f; g = 1.0f; bl = 0.55f; }
            break;
        case kTreeShelfTower: if (v < 0.4f) { r = 1.2f; g = 0.8f; bl = 0.75f; } break;
        case kTreeGlowcap:
            if (v < 0.35f) { r = 0.8f; g = 0.85f; bl = 1.35f; }      // blue
            else if (v < 0.6f) { r = 1.05f; g = 1.25f; bl = 0.6f; }  // green-gold
            break;
        case kTreeMorel: case kTreeInkcap: case kTreePuffball: in.scale = 0.7f + 0.6f * sizeR; break;
        default: break;
    }
    // The everywhere-species take on a little of the local colour.
    if (type == kTreeOak || type == kTreeWandererPine) {
        switch (region) {
            case kRegionJungle: r *= 0.75f; g *= 1.0f; bl *= 0.65f; break;
            case kRegionSwamp: bl *= 0.65f; break;
            case kRegionDesert: r *= 1.2f; bl *= 0.7f; in.scale *= 0.8f; break;
            case kRegionMushroom: r *= 1.15f; g *= 0.85f; bl *= 1.2f; break;
            default: break;
        }
    }
    if (isConifer(type) && b.snow > 0.3f) { r = 1.25f; g = 1.25f; bl = 1.35f; }  // frosted
    if (type != kTreeKrummholz && type != kTreeJuniper && type != kTreePaddleCactus)
        in.scale *= 0.85f + 0.25f * std::max(b.forest, 0.4f);
    setTint(in, r * bright, g * bright, bl * bright);
    in.extra[0] = propInfo(type).wind;
}
}  // namespace

void Vegetation::init(const Terrain* terrain) {
    terrain_ = terrain;
    cache_.clear();
    cellSize_ = kCellSamples * terrain->spacing();
    cellsX_ = (int)std::lround(terrain->sizeX() / cellSize_);
    cellsZ_ = (int)std::lround(terrain->sizeZ() / cellSize_);
    perSide_ = (int)std::ceil(cellSize_ / kGridStep);
    gridStep_ = cellSize_ / perSide_;
    // At most one tree-or-bush per candidate, plus rocks (capped at a quarter).
    maxPerCell_ = (uint32_t)(perSide_ * perSide_ + perSide_ * perSide_ / 4) + kMaxPlantsPerCell;
}

double Vegetation::cellOriginX(int cx) const { return cx * (double)cellSize_; }
double Vegetation::cellOriginZ(int cz) const { return cz * (double)cellSize_; }

bool Vegetation::cellReady(int cx, int cz) const {
    return terrain_->isLoaded(cellOriginX(cx) + cellSize_ * 0.5, cellOriginZ(cz) + cellSize_ * 0.5);
}

const PropCell& Vegetation::cell(int cx, int cz) {
    int key = cz * cellsX_ + cx;
    auto it = cache_.find(key);
    if (it == cache_.end()) {
        if (!cellReady(cx, cz)) {
            static PropCell empty;
            return empty;
        }
        if (cache_.size() >= kMaxCachedCells) evict();
        PropCell c;
        c.cx = cx;
        c.cz = cz;
        c.version = cellVersion(cx, cz);
        generate(c);
        it = cache_.emplace(key, std::move(c)).first;
    }
    it->second.lastUse = ++useCounter_;
    return it->second;
}

void Vegetation::evict() {
    // Drop the least recently used quarter of the cache.
    std::vector<std::pair<uint64_t, int>> order;
    order.reserve(cache_.size());
    for (auto& kv : cache_) order.push_back({kv.second.lastUse, kv.first});
    std::sort(order.begin(), order.end());
    for (size_t i = 0; i < order.size() / 4; ++i) cache_.erase(order[i].second);
}

void Vegetation::generate(PropCell& c) const {
    const Terrain& t = *terrain_;
    // Placement works in cell-relative floats; terrain queries add the cell's world corner.
    const double wox = cellOriginX(c.cx), woz = cellOriginZ(c.cz);
    const float ox = 0, oz = 0;
    const float maxX = (float)(t.sizeX() - wox), maxZ = (float)(t.sizeZ() - woz);
    auto heightAt = [&](float x, float z) { return t.heightAt(wox + x, woz + z); };
    float subSize = cellSize_ / kPropSubBlocks;

    struct Placed { PropInstance inst; uint32_t bucket; };
    std::vector<Placed> placed;
    placed.reserve(1024);
    uint32_t rocks = 0, rockCap = (uint32_t)(perSide_ * perSide_ / 4);
    float minY = 1e9f, maxY = -1e9f;
    auto height = [](uint32_t type) { return propInfo(type).height * 1.2f; };  // models vary in height

    // Test showcases touching this cell: their area is cleared, then their props planted.
    std::vector<const Showcase*> shows;
    for (const Showcase& s : showcases_)
        if (s.x + s.clear > wox && s.x - s.clear < wox + cellSize_ && s.z + s.clear > woz &&
            s.z - s.clear < woz + cellSize_)
            shows.push_back(&s);
    auto inShowcase = [&](float x, float z) {
        for (const Showcase* s : shows) {
            double dx = wox + x - s->x, dz = woz + z - s->z;
            if (dx * dx + dz * dz < (double)s->clear * s->clear) return true;
        }
        return false;
    };

    // A patch of one plant species around a candidate spot: a few to several plants within a
    // few metres. Each species grows in loose drifts, so you find fields of one flower.
    uint32_t plantCount = 0;
    auto plantPatch = [&](int gx, int gz, float x, float z, Region region, const Biome& b, float slope, bool shoreOnly) {
        if (plantCount >= kMaxPlantsPerCell || slope > 0.5f) return;
        double wx = wox + x, wz = woz + z;
        if (t.inClearing(wx, wz) || t.roadEdgeDistance(wx, wz) < 2.5f) return;
        // Look the biome up a little way off so borders blend, as trees do.
        Region home = region;
        double jx = wx + (hash01(gx, gz, 41u) - 0.5f) * 140.0f, jz = wz + (hash01(gx, gz, 42u) - 0.5f) * 140.0f;
        if (t.isLoaded(jx, jz)) {
            Region r = (Region)t.regionAt(jx, jz);
            if (r != kRegionOcean) home = r;
        }
        const std::vector<PlantChoice>& list = plantsFor(home);
        float shade = smoothstepf(0.04f, 0.35f, b.trees);
        float rocky = smoothstepf(0.08f, 0.3f, slope) + b.rocky;
        // Wet plants want water within ~12 m.
        bool nearWater = shoreOnly;
        for (int k = 0; k < 4 && !nearWater; ++k) {
            double a = k * kPi * 0.5 + 0.4;
            double px = wx + std::cos(a) * 12.0, pz = wz + std::sin(a) * 12.0;
            if (t.isLoaded(px, pz) && t.waterAt(px, pz) > t.heightAt(px, pz) - 0.3f) nearWater = true;
        }
        float w[kPlantCount], total = 0;
        for (size_t k = 0; k < list.size(); ++k) {
            const PlantDef& p = plantDef(list[k].plant);
            float grove = valueNoise((float)wx * 0.011f + list[k].plant * 13.7f, (float)wz * 0.011f + list[k].plant * 7.9f,
                                     2000u + list[k].plant);
            float wk = list[k].weight * (0.1f + 2.0f * smoothstepf(0.35f, 0.75f, grove));
            switch (p.habitat) {
                case kHabShade: wk *= 0.15f + 1.7f * shade; break;
                case kHabOpen: wk *= 1.2f - 1.0f * shade; break;
                case kHabWet: wk *= nearWater ? 5.0f : 0.08f; break;
                case kHabRocky: wk *= 0.25f + 2.5f * rocky; break;
                default: break;
            }
            if (shoreOnly && p.habitat != kHabWet) wk = 0;
            w[k] = wk;
            total += wk;
        }
        if (total <= 0) return;
        float pick = hash01(gx, gz, 43u) * total;
        size_t k = 0;
        while (k < list.size() - 1 && pick >= w[k]) pick -= w[k++];
        uint32_t plant = list[k].plant;
        const PlantDef& def = plantDef(plant);
        PropType type = (PropType)(kPlantFirst + plant);
        int n = 1 + (int)(hash01(gx, gz, 44u) * (def.weight < 0.3f ? 2.0f : 5.0f));
        float spread = def.look.height > 1.0f ? 3.2f : 2.4f;
        for (int m = 0; m < n && plantCount < kMaxPlantsPerCell; ++m) {
            float a = hash01(gx, gz, 50u + m) * 2 * kPi, r = (m == 0 ? 0.0f : 0.5f + spread * hash01(gx, gz, 60u + m));
            float px = x + std::cos(a) * r, pz = z + std::sin(a) * r;
            if (px < 0 || pz < 0 || px >= cellSize_ || pz >= cellSize_ || px > maxX - 1 || pz > maxZ - 1) continue;
            float ph = heightAt(px, pz);
            float pw = t.waterAt(wox + px, woz + pz);
            if (pw > ph - 0.02f) continue;  // no plants under water
            if (!shows.empty() && inShowcase(px, pz)) continue;
            uint64_t key = plantKey(gx, gz, m);
            bool picked = picked_.count(key) != 0;
            PropInstance in{};
            in.pos[0] = px; in.pos[1] = ph - 0.04f; in.pos[2] = pz;
            in.rotation = hash01(gx, gz, 70u + m) * 2 * kPi;
            in.scale = kPlantScale * (0.8f + 0.4f * hash01(gx, gz, 80u + m));
            float br = 0.9f + 0.2f * hash01(gx, gz, 90u + m);
            setTint(in, br, br, br);
            in.extra[0] = propInfo(type).wind;
            in.extra[1] = (uint8_t)(kPlantDrawDistance / 16.0f);
            uint32_t variant = std::min(2u, (uint32_t)(hash01(gx, gz, 100u + m) * 3)) + (picked ? kPickedVariant : 0);
            in.extra[2] = (uint8_t)variant;
            int sx = std::clamp((int)(px / subSize), 0, kPropSubBlocks - 1);
            int sz = std::clamp((int)(pz / subSize), 0, kPropSubBlocks - 1);
            placed.push_back({in, propBucket((uint32_t)type, (uint32_t)(sz * kPropSubBlocks + sx), variant)});
            float size = def.look.height * in.scale;
            minY = std::min(minY, in.pos[1] - 1.0f);
            maxY = std::max(maxY, in.pos[1] + size * 1.3f);
            c.plants.push_back({{px, in.pos[1], pz}, size, plant, key, picked});
            ++plantCount;
        }
    };

    for (int j = 0; j < perSide_; ++j)
        for (int i = 0; i < perSide_; ++i) {
            int gx = c.cx * perSide_ + i, gz = c.cz * perSide_ + j;
            float x = ox + (i + 0.1f + 0.8f * hash01(gx, gz, 1u)) * gridStep_;
            float z = oz + (j + 0.1f + 0.8f * hash01(gx, gz, 2u)) * gridStep_;
            if (x > maxX - 1 || z > maxZ - 1) continue;
            if (!shows.empty() && inShowcase(x, z)) continue;
            float h = heightAt(x, z);
            float water = t.waterAt(wox + x, woz + z);
            bool shore = water > h - 0.4f;  // in or at the edge of water
            if (shore && water > h - 0.02f) continue;  // under water
            float slope = t.slopeAt(wox + x, woz + z);
            float sand = t.sandAt(wox + x, woz + z);
            Region region = (Region)t.regionAt(wox + x, woz + z);
            if (region == kRegionOcean) continue;
            if (shore) {
                // The water's edge: only water-loving plants grow here.
                if (hash01(gx, gz, 40u) < kPatchChance * 2.5f) {
                    Biome b = biomeAt((float)(wox + x), (float)(woz + z), slope, sand, h, region);
                    plantPatch(gx, gz, x, z, region, b, slope, true);
                }
                continue;
            }
            Biome b = biomeAt((float)(wox + x), (float)(woz + z), slope, sand, h, region);

            // Roads and settlement spots stay open: nothing grows on a road or within a few
            // metres of it, and the clearings where towns and villages will stand are bare.
            float roadEdge = t.roadEdgeDistance(wox + x, woz + z);
            bool clearing = t.inClearing(wox + x, woz + z);
            bool keepOpen = clearing || roadEdge < 3.0f;

            float rTree = hash01(gx, gz, 3u);
            float treeDensity = keepOpen ? 0.0f : b.trees;
            float bushDensity = keepOpen ? 0.0f : b.bushes * (1 - sand * 0.7f) * (1 - smoothstepf(0.25f, 0.4f, slope)) *
                                (1 - b.snow * 0.6f);

            PropInstance in{};
            in.rotation = hash01(gx, gz, 4u) * 2 * kPi;
            int type = -1;
            float bright = 0.85f + 0.3f * hash01(gx, gz, 9u);
            float v = hash01(gx, gz, 7u);
            float hueShift = (hash01(gx, gz, 8u) - 0.5f) * 0.25f;
            float sizeR = hash01(gx, gz, 6u);
            if (rTree < treeDensity) {
                // Pick a species from the local mix. Each species grows in loose groves (its
                // weight rises and falls with its own noise), so neighbours tend to match.
                // The biome is looked up a little way off, so borders blend instead of
                // switching species in a hard line.
                double jx = wox + x + (hash01(gx, gz, 20u) - 0.5f) * 240.0f;
                double jz = woz + z + (hash01(gx, gz, 21u) - 0.5f) * 240.0f;
                Region home = region;
                if (t.isLoaded(jx, jz)) {
                    Region r = (Region)t.regionAt(jx, jz);
                    if (r != kRegionOcean) home = r;
                }
                Flora flora = floraFor(home);
                float alt = smoothstepf(1300.0f, 1800.0f, h);  // near the tree line: conifers
                float beach = smoothstepf(0.05f, 0.45f, sand);
                float w[10], total = 0;
                for (int k = 0; k < flora.count; ++k) {
                    PropType pt = flora.trees[k].type;
                    float grove = valueNoise((float)(wox + x) * 0.0055f + pt * 37.1f, (float)(woz + z) * 0.0055f + pt * 11.3f,
                                             900u + pt);
                    float wk = flora.trees[k].weight * (0.08f + 1.9f * smoothstepf(0.3f, 0.72f, grove));
                    wk *= isConifer(pt) ? 1.0f + 3.0f * alt : 1.0f - 0.85f * alt;
                    wk *= isPalm(pt) ? 1.0f + 5.0f * beach : isConifer(pt) ? 1.0f + beach : 1.0f - 0.6f * beach;
                    w[k] = wk;
                    total += wk;
                }
                float pick = hash01(gx, gz, 5u) * total;
                int k = 0;
                while (k < flora.count - 1 && pick >= w[k]) pick -= w[k++];
                type = flora.trees[k].type;
                dressTree(in, (PropType)type, home, b, v, sizeR, hueShift, bright);
            } else if (rTree < treeDensity + bushDensity) {
                type = kPropBush;
                in.scale = 0.6f + 0.8f * sizeR;
                float br = 0.8f + 0.4f * hash01(gx, gz, 9u);
                float r = 0.95f + 0.2f * b.dry, g = 1.0f, bl = 0.92f;
                switch (region) {
                    case kRegionDesert: r = 1.25f; g = 0.82f; bl = 0.5f; in.scale *= 0.7f; br *= 0.8f; break;  // dry scrub
                    case kRegionArctic: r = 0.95f; g = 1.0f; bl = 0.95f; in.scale *= 0.7f; break;
                    case kRegionMountains: r = 1.1f; g = 0.95f; bl = 0.7f; in.scale *= 0.7f; break;
                    case kRegionMushroom: r = 1.25f; g = 0.75f; bl = 1.35f; break;  // fungal clumps
                    case kRegionJungle: r = 0.68f; g = 0.92f; bl = 0.58f; in.scale *= 1.3f; break;
                    case kRegionSwamp: r = 0.9f; g = 1.0f; bl = 0.6f; break;
                    default: break;
                }
                setTint(in, r * br, g * br, bl * br);
                in.extra[0] = 255;
            }
            if (type >= 0) {
                in.pos[0] = x; in.pos[1] = h - 0.15f; in.pos[2] = z;
                in.extra[1] = (uint8_t)(drawDistance((PropType)type) / 16.0f);
                int sx = std::min(kPropSubBlocks - 1, (int)((x - ox) / subSize));
                int sz = std::min(kPropSubBlocks - 1, (int)((z - oz) / subSize));
                uint32_t variant = std::min(kPropVariants - 1, (uint32_t)(hash01(gx, gz, 30u) * kPropVariants));
                in.extra[2] = (uint8_t)variant;
                placed.push_back({in, propBucket((uint32_t)type, (uint32_t)(sz * kPropSubBlocks + sx), variant)});
                minY = std::min(minY, in.pos[1] - 1.0f);
                maxY = std::max(maxY, in.pos[1] + height(type) * in.scale);
                float trunk = propInfo(type).trunk * kVariantWidth[variant];
                if (trunk > 0) c.colliders.insert(c.colliders.end(), {x, z, trunk * in.scale});
            }

            // Rocks, independent of plants: scattered pebbles to boulders, many on steep ground.
            float rockDensity = 0.004f + 0.07f * smoothstepf(0.12f, 0.32f, slope) + 0.012f * b.dirt +
                                b.rocks + 0.02f * b.snow;
            if (clearing) rockDensity *= 0.15f;
            if (roadEdge < 4.0f) rockDensity = 0.0f;  // rocks are jittered up to ~2 m
            if (rocks < rockCap && hash01(gx, gz, 10u) < rockDensity) {
                PropInstance r{};
                float big = smoothstepf(0.12f, 0.35f, slope);
                r.scale = (0.35f + 1.0f * hash01(gx, gz, 11u)) * (1.0f + 1.8f * big * hash01(gx, gz, 12u));
                r.rotation = hash01(gx, gz, 13u) * 2 * kPi;
                float rx = x + (hash01(gx, gz, 14u) - 0.5f) * gridStep_ * 0.6f;
                float rz = z + (hash01(gx, gz, 15u) - 0.5f) * gridStep_ * 0.6f;
                rx = std::min(rx, maxX - 1);
                rz = std::min(rz, maxZ - 1);
                r.pos[0] = rx; r.pos[1] = heightAt(rx, rz) - 0.2f * r.scale; r.pos[2] = rz;
                float shade = 0.85f + 0.3f * hash01(gx, gz, 16u);
                r.tint[0] = r.tint[1] = r.tint[2] = (uint8_t)(shade * 128);
                r.extra[0] = 0;
                r.extra[1] = (uint8_t)(drawDistance(kPropRock) / 16.0f);
                int sx = std::clamp((int)((rx - ox) / subSize), 0, kPropSubBlocks - 1);
                int sz = std::clamp((int)((rz - oz) / subSize), 0, kPropSubBlocks - 1);
                uint32_t rv = std::min(kPropVariants - 1, (uint32_t)(hash01(gx, gz, 31u) * kPropVariants));
                r.extra[2] = (uint8_t)rv;
                placed.push_back({r, propBucket(kPropRock, (uint32_t)(sz * kPropSubBlocks + sx), rv)});
                minY = std::min(minY, r.pos[1] - 1.0f);
                maxY = std::max(maxY, r.pos[1] + height(kPropRock) * r.scale);
                if (r.scale > 0.8f) c.colliders.insert(c.colliders.end(), {rx, rz, 0.95f * r.scale});
                ++rocks;
            }

            // Pickable plants, in patches.
            if (hash01(gx, gz, 40u) < kPatchChance * plantDensity(region) * (1.0f - 0.7f * b.snow))
                plantPatch(gx, gz, x, z, region, b, slope, false);
        }

    for (const Showcase* s : shows)
        for (size_t k = 0; k < s->models.size(); ++k) {
            float x = (float)(s->x + (k - (s->models.size() - 1) * 0.5) * s->spacing - wox);
            float z = (float)(s->z - woz);
            if (x < 0 || z < 0 || x >= cellSize_ || z >= cellSize_ || x > maxX - 1 || z > maxZ - 1) continue;
            PropType type = (PropType)propTypeOfModel(s->models[k]);
            PropInstance in{};
            in.pos[0] = x; in.pos[1] = heightAt(x, z) - (isPlantType(type) ? 0.04f : 0.15f); in.pos[2] = z;
            in.rotation = 0.5f;
            in.scale = isPlantType(type) ? kPlantScale : 1.0f;
            setTint(in, 1, 1, 1);
            in.extra[0] = propInfo(type).wind;
            in.extra[1] = (uint8_t)(drawDistance(type) / 16.0f);
            in.extra[2] = (uint8_t)(s->models[k] % kPropVariants);
            int sx = std::clamp((int)(x / subSize), 0, kPropSubBlocks - 1);
            int sz = std::clamp((int)(z / subSize), 0, kPropSubBlocks - 1);
            placed.push_back({in, propBucket(type, (uint32_t)(sz * kPropSubBlocks + sx), s->models[k] % kPropVariants)});
            minY = std::min(minY, in.pos[1] - 1.0f);
            maxY = std::max(maxY, in.pos[1] + height(type) * in.scale);
        }

    // Counting sort into (type, sub-block) buckets.
    const uint32_t nb = kPropModelCount * kPropSubBlockCount;
    std::fill(std::begin(c.ranges), std::end(c.ranges), 0u);
    for (const Placed& p : placed) c.ranges[p.bucket + 1]++;
    for (uint32_t i = 0; i < nb; ++i) c.ranges[i + 1] += c.ranges[i];
    c.instances.resize(placed.size());
    std::vector<uint32_t> cursor(c.ranges, c.ranges + nb);
    for (const Placed& p : placed) c.instances[cursor[p.bucket]++] = p.inst;

    if (placed.empty()) { minY = 0; maxY = 0; }
    c.boundsMin = Vec3{ox - 6, minY, oz - 6};
    c.boundsMax = Vec3{ox + cellSize_ + 6, maxY, oz + cellSize_ + 6};
}

uint32_t Vegetation::cellVersion(int cx, int cz) const {
    auto it = versions_.find(cz * cellsX_ + cx);
    return it == versions_.end() ? 0u : it->second;
}

void Vegetation::touchCell(uint64_t key) {
    int gx = (int)(key >> 23), gz = (int)((key >> 3) & 0xFFFFF);
    int cx = gx / perSide_, cz = gz / perSide_;
    int ck = cz * cellsX_ + cx;
    versions_[ck]++;
    cache_.erase(ck);  // made again, with the plant's new look, next time it is asked for
}

void Vegetation::pick(uint64_t key, double now) {
    picked_[key] = now;
    touchCell(key);
}

void Vegetation::regrow(double now, double regrowSeconds) {
    for (auto it = picked_.begin(); it != picked_.end();) {
        if (now - it->second >= regrowSeconds) {
            uint64_t key = it->first;
            it = picked_.erase(it);
            touchCell(key);
        } else {
            ++it;
        }
    }
}

void Vegetation::setPickedPlants(const std::unordered_map<uint64_t, double>& p) {
    for (auto& kv : picked_) touchCell(kv.first);
    picked_ = p;
    for (auto& kv : picked_) touchCell(kv.first);
}

bool Vegetation::findPlant(const DVec3& eye, const Vec3& dir, float reach, PlantHit& out) {
    if (!terrain_) return false;
    int cx0 = (int)std::floor((eye.x - reach) / cellSize_), cx1 = (int)std::floor((eye.x + reach) / cellSize_);
    int cz0 = (int)std::floor((eye.z - reach) / cellSize_), cz1 = (int)std::floor((eye.z + reach) / cellSize_);
    float best = 1.0f;
    bool found = false;
    for (int cz = cz0; cz <= cz1; ++cz)
        for (int cx = cx0; cx <= cx1; ++cx) {
            if (cx < 0 || cz < 0 || cx >= cellsX_ || cz >= cellsZ_ || !cellReady(cx, cz)) continue;
            const PropCell& c = cell(cx, cz);
            const double ox = cellOriginX(cx), oz = cellOriginZ(cz);
            for (const PlantSpot& p : c.plants) {
                if (p.picked) continue;
                float vx = (float)(ox + p.pos[0] - eye.x), vz = (float)(oz + p.pos[2] - eye.z);
                if (vx * vx + vz * vz > reach * reach) continue;
                float vy = (float)(p.pos[1] + p.size * 0.5f - eye.y);
                float along = vx * dir.x + vy * dir.y + vz * dir.z;
                if (along < 0.2f) continue;
                float ex = vx - dir.x * along, ey = vy - dir.y * along, ez = vz - dir.z * along;
                float d = std::sqrt(ex * ex + ey * ey + ez * ez);
                // Generous: anything roughly under the crosshair counts, closer plants win ties.
                float score = d / (0.35f + p.size * 0.45f) + along * 0.02f;
                if (score < best) {
                    best = score;
                    out = {p.plant, p.key, DVec3{ox + p.pos[0], (double)p.pos[1], oz + p.pos[2]}};
                    found = true;
                }
            }
        }
    return found;
}

void Vegetation::addShowcase(double x, double z, const std::vector<uint32_t>& models, float spacing,
                             float clearRadius) {
    showcases_.push_back({x, z, models, spacing, clearRadius});
}

void Vegetation::collide(double& wx, double& wz, float radius) {
    if (!terrain_) return;
    int cx = (int)std::floor(wx / cellSize_);
    int cz = (int)std::floor(wz / cellSize_);
    float lx = (float)(wx - cellOriginX(cx)), lz = (float)(wz - cellOriginZ(cz));
    const float margin = 4.0f;  // biggest collider + walker radius
    for (int dz = -1; dz <= 1; ++dz)
        for (int dx = -1; dx <= 1; ++dx) {
            if (dx < 0 && lx > margin) continue;
            if (dx > 0 && lx < cellSize_ - margin) continue;
            if (dz < 0 && lz > margin) continue;
            if (dz > 0 && lz < cellSize_ - margin) continue;
            int nx = cx + dx, nz = cz + dz;
            if (nx < 0 || nz < 0 || nx >= cellsX_ || nz >= cellsZ_) continue;
            const PropCell& c = cell(nx, nz);
            // Work in this cell's local frame.
            const double cox = cellOriginX(nx), coz = cellOriginZ(nz);
            float x = (float)(wx - cox), z = (float)(wz - coz);
            bool moved = false;
            for (size_t i = 0; i < c.colliders.size(); i += 3) {
                float ex = x - c.colliders[i], ez = z - c.colliders[i + 1];
                float r = c.colliders[i + 2] + radius;
                float d2 = ex * ex + ez * ez;
                if (d2 >= r * r) continue;
                float d = std::sqrt(d2);
                if (d < 1e-4f) { ex = 1; ez = 0; d = 1; }
                x = c.colliders[i] + ex / d * r;
                z = c.colliders[i + 1] + ez / d * r;
                moved = true;
            }
            if (moved) {
                wx = cox + x;
                wz = coz + z;
            }
        }
}

}  // namespace rpg
