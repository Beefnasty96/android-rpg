#include "terrain.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "biome.h"
#include "log.h"

namespace rpg {

namespace {
constexpr float kSkirtDepth = 30.0f;
constexpr int kWaterCell = 2;    // water mesh resolution, in samples
constexpr float kDeepWater = 8.0f;  // metres: water deeper than this looks the same
constexpr float kDry = -1e9f;
constexpr int kLoadRadius = 1;   // tiles kept loaded around the player's tile (3 x 3)
constexpr int kKeepRadius = 2;   // tiles further than this are dropped
}  // namespace

Terrain::~Terrain() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        quit_ = true;
    }
    cv_.notify_all();
    if (worker_.joinable()) worker_.join();
}

bool Terrain::open(const std::string& path) {
    if (!pack_.open(path)) return false;
    spacing_ = pack_.spacing();
    tileQuads_ = pack_.tileQuads();
    tileSize_ = pack_.tileSize();
    tilesX_ = pack_.tilesX();
    tilesZ_ = pack_.tilesZ();
    spawnX_ = pack_.spawnX();
    spawnZ_ = pack_.spawnZ();
    spawnYaw_ = pack_.spawnYaw();
    if (std::fabs(tileSize_ - kTexturePeriod) > 1e-3)
        LOGE("Tile size %.1f m differs from the texture period; textures will seam", tileSize_);
    if (!pack_.loadOverview(overview_)) LOGI("World pack has no overview: no far terrain");
    worker_ = std::thread([this] { workerLoop(); });
    return true;
}

DVec3 Terrain::spawn() const {
    return DVec3{spawnX_, heightAt(spawnX_, spawnZ_), spawnZ_};
}

// ------------------------------------------------------------------ streaming

void Terrain::workerLoop() {
    while (true) {
        int k;
        {
            std::unique_lock<std::mutex> lock(mutex_);
            cv_.wait(lock, [&] { return quit_ || !requests_.empty(); });
            if (quit_) return;
            k = requests_.front();
            requests_.pop_front();
        }
        auto tile = buildTile(k % tilesX_, k / tilesX_);
        std::lock_guard<std::mutex> lock(mutex_);
        pending_.erase(std::remove(pending_.begin(), pending_.end(), k), pending_.end());
        if (tile) done_.push_back(std::move(tile));
    }
}

void Terrain::update(double x, double z) {
    // Take finished tiles.
    {
        std::lock_guard<std::mutex> lock(mutex_);
        for (auto& t : done_) {
            int k = key(t->tx, t->tz);
            if (!tiles_.count(k)) tiles_[k] = std::move(t);
        }
        done_.clear();
    }
    int ctx = (int)std::floor(x / tileSize_), ctz = (int)std::floor(z / tileSize_);

    // Drop far tiles.
    for (auto it = tiles_.begin(); it != tiles_.end();) {
        const TerrainTile& t = *it->second;
        if (std::abs(t.tx - ctx) > kKeepRadius || std::abs(t.tz - ctz) > kKeepRadius)
            it = tiles_.erase(it);
        else
            ++it;
    }

    // Queue missing nearby tiles, nearest first.
    std::vector<std::pair<int, int>> want;
    for (int dz = -kLoadRadius; dz <= kLoadRadius; ++dz)
        for (int dx = -kLoadRadius; dx <= kLoadRadius; ++dx) {
            int tx = ctx + dx, tz = ctz + dz;
            if (!pack_.hasTile(tx, tz) || tiles_.count(key(tx, tz))) continue;
            want.push_back({dx * dx + dz * dz, key(tx, tz)});
        }
    if (want.empty()) return;
    std::sort(want.begin(), want.end());
    bool added = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        for (auto& w : want) {
            if (std::find(pending_.begin(), pending_.end(), w.second) != pending_.end()) continue;
            pending_.push_back(w.second);
            requests_.push_back(w.second);
            added = true;
        }
    }
    if (added) cv_.notify_one();
}

