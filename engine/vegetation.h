// Trees, bushes and rocks scattered over the terrain.
//
// The world is cut into square "prop cells" (16 x 16 terrain samples, ~430 m). A cell's
// props are generated on demand from deterministic noise, so nothing is stored on disk
// and both co-op players get the same forest. Cells near the camera are kept in a cache
// for drawing and for trunk collisions.
#pragma once
#include <cstdint>
#include <unordered_map>
#include <vector>

#include "vecmath.h"

namespace rpg {

class Terrain;

enum PropType : uint32_t {
    kPropPine = 0,
    kPropBroadleaf,
    kPropBush,
    kPropRock,
    kPropMushroom,    // giant mushroom (mushroom forest)
    kPropJungleTree,  // tall tree with an umbrella canopy (jungle)
    kPropDeadTree,    // bare, twisted drowned tree (swamp)
    kPropCactus,      // column cactus (desert)
    kPropTypeCount
};
// Small props get two detail levels and are drawn per cell, not per sub-block, when far.
inline bool isSmallProp(uint32_t t) { return t == kPropBush || t == kPropRock || t == kPropCactus; }
constexpr int kPropLods = 3;             // 0 = close-up detail ... 2 = far away
constexpr int kPropSubBlocks = 4;        // each cell is split 4 x 4 for finer culling / LOD
constexpr int kPropSubBlockCount = kPropSubBlocks * kPropSubBlocks;

struct PropVertex {
    float pos[3];
    int8_t normal[4];   // xyz normal (snorm), w = ambient occlusion 0..127
    uint8_t color[4];   // rgb sRGB colour (x2 in the shader), a = texture layer
};

struct PropMesh {
    std::vector<PropVertex> vertices;
    std::vector<uint16_t> indices;
};

// Builds the low-poly mesh library: meshes[type][lod].
void buildPropMeshes(PropMesh meshes[kPropTypeCount][kPropLods]);

struct PropInstance {
    float pos[3];
    float rotation;     // radians around the vertical axis
    float scale;
    uint8_t tint[4];    // rgb colour multiplier (128 = 1.0) for leaves; a unused
    uint8_t extra[4];   // x wind sway 0..255, y draw distance / 16 m, zw unused
};
static_assert(sizeof(PropInstance) == 28, "instance layout is shared with the shader");

struct PropCell {
    int cx = 0, cz = 0;
    // Sorted by type, then by sub-block. Range of (type t, sub-block b) is
    // [ranges[t * kPropSubBlockCount + b], ranges[t * kPropSubBlockCount + b + 1]).
    std::vector<PropInstance> instances;  // positions relative to the cell corner (y absolute)
    uint32_t ranges[kPropTypeCount * kPropSubBlockCount + 1] = {};
    Vec3 boundsMin, boundsMax;  // relative to the cell corner
    std::vector<float> colliders;  // x, z, radius triples, cell-relative (trunks and big rocks)
    uint64_t lastUse = 0;

    uint32_t typeBegin(uint32_t t) const { return ranges[t * kPropSubBlockCount]; }
    uint32_t typeEnd(uint32_t t) const { return ranges[(t + 1) * kPropSubBlockCount]; }
};

class Vegetation {
public:
    void init(const Terrain* terrain);

    float cellSize() const { return cellSize_; }
    int cellsX() const { return cellsX_; }
    int cellsZ() const { return cellsZ_; }
    // World-space x/z of a cell's minimum corner.
    double cellOriginX(int cx) const;
    double cellOriginZ(int cz) const;
    // Largest number of instances a cell can hold.
    uint32_t maxPerCell() const { return maxPerCell_; }

    // Whether a cell can be generated now (its terrain tile is loaded).
    bool cellReady(int cx, int cz) const;
    // Returns the cell's props, generating them the first time. Cells whose terrain isn't
    // loaded yet come back empty and are not cached.
    const PropCell& cell(int cx, int cz);

    // Pushes a walker of the given radius out of tree trunks and boulders.
    void collide(double& x, double& z, float radius);

    // Draw distance in meters per type.
    static float drawDistance(PropType t);

private:
    void generate(PropCell& c) const;
    void evict();

    const Terrain* terrain_ = nullptr;
    float cellSize_ = 1, gridStep_ = 1;
    int cellsX_ = 0, cellsZ_ = 0, perSide_ = 0;
    uint32_t maxPerCell_ = 0;
    uint64_t useCounter_ = 0;
    std::unordered_map<int, PropCell> cache_;
};

}  // namespace rpg
