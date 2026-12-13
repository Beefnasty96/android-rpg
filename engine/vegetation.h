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

// Every kind of prop. Trees come in species: a few that grow everywhere, then five or six
// native to each biome. Meshes are built at startup (prop_meshes.cpp), so adding a species
// costs no download, only an entry here, a builder and a line in the biome's species table.
enum PropType : uint32_t {
    kPropBush = 0,
    kPropRock,
    // Found in every biome.
    kTreeOak,           // wayside oak: gnarled, broad
    kTreeWandererPine,  // tall bare trunk, flat clumps of needles on top
    kTreeSnag,          // dead, bare tree
    // Forest (Elderwood).
    kTreeFir,
    kTreeMaple,
    kTreeBirch,
    kTreeBeech,
    kTreeElm,
    kTreeElder,         // rare ancient giant
    // Plains (Sunmeadows).
    kTreePoplar,
    kTreeBlossom,
    kTreeHawthorn,
    kTreeChestnut,
    kTreeGoldAsh,
    // Arctic.
    kTreeFrostSpruce,
    kTreeKrummholz,
    kTreeLarch,
    kTreeWhitewood,
    kTreeIcebloom,      // crystal tree that glows faintly
    kTreeJuniper,
    // Mountains.
    kTreeCragPine,
    kTreeBristlecone,
    kTreeStoneCedar,
    kTreeRowan,
    kTreeEmberleaf,
    // Desert.
    kTreeColumnCactus,
    kTreeSpikecrown,
    kTreeDatePalm,
    kTreeJugtree,
    kTreeThornAcacia,
    kTreePaddleCactus,
    // Swamp.
    kTreeCypress,
    kTreeWillow,
    kTreeMangrove,
    kTreeMossOak,
    kTreeTupelo,
    // Jungle.
    kTreeKapok,
    kTreeCoconutPalm,
    kTreeBanyan,
    kTreeFern,
    kTreeBamboo,
    kTreeFlameTree,
    // Mushroom forest (Sporehollow): giant fungi.
    kTreeParasol,
    kTreeShelfTower,
    kTreePuffball,
    kTreeMorel,
    kTreeInkcap,
    kTreeGlowcap,       // glowing caps
    // Small plants and mushrooms you can pick for alchemy: one type per entry of the plant
    // table in alchemy.cpp (kPlantFirst + plant index).
    kPlantFirst
};
constexpr uint32_t kPlantTypes = 80;  // == kPlantCount in alchemy.h
constexpr uint32_t kPropTypeCount = kPlantFirst + kPlantTypes;
inline bool isPlantType(uint32_t t) { return t >= kPlantFirst && t < kPropTypeCount; }

// Fixed facts about each prop type.
struct PropInfo {
    const char* name;
    float height;       // metres at scale 1 (for culling bounds)
    float trunk;        // collision radius at scale 1 (0 = walk through)
    float drawDistance; // metres
    uint8_t wind;       // how much it sways, 0..255
    bool small;         // two detail levels only, drawn per cell when past 90 m
};
const PropInfo& propInfo(uint32_t t);
// Small props get two detail levels and are drawn per cell, not per sub-block, when far.
inline bool isSmallProp(uint32_t t) { return propInfo(t).small; }
// Every prop type comes in six models (variants) that differ in shape, size, lean and branch
// layout, so neighbouring trees of one species don't look alike. A "model" is type * 3 + variant;
// cells sort their instances by model and the renderer draws one mesh per model.
constexpr uint32_t kPropVariants = 6;
constexpr uint32_t kPropModelCount = kPropTypeCount * kPropVariants;
inline uint32_t propModel(uint32_t type, uint32_t variant) { return type * kPropVariants + variant; }
inline uint32_t propTypeOfModel(uint32_t model) { return model / kPropVariants; }
// Height and width of each model against the base design: 1 tall and slim, 2 short and wide,
// 3 wind-bent, 4 young and slender, 5 old and broad (keep in sync with shaders/props.vert).
constexpr float kVariantHeight[kPropVariants] = {1.0f, 1.2f, 0.84f, 1.05f, 1.1f, 0.95f};
constexpr float kVariantWidth[kPropVariants] = {1.0f, 0.84f, 1.2f, 1.0f, 0.74f, 1.35f};
// Plants use their six models differently: 0-2 are three looks of the plant, 3-5 the same three
// looks once picked (flowers, berries or caps gone, leaves cut back).
constexpr uint32_t kPickedVariant = 3;
// The farthest any prop is drawn.
constexpr float kMaxPropDistance = 2000.0f;
constexpr int kPropLods = 3;             // 0 = close-up detail ... 2 = far away
constexpr int kPropSubBlocks = 4;        // each cell is split 4 x 4 for finer culling / LOD
constexpr int kPropSubBlockCount = kPropSubBlocks * kPropSubBlocks;
// A cell's instances are sorted by type, then sub-block, then model variant, so the three
// models of a species in one sub-block (or in the whole cell) sit next to each other.
inline uint32_t propBucket(uint32_t type, uint32_t subBlock, uint32_t variant) {
    return (type * kPropSubBlockCount + subBlock) * kPropVariants + variant;
}
// The detail level from which a species' three models share one mesh (small props have two
// levels, the rest three).
inline int sharedPropLod(bool small) { return small ? 1 : kPropLods - 1; }