void Terrain::ensureLoaded(double x, double z) {
    int tx = (int)std::floor(x / tileSize_), tz = (int)std::floor(z / tileSize_);
    if (!pack_.hasTile(tx, tz) || tiles_.count(key(tx, tz))) return;
    // Maybe the loader just finished it.
    update(x, z);
    if (tiles_.count(key(tx, tz))) return;
    auto t = buildTile(tx, tz);
    if (t) tiles_[key(tx, tz)] = std::move(t);
}

bool Terrain::isLoaded(double x, double z) const {
    int tx = (int)std::floor(x / tileSize_), tz = (int)std::floor(z / tileSize_);
    return tileAt(tx, tz) != nullptr;
}

const TerrainTile* Terrain::tileAt(int tx, int tz) const {
    if (tx < 0 || tz < 0 || tx >= tilesX_ || tz >= tilesZ_) return nullptr;
    auto it = tiles_.find(key(tx, tz));
    return it == tiles_.end() ? nullptr : it->second.get();
}

// ------------------------------------------------------------------ queries

float Terrain::sample(int gx, int gz, int layer) const {
    gx = std::clamp(gx, 0, tilesX_ * tileQuads_);
    gz = std::clamp(gz, 0, tilesZ_ * tileQuads_);
    int tx = std::min(gx / tileQuads_, tilesX_ - 1), tz = std::min(gz / tileQuads_, tilesZ_ - 1);
    const TerrainTile* t = tileAt(tx, tz);
    if (!t) return 0.0f;
    size_t i = (size_t)(gz - tz * tileQuads_) * t->side + (gx - tx * tileQuads_);
    return layer == 0 ? t->height[i] : t->water[i];
}

float Terrain::heightAt(double wx, double wz) const {
    double fx = wx / spacing_, fz = wz / spacing_;
    int x0 = (int)std::floor(fx), z0 = (int)std::floor(fz);
    float tx = (float)(fx - x0), tz = (float)(fz - z0);
    // Match the mesh triangulation (split along the x0,z0 -> x1,z1 diagonal).
    float h00 = sample(x0, z0, 0), h10 = sample(x0 + 1, z0, 0);
    float h01 = sample(x0, z0 + 1, 0), h11 = sample(x0 + 1, z0 + 1, 0);
    if (tx > tz) return h00 + (h10 - h00) * tx + (h11 - h10) * tz;
    return h00 + (h11 - h01) * tx + (h01 - h00) * tz;
}

float Terrain::waterAt(double wx, double wz) const {
    int x = (int)std::lround(wx / spacing_), z = (int)std::lround(wz / spacing_);
    float best = 0;
    for (int dz = -1; dz <= 1; ++dz)
        for (int dx = -1; dx <= 1; ++dx) best = std::max(best, sample(x + dx, z + dz, 1));
    return best > 0 ? best : kDry;
}

float Terrain::sandAt(double wx, double wz) const {
    double fx = wx / spacing_, fz = wz / spacing_;
    int x0 = (int)std::floor(fx), z0 = (int)std::floor(fz);
    float tx = (float)(fx - x0), tz = (float)(fz - z0);
    auto s = [&](int gx, int gz) -> float {
        gx = std::clamp(gx, 0, tilesX_ * tileQuads_);
        gz = std::clamp(gz, 0, tilesZ_ * tileQuads_);
        int ttx = std::min(gx / tileQuads_, tilesX_ - 1), ttz = std::min(gz / tileQuads_, tilesZ_ - 1);
        const TerrainTile* t = tileAt(ttx, ttz);
        if (!t) return 0.0f;
        return t->sand[(size_t)(gz - ttz * tileQuads_) * t->side + (gx - ttx * tileQuads_)] / 127.0f;
    };
    return (s(x0, z0) * (1 - tx) + s(x0 + 1, z0) * tx) * (1 - tz) +
           (s(x0, z0 + 1) * (1 - tx) + s(x0 + 1, z0 + 1) * tx) * tz;
}

