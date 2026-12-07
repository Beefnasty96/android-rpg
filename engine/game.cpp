#include "game.h"

#include <algorithm>
#include <cmath>

namespace rpg {

namespace {
constexpr float kEyeHeight = 1.7f;
constexpr float kWalkSpeed = 4.5f;    // m/s
constexpr float kSprintSpeed = 9.0f;
constexpr float kTravelSpeed = 80.0f;  // debug travel for exploring the big map
constexpr float kSwimSpeed = 2.5f;
constexpr float kGravity = 18.0f;
constexpr float kJumpSpeed = 6.0f;
constexpr float kStickTurnRate = 2.6f;  // rad/s at full stick
constexpr float kSwimDepth = 1.3f;      // water deeper than this means swimming
constexpr float kPlayerRadius = 0.35f;  // for bumping into tree trunks and boulders

Vec3 srgb(float r, float g, float b) {
    return {std::pow(r, 2.2f), std::pow(g, 2.2f), std::pow(b, 2.2f)};
}
}  // namespace

bool Game::init(const uint8_t* data, size_t size) {
    if (!terrain_.load(data, size)) return false;
    vegetation_.init(&terrain_);
    player_.pos = terrain_.spawn();
    player_.yaw = terrain_.spawnYaw();
    player_.pitch = -0.05f;
    return true;
}

void Game::update(float dt, const InputState& in) {
    dt = std::min(dt, 0.1f);
    time_ += dt;
    Player& p = player_;

    // Look
    p.yaw += in.lookX * kStickTurnRate * dt + in.lookDeltaYaw;
    p.pitch += in.lookY * kStickTurnRate * 0.7f * dt + in.lookDeltaPitch;
    p.pitch = std::clamp(p.pitch, -1.45f, 1.45f);
    if (p.yaw > kPi) p.yaw -= 2 * kPi;
    if (p.yaw < -kPi) p.yaw += 2 * kPi;

    // Move relative to where the player faces.
    float mx = in.moveX, my = in.moveY;
    float mag = std::sqrt(mx * mx + my * my);
    if (mag > 1) { mx /= mag; my /= mag; }
    Vec3 fwd{std::sin(p.yaw), 0, -std::cos(p.yaw)};
    Vec3 right{std::cos(p.yaw), 0, std::sin(p.yaw)};
    float speed = in.travel ? kTravelSpeed : p.swimming ? kSwimSpeed
                : in.sprint ? kSprintSpeed : kWalkSpeed;
    if (in.travel && p.swimming) speed = kTravelSpeed;
    Vec3 move = (fwd * my + right * mx) * (speed * dt);
    Vec3 next = p.pos + move;

    // Keep inside the map.
    float ex = terrain_.halfExtentX() - 1, ez = terrain_.halfExtentZ() - 1;
    next.x = std::clamp(next.x, -ex, ex);
    next.z = std::clamp(next.z, -ez, ez);

    // Tree trunks and big rocks block walking (travel mode flies straight through).
    if (!in.travel) vegetation_.collide(next.x, next.z, kPlayerRadius);

    // Very steep slopes block walking (but not travel mode).
    float ground = terrain_.heightAt(next.x, next.z);
    float curGround = terrain_.heightAt(p.pos.x, p.pos.z);
    float horiz = length(Vec3{next.x - p.pos.x, 0, next.z - p.pos.z});
    if (!in.travel && p.onGround && horiz > 1e-4f && (ground - curGround) / horiz > 1.6f) {
        next.x = p.pos.x;
        next.z = p.pos.z;
        ground = curGround;
    }
    p.pos.x = next.x;
    p.pos.z = next.z;

    float waterLevel = terrain_.waterAt(p.pos.x, p.pos.z);
    p.swimming = waterLevel - ground > kSwimDepth;

    if (p.swimming) {
        // Float with the head above the surface.
        float target = waterLevel - kEyeHeight + 0.35f;
        p.pos.y += (target - p.pos.y) * std::min(1.0f, dt * 6.0f);
        p.vy = 0;
        p.onGround = false;
        if (p.pos.y < ground) p.pos.y = ground;
    } else {
        if (in.jump && p.onGround) {
            p.vy = kJumpSpeed;
            p.onGround = false;
        }
        p.vy -= kGravity * dt;
        p.pos.y += p.vy * dt;
        if (p.pos.y <= ground) {
            p.pos.y = ground;
            p.vy = 0;
            p.onGround = true;
        } else if (p.onGround && p.pos.y - ground < 0.6f) {
            p.pos.y = ground;  // stick to the ground walking downhill
            p.vy = 0;
        } else {
            p.onGround = false;
        }
    }
}

FrameInfo Game::frame(float aspect) const {
    FrameInfo f;
    Vec3 eye = player_.pos + Vec3{0, kEyeHeight, 0};
    Mat4 view = viewFromYawPitch(eye, player_.yaw, player_.pitch);
    Mat4 proj = perspectiveReverseZ(70.0f * kPi / 180.0f, aspect, 0.1f);
    f.viewProj = proj * view;
    f.camPos = eye;
    // Late-afternoon sun from the south-west, over Lake Michigan.
    f.sunDir = normalize(Vec3{-0.55f, 0.42f, 0.45f});
    f.fogColor = srgb(0.66f, 0.71f, 0.76f);
    f.zenithColor = srgb(0.33f, 0.50f, 0.74f);
    f.time = time_;
    f.fogStart = 300.0f;
    f.fogEnd = 4000.0f;
    return f;
}

}  // namespace rpg
