// Game state shared by all platforms: the world, the player, and the camera.
#pragma once
#include <string>
#include <vector>

#include "alchemy.h"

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
    float health = 100, magicka = 100, stamina = 100;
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

    // ---- Alchemy and the HUD (game_ui.cpp) ----
    Satchel& satchel() { return satchel_; }
    const std::vector<ActiveEffect>& activeEffects() const { return effects_; }
    // Fills `ui` with the HUD, or the satchel screen when it is open, for a screen w x h pixels.
    void buildUi(UiBatch& ui, float w, float h);
    // Whether a touch-screen tap at (x, y) (pixels, as in buildUi) belongs to the UI rather
    // than meaning "jump".
    bool uiWantsTap(float x, float y) const;
    bool menuOpen() const { return menuOpen_; }
    void openMenu(bool open) { menuOpen_ = open; }
    // The plant under the crosshair, if any.
    bool hasTarget() const { return hasTarget_; }
    // Saving: the satchel, picked plants, stats and the game clock, as text.
    std::string saveState() const;
    void loadState(const std::string& s);
    // Plants grow back after this much play time.
    static constexpr double kRegrowSeconds = 3600.0;

private:
    // game_ui.cpp
    void updateMenu(const InputState& in);
    void updateEffects(float dt);
    void applyEffects(const std::vector<ActiveEffect>& fx);
    void pickTarget();
    void pressButton(int id);
    void toast(const std::string& text);
    float effectMagnitude(Effect e) const;
    float maxHealth() const;
    float maxMagicka() const;
    std::vector<uint32_t> menuItems() const;  // ingredients you have, or potion indices

    DVec3 findSpawn(const DVec3& near);
    void flyUpdate(float dt, const InputState& in, float mx, float my, const Vec3& fwd, const Vec3& right);

    Terrain terrain_;
    Vegetation vegetation_;
    Player player_;
    DVec3 spawn_;
    float spawnYaw_ = 0;
    float time_ = 0;
    double clock_ = 0;  // play time in seconds (saved), drives plant regrowth

    Satchel satchel_;
    std::vector<ActiveEffect> effects_;
    bool hasTarget_ = false;
    Vegetation::PlantHit target_{};
    double nextRegrowCheck_ = 0;
    struct Toast { std::string text; float age; };
    std::vector<Toast> toasts_;
    bool menuOpen_ = false;
    int tab_ = 0;       // 0 ingredients, 1 potions
    int cursor_ = 0, scroll_ = 0;
    std::vector<uint32_t> mortar_;  // ingredients chosen for brewing
    bool touchMode_ = false;
    struct Button { float x, y, w, h; int id; };
    std::vector<Button> buttons_;   // laid out by the last buildUi, for taps
};

}  // namespace rpg