uint8_t Terrain::regionAt(double wx, double wz) const {
    int gx = std::clamp((int)std::lround(wx / spacing_), 0, tilesX_ * tileQuads_);
    int gz = std::clamp((int)std::lround(wz / spacing_), 0, tilesZ_ * tileQuads_);
    int tx = std::min(gx / tileQuads_, tilesX_ - 1), tz = std::min(gz / tileQuads_, tilesZ_ - 1);
    const TerrainTile* t = tileAt(tx, tz);
    if (!t) return kRegionOcean;
    return t->region[(size_t)(gz - tz * tileQuads_) * t->side + (gx - tx * tileQuads_)];
}

namespace {
// Road half width in metres for a road code (tools/island/build_island.py ROAD_HALF).
float roadHalfWidth(int code) {
    static const float kHalf[8] = {0.0f, 1.5f, 2.5f, 3.0f, 4.0f, 0.0f, 0.0f, 0.0f};
    return kHalf[code & 7];
}
}  // namespace

float Terrain::roadEdgeDistance(double wx, double wz) const {
    double fx = wx / spacing_, fz = wz / spacing_;
    int x0 = (int)std::floor(fx), z0 = (int)std::floor(fz);
    float tx = (float)(fx - x0), tz = (float)(fz - z0);
    bool any = false;
    auto s = [&](int gx, int gz, float& sd, float& hw) {
        gx = std::clamp(gx, 0, tilesX_ * tileQuads_);
        gz = std::clamp(gz, 0, tilesZ_ * tileQuads_);
        int ttx = std::min(gx / tileQuads_, tilesX_ - 1), ttz = std::min(gz / tileQuads_, tilesZ_ - 1);
        const TerrainTile* t = tileAt(ttx, ttz);
        sd = 64.0f; hw = 0.0f;
        if (!t || t->roadInfo.empty()) return;
        size_t i = (size_t)(gz - ttz * tileQuads_) * t->side + (gx - ttx * tileQuads_);
        int code = (t->roadInfo[i] >> 1) & 7;
        if (!code) return;
        any = true;
        sd = (t->roadDist[i] - 128) * 0.5f;
        hw = roadHalfWidth(code);
    };
    float d00, h00, d10, h10, d01, h01, d11, h11;
    s(x0, z0, d00, h00); s(x0 + 1, z0, d10, h10); s(x0, z0 + 1, d01, h01); s(x0 + 1, z0 + 1, d11, h11);
    if (!any) return 1e9f;
    float d, h;
    if (tx > tz) {
        d = d00 + (d10 - d00) * tx + (d11 - d10) * tz;
        h = h00 + (h10 - h00) * tx + (h11 - h10) * tz;
    } else {
        d = d00 + (d11 - d01) * tx + (d01 - d00) * tz;
        h = h00 + (h11 - h01) * tx + (h01 - h00) * tz;
    }
    if (h < 0.5f) return 1e9f;
    return std::abs(d) - h;
}

bool Terrain::inClearing(double wx, double wz) const {
    int gx = std::clamp((int)std::lround(wx / spacing_), 0, tilesX_ * tileQuads_);
    int gz = std::clamp((int)std::lround(wz / spacing_), 0, tilesZ_ * tileQuads_);
    int tx = std::min(gx / tileQuads_, tilesX_ - 1), tz = std::min(gz / tileQuads_, tilesZ_ - 1);
    const TerrainTile* t = tileAt(tx, tz);
    if (!t || t->roadInfo.empty()) return false;
    return t->roadInfo[(size_t)(gz - tz * tileQuads_) * t->side + (gx - tx * tileQuads_)] & 1;
}

float Terrain::slopeAt(double wx, double wz) const {
    float e = spacing_;
    float dx = heightAt(wx + e, wz) - heightAt(wx - e, wz);
    float dz = heightAt(wx, wz + e) - heightAt(wx, wz - e);
    Vec3 n = normalize(Vec3{-dx, 2.0f * e, -dz});
    return 1.0f - n.y;
}

// ------------------------------------------------------------------ tile building
// Runs on the loader thread: touches only the new tile and the (thread-safe) pack.

