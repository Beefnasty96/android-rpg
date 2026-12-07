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
};

}  // namespace rpg
