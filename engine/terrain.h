// Streaming heightfield terrain for the whole island world.
//
// The world pack (tools/island/build_island.py) stores 256 x 256 quad tiles at 30 m spacing
// (7.68 km per tile). Terrain keeps the tiles around the player in memory, loading new
// ones on a background thread as the player moves, and builds their render meshes.
//
// World coordinates are doubles in metres from the world's north-west corner:
// x grows east, z grows south, y is height above sea level. Mesh vertices are stored
// relative to their tile's corner so they stay precise in float.
#pragma once
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "vecmath.h"
#include "world_pack.h"

namespace rpg {

// Each tile is split into square chunks so the renderer can cull and pick a level of detail.
constexpr int kChunkQuads = 64;                       // quads per chunk side
constexpr int kChunkVerts = kChunkQuads + 1;          // 65 vertices per side
constexpr int kChunkGridVerts = kChunkVerts * kChunkVerts;
constexpr int kChunkSkirtVerts = 4 * kChunkVerts;     // hides cracks between LODs
constexpr int kChunkTotalVerts = kChunkGridVerts + kChunkSkirtVerts;

// Texture coordinates in the shaders wrap every kTexturePeriod metres, which equals one
// tile, so tile-local positions give seamless textures across the whole world.
constexpr double kTexturePeriod = 7680.0;

struct TerrainVertex {
    float pos[3];         // x, z relative to the tile corner; y absolute height
    int8_t normal[4];     // xyz = normal (snorm), w = sand amount (snorm 0..127)
    uint8_t material[4];   // unorm: forest floor, dry grass, dirt, lush grass (see biome.h)
    uint8_t material2[4];  // unorm: snow, desert sand, swamp mud, fungal moss
    uint8_t material3[4];  // unorm: x bare rock, y region id / 255, zw unused
};

struct TerrainChunk {
    Vec3 boundsMin, boundsMax;  // tile-local
    uint32_t firstVertex;       // into the tile's vertex array
};

struct WaterVertex {
    float pos[3];  // tile-local, like TerrainVertex
    float depth;   // metres of water below the surface here (negative just past the shore)
};

struct TerrainTile {
    int tx = 0, tz = 0;
    DVec3 origin;      // world position of the tile's north-west corner (y = 0)
    uint64_t id = 0;   // unique per load, so the renderer can tell reloads apart
    int side = 257;    // samples per side
    std::vector<float> height, water;
    std::vector<uint8_t> sand;
    std::vector<uint8_t> region;  // Region id per sample
    std::vector<uint8_t> roadInfo, roadDist;  // see WorldTileData
    // Mesh data for the renderer.
    std::vector<TerrainVertex> vertices;
    std::vector<TerrainChunk> chunks;
    std::vector<WaterVertex> waterVertices;
    std::vector<uint32_t> waterIndices;
};

class Terrain {
public:
    ~Terrain();
    bool open(const std::string& packPath);

    float spacing() const { return spacing_; }
    double tileSize() const { return tileSize_; }
    int tilesX() const { return tilesX_; }
    int tilesZ() const { return tilesZ_; }
    double sizeX() const { return tilesX_ * tileSize_; }
    double sizeZ() const { return tilesZ_ * tileSize_; }

    // Call once per frame with the player's position: queues nearby tiles for loading,
    // adds tiles the loader finished, and drops far ones.
    void update(double x, double z);
    // Loads the tile under (x, z) right now if it isn't resident yet.
    void ensureLoaded(double x, double z);
    bool isLoaded(double x, double z) const;

    float heightAt(double x, double z) const;  // bilinear ground height in metres
    float waterAt(double x, double z) const;   // water surface height, or -1e9 when dry
    float sandAt(double x, double z) const;    // shoreline sand amount 0..1
    float slopeAt(double x, double z) const;   // 1 - normal.y: 0 flat, ~0.3 steep
    uint8_t regionAt(double x, double z) const;  // Region id (biome.h) of the nearest sample
    // Distance from the edge of the nearest road in metres (negative = on the road), or a
    // large value where there is none. Interpolated like the terrain mesh, so it matches the
    // road drawn on the ground.
    float roadEdgeDistance(double x, double z) const;
    bool inClearing(double x, double z) const;  // a settlement spot: no trees or bushes

    DVec3 spawn() const;
    float spawnYaw() const { return spawnYaw_; }

    const std::unordered_map<int, std::shared_ptr<TerrainTile>>& tiles() const { return tiles_; }
    // Low-resolution whole-island heights for the far distance (empty for older packs).
    const WorldOverview& overview() const { return overview_; }

private:
    int key(int tx, int tz) const { return tz * tilesX_ + tx; }
    std::shared_ptr<TerrainTile> buildTile(int tx, int tz);
    const TerrainTile* tileAt(int tx, int tz) const;
    float sample(int gx, int gz, int layer) const;  // global sample index, 0 = height 1 = water
    void workerLoop();

    WorldPack pack_;
    WorldOverview overview_;
    float spacing_ = 30;
    double tileSize_ = 7680;
    int tileQuads_ = 256, tilesX_ = 0, tilesZ_ = 0;
    float spawnX_ = 0, spawnZ_ = 0, spawnYaw_ = 0;
    uint64_t nextId_ = 1;  // guarded by mutex_

    std::unordered_map<int, std::shared_ptr<TerrainTile>> tiles_;  // main thread only

    // Background loader.
    std::thread worker_;
    std::mutex mutex_;
    std::condition_variable cv_;
    std::deque<int> requests_;                         // tile keys, nearest first
    std::vector<int> pending_;                         // requested or loading
    std::vector<std::shared_ptr<TerrainTile>> done_;
    bool quit_ = false;
};

}  // namespace rpg
