// Reads the world pack (.mwp) written by tools/island/build_island.py: a grid of
// 256 x 256 quad terrain tiles (30 m spacing), each zlib-compressed on its own so the
// game can load just the tiles around the player. Version 2 packs also store a region
// (biome) id per sample; version 1 packs read as all forest.
#pragma once
#include <cstdint>
#include <cstdio>
#include <mutex>
#include <string>
#include <vector>

namespace rpg {

// Whole-island overview at low resolution (for the far distance seen when flying).
struct WorldOverview {
    int width = 0, height = 0;
    float spacing = 0;            // metres between samples
    std::vector<float> height_;   // width * height samples, row-major (z rows)
    std::vector<float> water;     // water surface, 0 = dry
    std::vector<uint8_t> region;
};

struct WorldTileData {
    std::vector<float> height;  // (quads+1)^2 samples, metres above sea level
    std::vector<float> water;   // water surface height, 0 = dry
    std::vector<uint8_t> region;  // Region id per sample (biome.h)
    // Version 3 packs: roads and settlement spots, per sample.
    std::vector<uint8_t> roadInfo;  // bit 0 settlement clearing, bits 1-3 road code (0 none,
                                    // 1 track, 2 regional road, 3 mountain pass, 4 Crown road)
    std::vector<uint8_t> roadDist;  // signed distance from the road's centre line, half metres + 128
};

class WorldPack {
public:
    ~WorldPack();
    bool open(const std::string& path);
    void close();
    bool isOpen() const { return file_ != nullptr; }

    int tileQuads() const { return tileQuads_; }
    float spacing() const { return spacing_; }
    int tilesX() const { return tilesX_; }
    int tilesZ() const { return tilesZ_; }
    double tileSize() const { return (double)tileQuads_ * spacing_; }
    float spawnX() const { return spawnX_; }
    float spawnZ() const { return spawnZ_; }
    float spawnYaw() const { return spawnYaw_; }
    bool hasTile(int tx, int tz) const;

    // Thread-safe. Returns false for missing tiles or read / decompression errors.
    bool loadTile(int tx, int tz, WorldTileData& out);
    // False if the pack has no overview (older packs).
    bool loadOverview(WorldOverview& out);

private:
    struct Entry { uint64_t offset; uint32_t size; uint32_t flags; };
    std::FILE* file_ = nullptr;
    std::mutex mutex_;
    std::vector<Entry> index_;
    int tileQuads_ = 256, tilesX_ = 0, tilesZ_ = 0;
    float spacing_ = 30, base_ = 0, quant_ = 0.05f;
    float spawnX_ = 0, spawnZ_ = 0, spawnYaw_ = 0;
    int version_ = 1;
    uint32_t overviewOffset_ = 0;
};

}  // namespace rpg
