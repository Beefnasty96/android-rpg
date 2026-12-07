#include "world_pack.h"

#include <zlib.h>

#include <algorithm>
#include <cstring>

#include "biome.h"
#include "log.h"

namespace rpg {

namespace {
#pragma pack(push, 1)
struct Header {
    char magic[4];
    uint32_t version, tileQuads;
    float spacing;
    uint32_t tilesX, tilesZ;
    double originX, originY;
    float base, quant, spawnX, spawnZ, spawnYaw;
    uint32_t reserved;
};
#pragma pack(pop)
static_assert(sizeof(Header) == 64, "header layout must match tools/island/build_island.py");
}  // namespace

WorldPack::~WorldPack() { close(); }

void WorldPack::close() {
    if (file_) std::fclose(file_);
    file_ = nullptr;
}

bool WorldPack::open(const std::string& path) {
    close();
    file_ = std::fopen(path.c_str(), "rb");
    if (!file_) {
        LOGE("Cannot open world pack %s", path.c_str());
        return false;
    }
    Header h;
    if (std::fread(&h, sizeof(h), 1, file_) != 1 || std::memcmp(h.magic, "MWP1", 4) != 0 ||
        (h.version != 1 && h.version != 2)) {
        LOGE("Not a world pack: %s", path.c_str());
        close();
        return false;
    }
    version_ = (int)h.version;
    tileQuads_ = (int)h.tileQuads;
    spacing_ = h.spacing;
    tilesX_ = (int)h.tilesX;
    tilesZ_ = (int)h.tilesZ;
    base_ = h.base;
    quant_ = h.quant;
    spawnX_ = h.spawnX;
    spawnZ_ = h.spawnZ;
    spawnYaw_ = h.spawnYaw;
    index_.resize((size_t)tilesX_ * tilesZ_);
    if (std::fread(index_.data(), sizeof(Entry), index_.size(), file_) != index_.size()) {
        LOGE("World pack index truncated");
        close();
        return false;
    }
    LOGI("World pack: %dx%d tiles of %d quads at %.0f m", tilesX_, tilesZ_, tileQuads_, spacing_);
    return true;
}

bool WorldPack::hasTile(int tx, int tz) const {
    if (tx < 0 || tz < 0 || tx >= tilesX_ || tz >= tilesZ_) return false;
    return index_[(size_t)tz * tilesX_ + tx].size > 0;
}

bool WorldPack::loadTile(int tx, int tz, WorldTileData& out) {
    if (!file_ || !hasTile(tx, tz)) return false;
    const Entry& e = index_[(size_t)tz * tilesX_ + tx];
    std::vector<uint8_t> comp(e.size);
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (std::fseek(file_, (long)e.offset, SEEK_SET) != 0 ||
            std::fread(comp.data(), 1, comp.size(), file_) != comp.size())
            return false;
    }
    const int side = tileQuads_ + 1;
    const size_t n = (size_t)side * side;
    const int layers = version_ >= 2 ? 3 : 2;
    std::vector<uint16_t> raw(n * layers);
    uLongf rawSize = (uLongf)(raw.size() * 2);
    if (uncompress((Bytef*)raw.data(), &rawSize, comp.data(), (uLong)comp.size()) != Z_OK ||
        rawSize != raw.size() * 2)
        return false;
    out.height.resize(n);
    out.water.resize(n);
    out.region.assign(n, kRegionForest);
    // Rows are delta-coded: each value is stored as the difference from its left neighbour.
    for (int layer = 0; layer < layers; ++layer) {
        const uint16_t* src = raw.data() + layer * n;
        for (int r = 0; r < side; ++r) {
            uint16_t acc = 0;
            for (int c = 0; c < side; ++c) {
                acc = (uint16_t)(acc + src[r * side + c]);
                size_t i = (size_t)r * side + c;
                if (layer == 0) out.height[i] = base_ + acc * quant_;
                else if (layer == 1) out.water[i] = acc ? base_ + acc * quant_ : 0.0f;
                else out.region[i] = (uint8_t)std::min<int>(acc, kRegionCount - 1);
            }
        }
    }
    return true;
}

}  // namespace rpg
