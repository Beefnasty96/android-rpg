#include "terrain.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "biome.h"
#include "log.h"

namespace rpg {

namespace {
constexpr float kQuant = 0.05f;   // meters per height unit in the file
constexpr float kSkirtDepth = 30.0f;
constexpr int kWaterCell = 2;     // water mesh resolution, in samples
constexpr float kDry = -1e9f;

struct Header {
    char magic[4];
    uint32_t width, height;
    float spacing, base, spawnX, spawnZ, spawnYaw, reserved;
};
}  // namespace

bool Terrain::load(const uint8_t* data, size_t size) {
    if (size < sizeof(Header)) return false;
    Header hd;
    std::memcpy(&hd, data, sizeof(Header));
    if (std::memcmp(hd.magic, "MTL1", 4) != 0) {
        LOGE("Bad terrain file");
        return false;
    }
    w_ = (int)hd.width;
    h_ = (int)hd.height;
    size_t n = (size_t)w_ * h_;
    if (size < sizeof(Header) + n * 4) {
        LOGE("Terrain file truncated");
        return false;
    }
    spacing_ = hd.spacing;
    base_ = hd.base;
    heights_.resize(n);
    water_.resize(n);
    const uint8_t* hp = data + sizeof(Header);
    const uint8_t* wp = hp + n * 2;
    for (size_t i = 0; i < n; ++i) {
        uint16_t hv, wv;
        std::memcpy(&hv, hp + i * 2, 2);
        std::memcpy(&wv, wp + i * 2, 2);
        heights_[i] = base_ + hv * kQuant;
        water_[i] = wv ? base_ + wv * kQuant : 0.0f;
    }

    // Sand on low shores: dry land within ~2 samples of water and only a few meters above it.
    sand_.assign(n, 0);
    for (int z = 0; z < h_; ++z)
        for (int x = 0; x < w_; ++x) {
            float lvl = 0;
            for (int dz = -2; dz <= 2; ++dz)
                for (int dx = -2; dx <= 2; ++dx) lvl = std::max(lvl, water(x + dx, z + dz));
            if (lvl <= 0) continue;
            float above = sample(x, z) - lvl;
            float s = std::clamp(1.0f - above / 6.0f, 0.0f, 1.0f);
            sand_[(size_t)z * w_ + x] = (uint8_t)(s * 127);
        }

    // Ground materials (forest floor, dry grass, dirt) from the shared biome rules.
    material_.assign(n * 4, 0);
    for (int z = 0; z < h_; ++z)
        for (int x = 0; x < w_; ++x) {
            float dx = sample(x + 1, z) - sample(x - 1, z);
            float dz = sample(x, z + 1) - sample(x, z - 1);
            float ny = normalize(Vec3{-dx, 2.0f * spacing_, -dz}).y;
            size_t i = (size_t)z * w_ + x;
            Biome b = biomeAt(x * spacing_ - halfExtentX(), z * spacing_ - halfExtentZ(), 1.0f - ny,
                              sand_[i] / 127.0f, heights_[i]);
            material_[i * 4 + 0] = (uint8_t)std::lround(b.forest * 255);
            material_[i * 4 + 1] = (uint8_t)std::lround(b.dry * 255);
            material_[i * 4 + 2] = (uint8_t)std::lround(b.dirt * 255);
        }

    spawn_ = Vec3{hd.spawnX, 0, hd.spawnZ};
    spawn_.y = heightAt(spawn_.x, spawn_.z);
    spawnYaw_ = hd.spawnYaw;

    buildChunks();
    buildWater();
    LOGI("Terrain %dx%d, %.1f m spacing, %zu chunks, %zu water quads", w_, h_, spacing_,
         chunks.size(), waterIndices.size() / 6);
    return true;
}

float Terrain::sample(int x, int z) const {
    x = std::clamp(x, 0, w_ - 1);
    z = std::clamp(z, 0, h_ - 1);
    return heights_[(size_t)z * w_ + x];
}

float Terrain::water(int x, int z) const {
    x = std::clamp(x, 0, w_ - 1);
    z = std::clamp(z, 0, h_ - 1);
    return water_[(size_t)z * w_ + x];
}

float Terrain::heightAt(float wx, float wz) const {
    float fx = (wx + halfExtentX()) / spacing_;
    float fz = (wz + halfExtentZ()) / spacing_;
    int x0 = (int)std::floor(fx), z0 = (int)std::floor(fz);
    float tx = fx - x0, tz = fz - z0;
    // Match the mesh triangulation (split along the x0,z0 -> x1,z1 diagonal).
    float h00 = sample(x0, z0), h10 = sample(x0 + 1, z0);
    float h01 = sample(x0, z0 + 1), h11 = sample(x0 + 1, z0 + 1);
    if (tx > tz) return h00 + (h10 - h00) * tx + (h11 - h10) * tz;
    return h00 + (h11 - h01) * tx + (h01 - h00) * tz;
}

float Terrain::waterAt(float wx, float wz) const {
    int x = (int)std::lround((wx + halfExtentX()) / spacing_);
    int z = (int)std::lround((wz + halfExtentZ()) / spacing_);
    float best = 0;
    for (int dz = -1; dz <= 1; ++dz)
        for (int dx = -1; dx <= 1; ++dx) best = std::max(best, water(x + dx, z + dz));
    return best > 0 ? best : kDry;
}

float Terrain::sandAt(float wx, float wz) const {
    float fx = std::clamp((wx + halfExtentX()) / spacing_, 0.0f, (float)(w_ - 1));
    float fz = std::clamp((wz + halfExtentZ()) / spacing_, 0.0f, (float)(h_ - 1));
    int x0 = std::min((int)fx, w_ - 2), z0 = std::min((int)fz, h_ - 2);
    float tx = fx - x0, tz = fz - z0;
    auto s = [&](int x, int z) { return sand_[(size_t)z * w_ + x] / 127.0f; };
    return (s(x0, z0) * (1 - tx) + s(x0 + 1, z0) * tx) * (1 - tz) +
           (s(x0, z0 + 1) * (1 - tx) + s(x0 + 1, z0 + 1) * tx) * tz;
}

float Terrain::slopeAt(float wx, float wz) const {
    float e = spacing_;
    float dx = heightAt(wx + e, wz) - heightAt(wx - e, wz);
    float dz = heightAt(wx, wz + e) - heightAt(wx, wz - e);
    Vec3 n = normalize(Vec3{-dx, 2.0f * e, -dz});
    return 1.0f - n.y;
}

void Terrain::buildChunks() {
    int chunksX = (w_ - 1 + kChunkQuads - 1) / kChunkQuads;
    int chunksZ = (h_ - 1 + kChunkQuads - 1) / kChunkQuads;
    vertices.clear();
    chunks.clear();
    vertices.reserve((size_t)chunksX * chunksZ * kChunkTotalVerts);
    float hx = halfExtentX(), hz = halfExtentZ();

    auto makeVertex = [&](int sx, int sz, float drop) {
        sx = std::clamp(sx, 0, w_ - 1);
        sz = std::clamp(sz, 0, h_ - 1);
        TerrainVertex v;
        v.pos[0] = sx * spacing_ - hx;
        v.pos[1] = sample(sx, sz) - drop;
        v.pos[2] = sz * spacing_ - hz;
        float dx = sample(sx + 1, sz) - sample(sx - 1, sz);
        float dz = sample(sx, sz + 1) - sample(sx, sz - 1);
        Vec3 n = normalize(Vec3{-dx, 2.0f * spacing_, -dz});
        v.normal[0] = (int8_t)std::lround(n.x * 127);
        v.normal[1] = (int8_t)std::lround(n.y * 127);
        v.normal[2] = (int8_t)std::lround(n.z * 127);
        v.normal[3] = (int8_t)sand_[(size_t)sz * w_ + sx];
        std::memcpy(v.material, &material_[((size_t)sz * w_ + sx) * 4], 4);
        return v;
    };

    for (int cz = 0; cz < chunksZ; ++cz)
        for (int cx = 0; cx < chunksX; ++cx) {
            TerrainChunk c;
            c.firstVertex = (uint32_t)vertices.size();
            int ox = cx * kChunkQuads, oz = cz * kChunkQuads;
            float minY = 1e9f, maxY = -1e9f;
            for (int z = 0; z < kChunkVerts; ++z)
                for (int x = 0; x < kChunkVerts; ++x) {
                    TerrainVertex v = makeVertex(ox + x, oz + z, 0);
                    minY = std::min(minY, v.pos[1]);
                    maxY = std::max(maxY, v.pos[1]);
                    vertices.push_back(v);
                }
            // Skirts: top, bottom, left, right edges, dropped below the surface.
            for (int i = 0; i < kChunkVerts; ++i) vertices.push_back(makeVertex(ox + i, oz, kSkirtDepth));
            for (int i = 0; i < kChunkVerts; ++i)
                vertices.push_back(makeVertex(ox + i, oz + kChunkQuads, kSkirtDepth));
            for (int i = 0; i < kChunkVerts; ++i) vertices.push_back(makeVertex(ox, oz + i, kSkirtDepth));
            for (int i = 0; i < kChunkVerts; ++i)
                vertices.push_back(makeVertex(ox + kChunkQuads, oz + i, kSkirtDepth));

            const TerrainVertex& first = vertices[c.firstVertex];
            const TerrainVertex& last = vertices[c.firstVertex + kChunkGridVerts - 1];
            c.boundsMin = Vec3{first.pos[0], minY - kSkirtDepth, first.pos[2]};
            c.boundsMax = Vec3{last.pos[0], maxY, last.pos[2]};
            chunks.push_back(c);
        }
}

void Terrain::buildWater() {
    waterVertices.clear();
    waterIndices.clear();
    int cellsX = (w_ - 1 + kWaterCell - 1) / kWaterCell;
    int cellsZ = (h_ - 1 + kWaterCell - 1) / kWaterCell;
    float hx = halfExtentX(), hz = halfExtentZ();
    std::vector<float> level((size_t)cellsX * cellsZ, 0);
    for (int cz = 0; cz < cellsZ; ++cz)
        for (int cx = 0; cx < cellsX; ++cx) {
            float lvl = 0;
            for (int z = 0; z <= kWaterCell; ++z)
                for (int x = 0; x <= kWaterCell; ++x)
                    lvl = std::max(lvl, water(cx * kWaterCell + x, cz * kWaterCell + z));
            level[(size_t)cz * cellsX + cx] = lvl;
        }
    // Spread water two cells past the shoreline. Land higher than the water hides it anyway,
    // and this stops low shore samples from showing as dry, stair-stepped edges.
    for (int pass = 0; pass < 2; ++pass) {
        std::vector<float> grown = level;
        for (int cz = 0; cz < cellsZ; ++cz)
            for (int cx = 0; cx < cellsX; ++cx) {
                float& g = grown[(size_t)cz * cellsX + cx];
                if (g > 0) continue;
                for (int dz = -1; dz <= 1; ++dz)
                    for (int dx = -1; dx <= 1; ++dx) {
                        int nx = cx + dx, nz = cz + dz;
                        if (nx < 0 || nz < 0 || nx >= cellsX || nz >= cellsZ) continue;
                        g = std::max(g, level[(size_t)nz * cellsX + nx]);
                    }
            }
        level.swap(grown);
    }
    // Merge runs of equal level along each row to keep the mesh small.
    float maxX = (w_ - 1) * spacing_ - hx, maxZ = (h_ - 1) * spacing_ - hz;
    for (int cz = 0; cz < cellsZ; ++cz) {
        int cx = 0;
        while (cx < cellsX) {
            float lvl = level[(size_t)cz * cellsX + cx];
            if (lvl <= 0) { ++cx; continue; }
            int end = cx + 1;
            while (end < cellsX && std::fabs(level[(size_t)cz * cellsX + end] - lvl) < 0.01f) ++end;
            float x0 = cx * kWaterCell * spacing_ - hx;
            float x1 = std::min(end * kWaterCell * spacing_ - hx, maxX);
            float z0 = cz * kWaterCell * spacing_ - hz;
            float z1 = std::min((cz + 1) * kWaterCell * spacing_ - hz, maxZ);
            uint32_t b = (uint32_t)waterVertices.size();
            waterVertices.push_back({{x0, lvl, z0}});
            waterVertices.push_back({{x1, lvl, z0}});
            waterVertices.push_back({{x1, lvl, z1}});
            waterVertices.push_back({{x0, lvl, z1}});
            uint32_t idx[6] = {b, b + 1, b + 2, b, b + 2, b + 3};
            waterIndices.insert(waterIndices.end(), idx, idx + 6);
            cx = end;
        }
    }
}

}  // namespace rpg