std::shared_ptr<TerrainTile> Terrain::buildTile(int tx, int tz) {
    WorldTileData data;
    if (!pack_.loadTile(tx, tz, data)) {
        LOGE("Failed to load tile %d,%d", tx, tz);
        return nullptr;
    }
    auto tp = std::make_shared<TerrainTile>();
    TerrainTile& t = *tp;
    t.tx = tx;
    t.tz = tz;
    t.origin = DVec3{tx * tileSize_, 0.0, tz * tileSize_};
    {
        std::lock_guard<std::mutex> lock(mutex_);
        t.id = nextId_++;
    }
    const int S = tileQuads_ + 1;
    t.side = S;
    t.height = std::move(data.height);
    t.water = std::move(data.water);
    t.region = std::move(data.region);
    t.roadInfo = std::move(data.roadInfo);
    t.roadDist = std::move(data.roadDist);
    const size_t n = (size_t)S * S;
    auto H = [&](int x, int z) {
        return t.height[(size_t)std::clamp(z, 0, S - 1) * S + std::clamp(x, 0, S - 1)];
    };
    auto W = [&](int x, int z) {
        return t.water[(size_t)std::clamp(z, 0, S - 1) * S + std::clamp(x, 0, S - 1)];
    };

    // Sand on low shores: dry land within ~2 samples of the sea and only a few metres above
    // it. Ponds, lakes and streams (water above sea level) get only a thin, patchy strip, so
    // most inland shores stay grassy.
    t.sand.assign(n, 0);
    for (int z = 0; z < S; ++z)
        for (int x = 0; x < S; ++x) {
            float sea = 0, inland = 0;
            for (int dz = -2; dz <= 2; ++dz)
                for (int dx = -2; dx <= 2; ++dx) {
                    float w = W(x + dx, z + dz);
                    if (w <= 0) continue;
                    if (w < 1.0f) sea = std::max(sea, w);
                    else if (std::abs(dx) <= 1 && std::abs(dz) <= 1) inland = std::max(inland, w);
                }
            float s = 0;
            if (sea > 0) s = std::clamp(1.0f - (H(x, z) - sea) / 6.0f, 0.0f, 1.0f);
            if (inland > 0) s = std::max(s, 0.45f * std::clamp(1.0f - (H(x, z) - inland) / 2.0f, 0.0f, 1.0f));
            if (s <= 0) continue;
            // Swamp pools and the mushroom crater lake have muddy, mossy edges, not beaches.
            uint8_t reg = t.region[(size_t)z * S + x];
            if (reg == kRegionSwamp || reg == kRegionMushroom) s *= 0.25f;
            t.sand[(size_t)z * S + x] = (uint8_t)(s * 127);
        }

    // Ground materials from the shared biome rules (12 bytes per sample: material,
    // material2, material3 of TerrainVertex).
    std::vector<uint8_t> material(n * 12, 0);
    for (int z = 0; z < S; ++z)
        for (int x = 0; x < S; ++x) {
            float dx = H(x + 1, z) - H(x - 1, z);
            float dz = H(x, z + 1) - H(x, z - 1);
            float ny = normalize(Vec3{-dx, 2.0f * spacing_, -dz}).y;
            size_t i = (size_t)z * S + x;
            Biome b = biomeAt((float)(t.origin.x + x * spacing_), (float)(t.origin.z + z * spacing_),
                              1.0f - ny, t.sand[i] / 127.0f, t.height[i], (Region)t.region[i]);
            // Settlement spots are open ground: no dark forest floor (which also reads as
            // canopy from afar), so clearings show up from the air.
            if (t.roadInfo[i] & 1) { b.forest *= 0.15f; b.mud *= 0.5f; }
            // Roads: signed distance from the centre line (0.5 = centre) and half width / 8.
            int code = (t.roadInfo[i] >> 1) & 7;
            float roadD = code ? t.roadDist[i] / 255.0f : 1.0f;
            float roadW = code ? roadHalfWidth(code) / 8.0f : 0.0f;
            const float vals[12] = {b.forest, b.dry, b.dirt, b.lush, b.snow, b.desert, b.mud, b.fungal,
                                    b.rocky, t.region[i] / 255.0f, roadD, roadW};
            for (int k = 0; k < 12; ++k)
                material[i * 12 + k] = (uint8_t)std::lround(std::clamp(vals[k], 0.0f, 1.0f) * 255);
        }

    // Terrain chunks.
    auto makeVertex = [&](int sx, int sz, float drop) {
        sx = std::clamp(sx, 0, S - 1);
        sz = std::clamp(sz, 0, S - 1);
        TerrainVertex v;
        v.pos[0] = sx * spacing_;
        v.pos[1] = H(sx, sz) - drop;
        v.pos[2] = sz * spacing_;
        float dx = H(sx + 1, sz) - H(sx - 1, sz);
        float dz = H(sx, sz + 1) - H(sx, sz - 1);
        Vec3 nn = normalize(Vec3{-dx, 2.0f * spacing_, -dz});
        v.normal[0] = (int8_t)std::lround(nn.x * 127);
        v.normal[1] = (int8_t)std::lround(nn.y * 127);
        v.normal[2] = (int8_t)std::lround(nn.z * 127);
        v.normal[3] = (int8_t)t.sand[(size_t)sz * S + sx];
        const uint8_t* m = &material[((size_t)sz * S + sx) * 12];
        std::memcpy(v.material, m, 4);
        std::memcpy(v.material2, m + 4, 4);
        std::memcpy(v.material3, m + 8, 4);
        return v;
    };
    const int chunks = tileQuads_ / kChunkQuads;
    t.vertices.reserve((size_t)chunks * chunks * kChunkTotalVerts);
    for (int cz = 0; cz < chunks; ++cz)
        for (int cx = 0; cx < chunks; ++cx) {
            TerrainChunk c;
            c.firstVertex = (uint32_t)t.vertices.size();
            int ox = cx * kChunkQuads, oz = cz * kChunkQuads;
            float minY = 1e9f, maxY = -1e9f;
            for (int z = 0; z < kChunkVerts; ++z)
                for (int x = 0; x < kChunkVerts; ++x) {
                    TerrainVertex v = makeVertex(ox + x, oz + z, 0);
                    minY = std::min(minY, v.pos[1]);
                    maxY = std::max(maxY, v.pos[1]);
                    t.vertices.push_back(v);
                }
            // Skirts: top, bottom, left, right edges, dropped below the surface.
            for (int i = 0; i < kChunkVerts; ++i) t.vertices.push_back(makeVertex(ox + i, oz, kSkirtDepth));
            for (int i = 0; i < kChunkVerts; ++i)
                t.vertices.push_back(makeVertex(ox + i, oz + kChunkQuads, kSkirtDepth));
            for (int i = 0; i < kChunkVerts; ++i) t.vertices.push_back(makeVertex(ox, oz + i, kSkirtDepth));
            for (int i = 0; i < kChunkVerts; ++i)
                t.vertices.push_back(makeVertex(ox + kChunkQuads, oz + i, kSkirtDepth));
            c.boundsMin = Vec3{ox * spacing_, minY - kSkirtDepth, oz * spacing_};
            c.boundsMax = Vec3{(ox + kChunkQuads) * spacing_, maxY, (oz + kChunkQuads) * spacing_};
            t.chunks.push_back(c);
        }

    // Water. Lakes, ponds and the sea are flat: where a whole 60 m cell is water at one
    // level it becomes part of a merged flat run. Everything else (rivers running downhill, shore edges) is
    // drawn per 30 m quad with each corner at its own level, so streams slope smoothly and
    // never spill over their banks.
    const int cells = tileQuads_ / kWaterCell;
    std::vector<float> level((size_t)cells * cells, 0);   // > 0: flat cell at this level
    std::vector<uint8_t> anyWet((size_t)cells * cells, 0);
    for (int cz = 0; cz < cells; ++cz)
        for (int cx = 0; cx < cells; ++cx) {
            float lo = 1e9f, hi = -1e9f, shallowest = 1e9f;
            bool all = true, any = false;
            for (int z = 0; z <= kWaterCell; ++z)
                for (int x = 0; x <= kWaterCell; ++x) {
                    float w = W(cx * kWaterCell + x, cz * kWaterCell + z);
                    if (w <= 0) { all = false; continue; }
                    any = true;
                    lo = std::min(lo, w);
                    hi = std::max(hi, w);
                    shallowest = std::min(shallowest, w - H(cx * kWaterCell + x, cz * kWaterCell + z));
                }
            anyWet[(size_t)cz * cells + cx] = any;
            // Only deep flat water is merged (its colour no longer changes with depth there).
            if (all && hi - lo < 0.01f && shallowest >= kDeepWater) level[(size_t)cz * cells + cx] = hi;
        }
    const float cellM = kWaterCell * spacing_;
    auto quad = [&](float x0, float z0, float x1, float z1, float l00, float l10, float l11, float l01,
                    float d00, float d10, float d11, float d01) {
        uint32_t b = (uint32_t)t.waterVertices.size();
        t.waterVertices.push_back({{x0, l00, z0}, d00});
        t.waterVertices.push_back({{x1, l10, z0}, d10});
        t.waterVertices.push_back({{x1, l11, z1}, d11});
        t.waterVertices.push_back({{x0, l01, z1}, d01});
        uint32_t idx[6] = {b, b + 1, b + 2, b, b + 2, b + 3};
        t.waterIndices.insert(t.waterIndices.end(), idx, idx + 6);
    };
    for (int cz = 0; cz < cells; ++cz) {
        int cx = 0;
        while (cx < cells) {
            float lvl = level[(size_t)cz * cells + cx];
            if (lvl <= 0) { ++cx; continue; }
            int end = cx + 1;
            while (end < cells && std::fabs(level[(size_t)cz * cells + end] - lvl) < 0.01f) ++end;
            quad(cx * cellM, cz * cellM, end * cellM, (cz + 1) * cellM, lvl, lvl, lvl, lvl,
                 kDeepWater, kDeepWater, kDeepWater, kDeepWater);
            cx = end;
        }
    }
    // Sloped quads for the rest: dry corners take the highest wet corner's level, so the
    // surface reaches the bank and the bank (higher than the water) hides its edge.
    for (int z = 0; z < tileQuads_; ++z)
        for (int x = 0; x < tileQuads_; ++x) {
            if (level[(size_t)(z / kWaterCell) * cells + x / kWaterCell] > 0) continue;
            float w[4] = {W(x, z), W(x + 1, z), W(x + 1, z + 1), W(x, z + 1)};
            float top = std::max({w[0], w[1], w[2], w[3]});
            if (top <= 0) continue;
            float low = 1e9f;
            for (float v : w)
                if (v > 0) low = std::min(low, v);
            // A big jump between neighbours is a step, not a slope: keep that quad flat at the
            // lower level rather than drawing a steep sheet of water.
            float fill = top - low > 2.0f ? low : top;
            const int cxs[4] = {x, x + 1, x + 1, x}, czs[4] = {z, z, z + 1, z + 1};
            for (int k = 0; k < 4; ++k) {
                if (w[k] > fill) w[k] = fill;
                // A dry corner: the surface reaches it, but never above that ground, so the
                // water meets the shore inside the quad instead of floating over low land.
                if (w[k] <= 0) w[k] = std::min(fill, H(cxs[k], czs[k]) - 0.1f);
            }
            float d[4];
            for (int k = 0; k < 4; ++k) d[k] = w[k] - H(cxs[k], czs[k]);  // water depth at each corner
            quad(x * spacing_, z * spacing_, (x + 1) * spacing_, (z + 1) * spacing_, w[0], w[1], w[2], w[3],
                 d[0], d[1], d[2], d[3]);
        }
    return tp;
}

}  // namespace rpg
