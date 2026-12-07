// Reads the Michigan world pack (.mwp) written by tools/build_world.py: a grid of
// 256 x 256 quad terrain tiles (30 m spacing), each zlib-compressed on its own so the
// game can load just the tiles around the player.
#pragma once
#include <cstdint>
#include <cstdio>
#include <mutex>
#include <string>
#include <vector>

namespace rpg {

struct WorldTileData {
    std::vector<float> height;  // (quads+1)^2 samples, metres above sea level
    std::vector<float> water;   // water surface height, 0 = dry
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

private:
    struct Entry { uint64_t offset; uint32_t size; uint32_t flags; };
    std::FILE* file_ = nullptr;
    std::mutex mutex_;
    std::vector<Entry> index_;
    int tileQuads_ = 256, tilesX_ = 0, tilesZ_ = 0;
    float spacing_ = 30, base_ = 0, quant_ = 0.05f;
    float spawnX_ = 0, spawnZ_ = 0, spawnYaw_ = 0;
};

}  // namespace rpg
