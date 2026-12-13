// Per-frame player input, filled by the platform layer (gamepad / touch / keyboard).
#pragma once

namespace rpg {

struct InputState {
    // Movement stick, -1..1. moveY > 0 means forward.
    float moveX = 0, moveY = 0;
    // Look stick, -1..1 (turn rate, used by gamepads).
    float lookX = 0, lookY = 0;
    // Look drag accumulated since last frame, in radians (used by touch).
    float lookDeltaYaw = 0, lookDeltaPitch = 0;
    bool jump = false;    // edge-triggered: true for one frame
    bool sprint = false;  // held
    bool travel = false;  // held: very fast "debug travel" speed for exploring
    bool flyToggle = false;  // edge-triggered: switch flying on / off
    bool ascend = false, descend = false;  // held: straight up / down while flying

    // Edge-triggered (true for one frame):
    bool interact = false;  // pick the plant you're looking at (gamepad X)
    bool menu = false;      // open / close the satchel (gamepad Start or Select)
    // In menus: d-pad or a flick of the stick (-1, 0, 1), confirm (A), back (B), use (Y),
    // brew (X arrives as `interact`).
    int navX = 0, navY = 0;
    bool confirm = false, back = false, use = false;
    // A quick tap on the touch screen, in pixels of the render size (see Game::uiWantsTap).
    bool tap = false;
    float tapX = 0, tapY = 0;
    bool touchMode = false;  // the last input came from the touch screen: show touch buttons
};

}  // namespace rpg
