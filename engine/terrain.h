// Heightfield terrain built from real elevation data (.mtl files from tools/make_tile.py).
#pragma once
#include <cstdint>
#include <vector>

#include "vecmath.h"

namespace rpg {

// Terrain is split into square chunks so the renderer can cull and pick a level of detail.
constexpr int kChunkQuads = 64;                       // quads per chunk side
constexpr int kChunkVerts = kChunkQuads + 1;          // 65 vertices per side
constexpr int kChunkGridVerts = kChunkVerts * kChunkVerts;
constexpr int kChunkSkirtVerts = 4 * kChunkVerts;     // hides cracks between LODs
constexpr int kChunkTotalVerts = kChunkGridVerts + kChunkSkirtVerts;

struct TerrainVertex {
    float pos[3];
    int8_t normal[4];     // xyz = normal (snorm), w = sand amount (snorm 0..127)
    uint8_t material[4];  // unorm: x forest floor, y dry grass, z dirt, w unused (see biome.h)
};

struct TerrainChunk {
    Vec3 boundsMin, boundsMax;
    uint32_t firstVertex;  // into the shared vertex array
};

struct WaterVertex {
    float pos[3];
};

class Terrain {
public:
    bool load(const uint8_t* data, size_t size);

    int width() const { return w_; }
    int height() const { return h_; }
    float spacing() const { return spacing_; }
    // World-space extent: x and z both go from -halfExtent to +halfExtent.
    float halfExtentX() const { return (w_ - 1) * spacing_ * 0.5f; }
    float halfExtentZ() const { return (h_ - 1) * spacing_ * 0.5f; }

    float heightAt(float x, float z) const;  // bilinear ground height in meters
    float waterAt(float x, float z) const;   // water surface height, or -1e9 when dry
    float sandAt(float x, float z) const;    // shoreline sand amount 0..1
    float slopeAt(float x, float z) const;   // 1 - normal.y: 0 flat, ~0.3 steep

    Vec3 spawn() const { return spawn_; }
    float spawnYaw() const { return spawnYaw_; }

    // Mesh data for the renderer.
    std::vector<TerrainVertex> vertices;
    std::vector<TerrainChunk> chunks;
    std::vector<WaterVertex> waterVertices;
    std::vector<uint32_t> waterIndices;

private:
    float sample(int x, int z) const;
    float water(int x, int z) const;
    void buildChunks();
    void buildWater();

    int w_ = 0, h_ = 0;
    float spacing_ = 1, base_ = 0;
    std::vector<float> heights_;
    std::vector<float> water_;  // 0 = dry
    std::vector<uint8_t> sand_;
    std::vector<uint8_t> material_;  // 4 bytes per sample, same layout as TerrainVertex
    Vec3 spawn_;
    float spawnYaw_ = 0;
};

}  // namespace rpg