struct PropVertex {
    float pos[3];
    int8_t normal[4];   // xyz normal (snorm), w = ambient occlusion 0..127
    uint8_t color[4];   // rgb sRGB colour (x2 in the shader), a = texture layer
};

struct PropMesh {
    std::vector<PropVertex> vertices;
    std::vector<uint16_t> indices;
};

// Builds the low-poly mesh library: meshes[model][lod].
void buildPropMeshes(PropMesh meshes[kPropModelCount][kPropLods]);

struct PropInstance {
    float pos[3];
    float rotation;     // radians around the vertical axis
    float scale;
    uint8_t tint[4];    // rgb colour multiplier (128 = 1.0) for leaves; a unused
    uint8_t extra[4];   // x wind sway 0..255, y draw distance / 16 m, z model variant, w unused
};
static_assert(sizeof(PropInstance) == 28, "instance layout is shared with the shader");

// A pickable plant in a cell (it is also one of the cell's instances).
struct PlantSpot {
    float pos[3];       // cell-relative, like instances
    float size;         // metres tall at this instance's scale
    uint32_t plant;     // index into the plant table (alchemy.h)
    uint64_t key;       // stable id across sessions and devices, for the picked list
    bool picked;
};

struct PropCell {
    int cx = 0, cz = 0;
    uint32_t version = 0;  // changes when a plant in it is picked or grows back
    // Sorted by propBucket (type, sub-block, variant). Range of a bucket k is
    // [ranges[k], ranges[k + 1]).
    std::vector<PropInstance> instances;  // positions relative to the cell corner (y absolute)
    uint32_t ranges[kPropModelCount * kPropSubBlockCount + 1] = {};
    Vec3 boundsMin, boundsMax;  // relative to the cell corner
    std::vector<float> colliders;  // x, z, radius triples, cell-relative (trunks and big rocks)
    std::vector<PlantSpot> plants;
    uint64_t lastUse = 0;

    uint32_t typeBegin(uint32_t t) const { return ranges[propBucket(t, 0, 0)]; }
    uint32_t typeEnd(uint32_t t) const { return ranges[propBucket(t + 1, 0, 0)]; }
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

    // The unpicked plant nearest the line of sight from `eye` along `dir` (unit length), within
    // `reach` metres. Returns false if none. `out` gets the plant and its world position.
    struct PlantHit { uint32_t plant; uint64_t key; DVec3 pos; };
    bool findPlant(const DVec3& eye, const Vec3& dir, float reach, PlantHit& out);
    // Picks a plant: it shows as picked until `regrowSeconds` of game time have passed.
    void pick(uint64_t key, double now);
    // Grows back plants whose time has come (call now and then with the game clock).
    void regrow(double now, double regrowSeconds);
    // Change counter of a cell; differs from a drawn copy's version when it needs re-uploading.
    uint32_t cellVersion(int cx, int cz) const;
    // The picked list, for saving: key and the game time it was picked.
    const std::unordered_map<uint64_t, double>& pickedPlants() const { return picked_; }
    void setPickedPlants(const std::unordered_map<uint64_t, double>& p);

    // Draw distance in meters per type.
    static float drawDistance(PropType t) { return propInfo(t).drawDistance; }

    // Test views: plants the given models (propModel) in a row centred on (x, z), and clears
    // everything else within `clearRadius`. Call before the area's cells are made.
    void addShowcase(double x, double z, const std::vector<uint32_t>& models, float spacing,
                     float clearRadius);

private:
    void generate(PropCell& c) const;
    void evict();

    const Terrain* terrain_ = nullptr;
    float cellSize_ = 1, gridStep_ = 1;
    int cellsX_ = 0, cellsZ_ = 0, perSide_ = 0;
    uint32_t maxPerCell_ = 0;
    uint64_t useCounter_ = 0;
    std::unordered_map<int, PropCell> cache_;
    std::unordered_map<uint64_t, double> picked_;    // plant key -> game time picked
    std::unordered_map<int, uint32_t> versions_;     // cell key -> change counter (absent = 0)
    void touchCell(uint64_t plantKey);
    struct Showcase { double x, z; std::vector<uint32_t> models; float spacing, clear; };
    std::vector<Showcase> showcases_;
};

}  // namespace rpg
