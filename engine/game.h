// Game state shared by all platforms: the world, the player, and the camera.
#pragma once
#include "input.h"
#include "vecmath.h"
#include "renderer.h"
#include "terrain.h"
#include "vegetation.h"

namespace rpg {

struct Player {
    Vec3 pos;           // feet position
    float yaw = 0;      // 0 = north, +east
    float pitch = 0;    // + looks up
    float vy = 0;       // vertical velocity
    bool onGround = true;
    bool swimming = false;
};

class Game {
public:
    bool init(const uint8_t* terrainData, size_t size);
    void update(float dt, const InputState& in);
    FrameInfo frame(float aspect) const;

    const Terrain& terrain() const { return terrain_; }
    Vegetation& vegetation() { return vegetation_; }
    Player& player() { return player_; }

private:
    Terrain terrain_;
    Vegetation vegetation_;
    Player player_;
    float time_ = 0;
};

}  // namespace rpg
