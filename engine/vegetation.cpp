#include "vegetation.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <tuple>

#include "biome.h"
#include "noise.h"
#include "terrain.h"
#include "textures.h"

namespace rpg {

// ---------------------------------------------------------------------------------------
// Mesh library
// ---------------------------------------------------------------------------------------
namespace {

struct RGB { float r, g, b; };  // sRGB 0..1

// Collects triangles for one part of a mesh, then computes normals and appends them.
class Part {
public:
    Part(RGB color, uint32_t layer) : color_(color), layer_(layer) {}
    void tri(Vec3 a, Vec3 b, Vec3 c, float aoA, float aoB, float aoC) {
        p_.push_back(a); p_.push_back(b); p_.push_back(c);
        ao_.push_back(aoA); ao_.push_back(aoB); ao_.push_back(aoC);
    }
    void tri(Vec3 a, Vec3 b, Vec3 c, float ao = 1) { tri(a, b, c, ao, ao, ao); }
    // smooth: average normals of corners at the same position. radialCenter: if set,
    // bend normals away from that point (soft, rounded lighting for foliage).
    void emit(PropMesh& m, bool smooth, const Vec3* radialCenter = nullptr, float radialMix = 0.6f) const {
        std::vector<Vec3> fn(p_.size());
        for (size_t i = 0; i < p_.size(); i += 3) {
            Vec3 n = normalize(cross(p_[i + 1] - p_[i], p_[i + 2] - p_[i]));
            fn[i] = fn[i + 1] = fn[i + 2] = n;
        }
        if (smooth) {
            std::map<std::tuple<int, int, int>, Vec3> acc;
            auto key = [](const Vec3& v) {
                return std::make_tuple((int)std::lround(v.x * 1000), (int)std::lround(v.y * 1000),
                                       (int)std::lround(v.z * 1000));
            };
            for (size_t i = 0; i < p_.size(); ++i) acc[key(p_[i])] += fn[i];
            for (size_t i = 0; i < p_.size(); ++i) fn[i] = normalize(acc[key(p_[i])]);
        }
        for (size_t i = 0; i < p_.size(); ++i) {
            Vec3 n = fn[i];
            if (radialCenter) {
                Vec3 r = normalize(p_[i] - *radialCenter);
                n = normalize(n * (1 - radialMix) + r * radialMix);
            }
            PropVertex v;
            v.pos[0] = p_[i].x; v.pos[1] = p_[i].y; v.pos[2] = p_[i].z;
            v.normal[0] = (int8_t)std::lround(n.x * 127);
            v.normal[1] = (int8_t)std::lround(n.y * 127);
            v.normal[2] = (int8_t)std::lround(n.z * 127);
            v.normal[3] = (int8_t)std::lround(std::clamp(ao_[i], 0.0f, 1.0f) * 127);
            v.color[0] = (uint8_t)std::lround(color_.r * 255);
            v.color[1] = (uint8_t)std::lround(color_.g * 255);
            v.color[2] = (uint8_t)std::lround(color_.b * 255);
            v.color[3] = (uint8_t)layer_;
            m.indices.push_back((uint16_t)m.vertices.size());
            m.vertices.push_back(v);
        }
    }

private:
    RGB color_;
    uint32_t layer_;
    std::vector<Vec3> p_;
    std::vector<float> ao_;
};

// Tapered cylinder from y0 to y1, optionally leaning.
void addTrunk(Part& part, int sides, float y0, float y1, float r0, float r1, Vec3 lean = {}) {
    for (int i = 0; i < sides; ++i) {
        float a0 = i * 2 * kPi / sides, a1 = (i + 1) * 2 * kPi / sides;
        Vec3 b0{std::cos(a0) * r0, y0, std::sin(a0) * r0}, b1{std::cos(a1) * r0, y0, std::sin(a1) * r0};
        Vec3 t0 = Vec3{std::cos(a0) * r1, y1, std::sin(a0) * r1} + lean;
        Vec3 t1 = Vec3{std::cos(a1) * r1, y1, std::sin(a1) * r1} + lean;
        part.tri(b0, t1, b1, 0.55f, 0.9f, 0.55f);
        part.tri(b0, t0, t1, 0.55f, 0.9f, 0.9f);
    }
}

// A drooping, slightly ragged cone of needles (one tier of a pine).
void addTier(Part& part, int sides, float yBase, float height, float radius, float droop,
             uint32_t seed, float aoBase) {
    Vec3 apex{0, yBase + height, 0};
    Vec3 under{0, yBase + height * 0.18f, 0};
    std::vector<Vec3> ring(sides);
    for (int i = 0; i < sides; ++i) {
        float a = (i + 0.5f * hash01(i, 0, seed)) * 2 * kPi / sides;
        float r = radius * (0.82f + 0.36f * hash01(i, 1, seed));
        ring[i] = {std::cos(a) * r, yBase - droop * (0.7f + 0.6f * hash01(i, 2, seed)), std::sin(a) * r};
    }
    for (int i = 0; i < sides; ++i) {
        const Vec3& a = ring[i];
        const Vec3& b = ring[(i + 1) % sides];
        part.tri(a, apex, b, aoBase, 1.0f, aoBase);
        part.tri(a, b, under, aoBase * 0.7f, aoBase * 0.7f, aoBase * 0.35f);  // dark underside
    }
}

// Icosphere (subdiv 0 = 20 faces, 1 = 80), lumpy, scaled per axis.
void addBlob(Part& part, int subdiv, Vec3 center, Vec3 radius, float lump, uint32_t seed,
             float aoBottom, float aoTop) {
    const float t = (1.0f + std::sqrt(5.0f)) / 2.0f;
    std::vector<Vec3> v = {{-1, t, 0}, {1, t, 0}, {-1, -t, 0}, {1, -t, 0}, {0, -1, t}, {0, 1, t},
                           {0, -1, -t}, {0, 1, -t}, {t, 0, -1}, {t, 0, 1}, {-t, 0, -1}, {-t, 0, 1}};
    for (auto& p : v) p = normalize(p);
    std::vector<std::array<int, 3>> f = {
        {0, 11, 5}, {0, 5, 1}, {0, 1, 7}, {0, 7, 10}, {0, 10, 11}, {1, 5, 9}, {5, 11, 4},
        {11, 10, 2}, {10, 7, 6}, {7, 1, 8}, {3, 9, 4}, {3, 4, 2}, {3, 2, 6}, {3, 6, 8},
        {3, 8, 9}, {4, 9, 5}, {2, 4, 11}, {6, 2, 10}, {8, 6, 7}, {9, 8, 1}};
    for (int s = 0; s < subdiv; ++s) {
        std::map<std::pair<int, int>, int> mid;
        auto midpoint = [&](int a, int b) {
            auto k = std::make_pair(std::min(a, b), std::max(a, b));
            auto it = mid.find(k);
            if (it != mid.end()) return it->second;
            v.push_back(normalize((v[a] + v[b]) * 0.5f));
            return mid[k] = (int)v.size() - 1;
        };
        std::vector<std::array<int, 3>> nf;
        for (auto& tri : f) {
            int a = midpoint(tri[0], tri[1]), b = midpoint(tri[1], tri[2]), c = midpoint(tri[2], tri[0]);
            nf.push_back({tri[0], a, c});
            nf.push_back({tri[1], b, a});
            nf.push_back({tri[2], c, b});
            nf.push_back({a, b, c});
        }
        f.swap(nf);
    }
    std::vector<Vec3> p(v.size());
    std::vector<float> ao(v.size());
    for (size_t i = 0; i < v.size(); ++i) {
        float k = 1.0f + lump * (valueNoise(v[i].x * 2.3f + 5, v[i].z * 2.3f + v[i].y * 1.7f, seed) - 0.5f) * 2;
        p[i] = center + Vec3{v[i].x * radius.x * k, v[i].y * radius.y * k, v[i].z * radius.z * k};
        ao[i] = lerpf(aoBottom, aoTop, v[i].y * 0.5f + 0.5f);
    }
    for (auto& tri : f) part.tri(p[tri[0]], p[tri[1]], p[tri[2]], ao[tri[0]], ao[tri[1]], ao[tri[2]]);
}

const RGB kPineNeedles{0.25f, 0.34f, 0.24f};
const RGB kPineBark{0.62f, 0.46f, 0.38f};
const RGB kLeaves{0.32f, 0.40f, 0.21f};
const RGB kMapleBark{0.38f, 0.33f, 0.28f};
const RGB kBushLeaves{0.34f, 0.42f, 0.23f};
const RGB kRockColor{0.73f, 0.73f, 0.73f};  // x2 in the shader = the rock texture's own colour

void buildPine(PropMesh& m, int lod) {
    Part bark(kPineBark, kTexBark), needles(kPineNeedles, kTexFoliage);
    Vec3 crown{0, 8, 0};
    if (lod == 0) {
        addTrunk(bark, 6, -1.0f, 15.0f, 0.38f, 0.08f);
        const int tiers = 6;
        for (int i = 0; i < tiers; ++i) {
            float t = i / (float)(tiers - 1);
            addTier(needles, 9, 2.4f + i * 2.3f, 4.6f - t * 1.4f, 3.5f * (1 - t * 0.7f), 1.4f - t * 0.7f,
                    100u + i, 0.45f + 0.4f * t);
        }
    } else if (lod == 1) {
        addTrunk(bark, 4, -1.0f, 6.0f, 0.38f, 0.2f);
        for (int i = 0; i < 3; ++i) {
            float t = i / 2.0f;
            addTier(needles, 6, 2.6f + i * 4.4f, 6.0f - t * 1.5f, 3.6f * (1 - t * 0.55f), 0.8f, 200u + i,
                    0.5f + 0.35f * t);
        }
    } else {
        addTier(needles, 5, 1.8f, 15.5f, 3.4f, 0.4f, 300u, 0.6f);
    }
    bark.emit(m, true);
    needles.emit(m, true, &crown, 0.35f);
}

void buildBroadleaf(PropMesh& m, int lod) {
    Part bark(kMapleBark, kTexBark), leaves(kLeaves, kTexFoliage);
    Vec3 crown{0, 10, 0};
    Vec3 lean{0.4f, 0, 0.2f};
    if (lod == 0) {
        addTrunk(bark, 6, -1.0f, 8.5f, 0.62f, 0.3f, lean);
        // Two thick branches reaching into the crown.
        Part& b = bark;
        Vec3 bases[2] = {{0.1f, 5.5f, 0.05f}, {0.2f, 6.5f, 0.1f}};
        Vec3 tips[2] = {{2.6f, 9.0f, 1.2f}, {-2.2f, 9.6f, -1.4f}};
        for (int k = 0; k < 2; ++k) {
            Vec3 d = normalize(tips[k] - bases[k]);
            Vec3 s = normalize(cross(d, Vec3{0, 1, 0})) * 0.16f;
            Vec3 u = normalize(cross(s, d)) * 0.16f;
            Vec3 ring0[4] = {bases[k] + s, bases[k] + u, bases[k] - s, bases[k] - u};
            Vec3 ring1[4] = {tips[k] + s * 0.5f, tips[k] + u * 0.5f, tips[k] - s * 0.5f, tips[k] - u * 0.5f};
            for (int i = 0; i < 4; ++i) {
                int j = (i + 1) % 4;
                b.tri(ring0[i], ring1[i], ring1[j], 0.6f);
                b.tri(ring0[i], ring1[j], ring0[j], 0.6f);
            }
        }
        addBlob(leaves, 1, Vec3{0.3f, 10.6f, 0.1f}, {4.8f, 4.0f, 4.8f}, 0.35f, 400u, 0.35f, 1.0f);
        addBlob(leaves, 1, Vec3{3.0f, 8.8f, 1.5f}, {3.4f, 2.9f, 3.4f}, 0.35f, 401u, 0.4f, 0.95f);
        addBlob(leaves, 1, Vec3{-2.6f, 9.2f, -1.7f}, {3.5f, 3.0f, 3.5f}, 0.35f, 402u, 0.4f, 0.95f);
    } else if (lod == 1) {
        addTrunk(bark, 4, -1.0f, 8.0f, 0.62f, 0.32f, lean);
        addBlob(leaves, 1, Vec3{0.4f, 10.0f, 0.2f}, {5.6f, 4.4f, 5.6f}, 0.3f, 410u, 0.4f, 1.0f);
    } else {
        addTrunk(bark, 3, -1.0f, 7.0f, 0.62f, 0.35f);
        addBlob(leaves, 0, Vec3{0.4f, 9.8f, 0.1f}, {5.8f, 4.6f, 5.8f}, 0.2f, 420u, 0.45f, 1.0f);
    }
    bark.emit(m, true);
    leaves.emit(m, true, &crown, 0.65f);
}

void buildBush(PropMesh& m, int lod) {
    Part leaves(kBushLeaves, kTexFoliage);
    Vec3 c{0, 0.4f, 0};
    if (lod == 0) {
        addBlob(leaves, 1, Vec3{0, 0.7f, 0}, {1.3f, 1.0f, 1.3f}, 0.4f, 500u, 0.35f, 1.0f);
        addBlob(leaves, 1, Vec3{0.9f, 0.5f, 0.5f}, {0.8f, 0.7f, 0.8f}, 0.4f, 501u, 0.35f, 1.0f);
    } else {
        addBlob(leaves, 0, Vec3{0.3f, 0.6f, 0.2f}, {1.6f, 1.1f, 1.5f}, 0.3f, 510u, 0.4f, 1.0f);
    }
    leaves.emit(m, true, &c, 0.5f);
}

void buildRock(PropMesh& m, int lod) {
    Part stone(kRockColor, kTexRock);
    addBlob(stone, lod == 0 ? 1 : 0, Vec3{0, 0.25f, 0}, {1.2f, 0.75f, 1.0f}, 0.55f, 600u, 0.45f, 1.0f);
    stone.emit(m, false);  // faceted
}

}  // namespace

void buildPropMeshes(PropMesh meshes[kPropTypeCount][kPropLods]) {
    for (int lod = 0; lod < kPropLods; ++lod) {
        meshes[kPropPine][lod] = {};
        meshes[kPropBroadleaf][lod] = {};
        meshes[kPropBush][lod] = {};
        meshes[kPropRock][lod] = {};
        buildPine(meshes[kPropPine][lod], lod);
        buildBroadleaf(meshes[kPropBroadleaf][lod], lod);
        buildBush(meshes[kPropBush][lod], lod);
        buildRock(meshes[kPropRock][lod], lod);
    }
}

// ---------------------------------------------------------------------------------------
// Placement
// ---------------------------------------------------------------------------------------
namespace {
constexpr int kCellSamples = 16;       // terrain samples per prop cell side
constexpr float kGridStep = 7.5f;      // candidate spacing in meters
constexpr size_t kMaxCachedCells = 260;
}  // namespace

float Vegetation::drawDistance(PropType t) {
    switch (t) {
        case kPropPine:
        case kPropBroadleaf: return 2000.0f;
        case kPropBush: return 500.0f;
        default: return 800.0f;
    }
}

void Vegetation::init(const Terrain* terrain) {
    terrain_ = terrain;
    cache_.clear();
    cellSize_ = kCellSamples * terrain->spacing();
    cellsX_ = (int)std::lround(terrain->sizeX() / cellSize_);
    cellsZ_ = (int)std::lround(terrain->sizeZ() / cellSize_);
    perSide_ = (int)std::ceil(cellSize_ / kGridStep);
    gridStep_ = cellSize_ / perSide_;
    // At most one tree-or-bush per candidate, plus rocks (capped at a quarter).
    maxPerCell_ = (uint32_t)(perSide_ * perSide_ + perSide_ * perSide_ / 4);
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
    const float heights[kPropTypeCount] = {18.0f, 15.0f, 2.5f, 2.0f};

    for (int j = 0; j < perSide_; ++j)
        for (int i = 0; i < perSide_; ++i) {
            int gx = c.cx * perSide_ + i, gz = c.cz * perSide_ + j;
            float x = ox + (i + 0.1f + 0.8f * hash01(gx, gz, 1u)) * gridStep_;
            float z = oz + (j + 0.1f + 0.8f * hash01(gx, gz, 2u)) * gridStep_;
            if (x > maxX - 1 || z > maxZ - 1) continue;
            float h = heightAt(x, z);
            if (t.waterAt(wox + x, woz + z) > h - 0.4f) continue;  // in or at the edge of water
            float slope = t.slopeAt(wox + x, woz + z);
            float sand = t.sandAt(wox + x, woz + z);
            Biome b = biomeAt((float)(wox + x), (float)(woz + z), slope, sand, h);
            float snow = smoothstepf(kSnowLine - 40.0f, kSnowLine + 60.0f, h);

            float rTree = hash01(gx, gz, 3u);
            float lone = 0.012f * (1 - sand) * (1 - smoothstepf(0.2f, 0.35f, slope));
            float treeDensity = b.forest * 0.5f * (1 - snow * 0.7f) + lone;
            float edge = b.forest * (1 - b.forest) * 4.0f;  // forest edges get undergrowth
            float bushDensity = (0.025f + 0.12f * edge) * (1 - sand * 0.7f) * (1 - smoothstepf(0.25f, 0.4f, slope));

            PropInstance in{};
            in.rotation = hash01(gx, gz, 4u) * 2 * kPi;
            int type = -1;
            if (rTree < treeDensity) {
                bool pine = hash01(gx, gz, 5u) < std::max(b.pine, snow);
                type = pine ? kPropPine : kPropBroadleaf;
                float s = 0.7f + 0.55f * hash01(gx, gz, 6u);
                in.scale = s * (0.85f + 0.25f * b.forest);
                // Leaf colour: small natural variation, plus the odd early-autumn maple.
                float v = hash01(gx, gz, 7u);
                float hueShift = (hash01(gx, gz, 8u) - 0.5f) * 0.25f;
                float tr = 1.0f + hueShift, tg = 1.0f, tb = 1.0f - hueShift * 0.5f;
                if (!pine && v < 0.03f) { tr = 1.9f; tg = 1.0f; tb = 0.45f; }        // orange
                else if (!pine && v < 0.04f) { tr = 2.0f; tg = 0.62f; tb = 0.45f; } // red
                else if (!pine && v < 0.10f) { tr = 1.25f; tg = 1.12f; tb = 0.75f; }   // yellow-green
                float bright = 0.85f + 0.3f * hash01(gx, gz, 9u);
                in.tint[0] = (uint8_t)std::clamp(tr * bright * 128.0f, 0.0f, 255.0f);
                in.tint[1] = (uint8_t)std::clamp(tg * bright * 128.0f, 0.0f, 255.0f);
                in.tint[2] = (uint8_t)std::clamp(tb * bright * 128.0f, 0.0f, 255.0f);
                in.extra[0] = pine ? 140 : 200;
            } else if (rTree < treeDensity + bushDensity) {
                type = kPropBush;
                in.scale = 0.6f + 0.8f * hash01(gx, gz, 6u);
                float bright = 0.8f + 0.4f * hash01(gx, gz, 9u);
                in.tint[0] = (uint8_t)(bright * 128 * (0.95f + 0.2f * b.dry));
                in.tint[1] = (uint8_t)(bright * 128);
                in.tint[2] = (uint8_t)(bright * 118);
                in.extra[0] = 255;
            }
            if (type >= 0) {
                in.pos[0] = x; in.pos[1] = h - 0.15f; in.pos[2] = z;
                in.extra[1] = (uint8_t)(drawDistance((PropType)type) / 16.0f);
                int sx = std::min(kPropSubBlocks - 1, (int)((x - ox) / subSize));
                int sz = std::min(kPropSubBlocks - 1, (int)((z - oz) / subSize));
                placed.push_back({in, (uint32_t)(type * kPropSubBlockCount + sz * kPropSubBlocks + sx)});
                minY = std::min(minY, in.pos[1] - 1.0f);
                maxY = std::max(maxY, in.pos[1] + heights[type] * in.scale);
                if (type <= (int)kPropBroadleaf)
                    c.colliders.insert(c.colliders.end(),
                                       {x, z, (type == kPropPine ? 0.35f : 0.45f) * in.scale});
            }

            // Rocks, independent of plants: scattered pebbles to boulders, many on steep ground.
            float rockDensity = 0.004f + 0.07f * smoothstepf(0.12f, 0.32f, slope) + 0.012f * b.dirt +
                                0.02f * snow;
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
                placed.push_back({r, (uint32_t)(kPropRock * kPropSubBlockCount + sz * kPropSubBlocks + sx)});
                minY = std::min(minY, r.pos[1] - 1.0f);
                maxY = std::max(maxY, r.pos[1] + heights[kPropRock] * r.scale);
                if (r.scale > 0.8f) c.colliders.insert(c.colliders.end(), {rx, rz, 0.95f * r.scale});
                ++rocks;
            }
        }

    // Counting sort into (type, sub-block) buckets.
    const uint32_t nb = kPropTypeCount * kPropSubBlockCount;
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
