// Game state shared by all platforms: the world, the player, and the camera.
#pragma once
#include <string>

#include "input.h"
#include "vecmath.h"
#include "renderer.h"
#include "terrain.h"
#include "vegetation.h"

namespace rpg {

struct Player {
    DVec3 pos;          // feet position, world metres (see terrain.h)
    float yaw = 0;      // 0 = north, +east
    float pitch = 0;    // + looks up
    float vy = 0;       // vertical velocity
    bool onGround = true;
    bool swimming = false;
    bool flying = false;
    float altitude = 0;  // height above the ground or water (updated every frame)
};

class Game {
public:
    // packPath: the world pack (.mwp) from tools/island/build_island.py.
    bool init(const std::string& packPath);
    void update(float dt, const InputState& in);
    FrameInfo frame(float aspect) const;

    const Terrain& terrain() const { return terrain_; }
    Terrain& terrain() { return terrain_; }
    Vegetation& vegetation() { return vegetation_; }
    Player& player() { return player_; }
    DVec3 spawnPoint() const { return spawn_; }
    float spawnYaw() const { return spawnYaw_; }

private:
    DVec3 findSpawn(const DVec3& near);
    void flyUpdate(float dt, const InputState& in, float mx, float my, const Vec3& fwd, const Vec3& right);

    Terrain terrain_;
    Vegetation vegetation_;
    Player player_;
    DVec3 spawn_;
    float spawnYaw_ = 0;
    float time_ = 0;
};

}  // namespace rpg
