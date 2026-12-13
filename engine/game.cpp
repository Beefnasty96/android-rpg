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
constexpr float kFlyCeiling = 20000.0f;  // metres above sea level

Vec3 srgb(float r, float g, float b) {
    return {std::pow(r, 2.2f), std::pow(g, 2.2f), std::pow(b, 2.2f)};
}
}  // namespace

// The pack's spawn is a rough location. Pick the highest dry spot within ~2 km of it
// that still has water within ~600 m: a lakeside rise with a view.
DVec3 Game::findSpawn(const DVec3& near) {
    DVec3 best = near;
    float bestScore = -1e9f;
    const double step = 30.0;
    for (int j = -70; j <= 70; ++j)
        for (int i = -70; i <= 70; ++i) {
            double x = near.x + i * step, z = near.z + j * step;
            if (!terrain_.isLoaded(x, z)) continue;
            float h = terrain_.heightAt(x, z);
            if (terrain_.waterAt(x, z) > h - 1.0f || terrain_.slopeAt(x, z) > 0.2f) continue;
            int view = -1;
            for (int k = 0; k < 8 && view < 0; ++k) {
                double a = k * kPi / 4;
                if (terrain_.waterAt(x + std::cos(a) * 600, z + std::sin(a) * 600) > -1e8f) view = k;
            }
            if (view < 0) continue;
            float score = h - 0.002f * (float)std::hypot(x - near.x, z - near.z);
            if (score > bestScore) {
                bestScore = score;
                best = DVec3{x, h, z};
                // Face the water (yaw 0 looks towards -z, +yaw turns towards +x).
                double a = view * kPi / 4;
                spawnYaw_ = (float)std::atan2(std::cos(a), -std::sin(a));
            }
        }
    return best;
}

bool Game::init(const std::string& packPath) {
    if (!terrain_.open(packPath)) return false;
    vegetation_.init(&terrain_);
    DVec3 s = terrain_.spawn();
    spawnYaw_ = terrain_.spawnYaw();
    terrain_.ensureLoaded(s.x, s.z);
    terrain_.update(s.x, s.z);
    // A spawn on a road (version 3 packs) is used as it is; older packs give a rough spot
    // that is refined to a lakeside rise.
    if (terrain_.roadEdgeDistance(s.x, s.z) < 0.0f)
        spawn_ = DVec3{s.x, terrain_.heightAt(s.x, s.z), s.z};
    else
        spawn_ = findSpawn(s);
    player_.pos = spawn_;
    player_.yaw = spawnYaw_;
    player_.pitch = -0.05f;
    return true;
}

void Game::update(float dt, const InputState& in) {
    dt = std::min(dt, 0.1f);
    time_ += dt;
    Player& p = player_;
    touchMode_ = in.touchMode;
    for (Toast& t : toasts_) t.age += dt;
    while (!toasts_.empty() && toasts_.front().age > 4.0f) toasts_.erase(toasts_.begin());

    // The satchel screen pauses the game.
    if (in.menu) {
        menuOpen_ = !menuOpen_;
        mortar_.clear();
    }
    if (menuOpen_) {
        updateMenu(in);
        return;
    }
    clock_ += dt;
    if (in.tap)
        for (const Button& b : buttons_)
            if (in.tapX >= b.x && in.tapX < b.x + b.w && in.tapY >= b.y && in.tapY < b.y + b.h) {
                pressButton(b.id);
                break;
            }
    updateEffects(dt);
    // After moving: what plant is under the crosshair, picking it, and plants growing back.
    auto afterMove = [&]() {
        hasTarget_ = false;
        if (!p.flying && !p.swimming) {
            float cp = std::cos(p.pitch);
            Vec3 look{std::sin(p.yaw) * cp, std::sin(p.pitch), -std::cos(p.yaw) * cp};
            hasTarget_ = vegetation_.findPlant(p.pos + DVec3{0, kEyeHeight, 0}, look, 3.3f, target_);
        }
        if (in.interact && hasTarget_) pickTarget();
        if (clock_ >= nextRegrowCheck_) {
            vegetation_.regrow(clock_, kRegrowSeconds);
            nextRegrowCheck_ = clock_ + 5.0;
        }
    };
    const bool paralysed = effectMagnitude(kParalysis) > 0;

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

    if (in.flyToggle) {
        p.flying = !p.flying;
        p.vy = 0;
        if (p.flying) {
            p.pos.y += 2.0;  // lift off
        } else if (p.altitude > 20.0f) {
            // Landing from high up: drop straight down rather than a long fall.
            float floor = std::max(terrain_.heightAt(p.pos.x, p.pos.z), terrain_.waterAt(p.pos.x, p.pos.z));
            p.pos.y = floor + 1.0f;
        }
    }
    if (p.flying) {
        flyUpdate(dt, in, mx, my, fwd, right);
        afterMove();
        return;
    }
    if (paralysed) mx = my = 0;
    float speed = in.travel ? kTravelSpeed : p.swimming ? kSwimSpeed
                : in.sprint ? kSprintSpeed : kWalkSpeed;
    if (!in.travel)
        speed *= std::max(0.2f, 1.0f + effectMagnitude(kSwiftness) / 100.0f - effectMagnitude(kSlow) / 100.0f);
    if (in.travel && p.swimming) speed = kTravelSpeed;
    Vec3 move = (fwd * my + right * mx) * (speed * dt);
    DVec3 next = p.pos + DVec3{move.x, 0.0, move.z};

    // Keep inside the map.
    next.x = std::clamp(next.x, 1.0, terrain_.sizeX() - 1.0);
    next.z = std::clamp(next.z, 1.0, terrain_.sizeZ() - 1.0);

    // Stream terrain around the player; the tile underfoot must be ready right away.
    terrain_.update(next.x, next.z);
    terrain_.ensureLoaded(next.x, next.z);

    // Tree trunks and big rocks block walking (travel mode flies straight through).
    if (!in.travel) vegetation_.collide(next.x, next.z, kPlayerRadius);

    // Very steep slopes block walking (but not travel mode).
    float ground = terrain_.heightAt(next.x, next.z);
    float curGround = terrain_.heightAt(p.pos.x, p.pos.z);
    float horiz = (float)std::hypot(next.x - p.pos.x, next.z - p.pos.z);
    if (!in.travel && p.onGround && horiz > 1e-4f && (ground - curGround) / horiz > 1.6f) {
        next.x = p.pos.x;
        next.z = p.pos.z;
        ground = curGround;
    }
    p.pos.x = next.x;
    p.pos.z = next.z;

    float waterLevel = terrain_.waterAt(p.pos.x, p.pos.z);
    p.swimming = waterLevel - ground > kSwimDepth;
    p.altitude = 0;

    if (p.swimming) {
        // Float with the head above the surface.
        float target = waterLevel - kEyeHeight + 0.35f;
        p.pos.y += (target - p.pos.y) * std::min(1.0f, dt * 6.0f);
        p.vy = 0;
        p.onGround = false;
        if (p.pos.y < ground) p.pos.y = ground;
    } else {
        if (in.jump && p.onGround && !paralysed) {
            p.vy = kJumpSpeed * std::sqrt(1.0f + effectMagnitude(kLeaping) / 40.0f);
            p.onGround = false;
        }
        bool feather = effectMagnitude(kFeatherFall) > 0 && p.vy < 0;
        p.vy -= kGravity * (feather ? 0.25f : 1.0f) * dt;
        if (feather) p.vy = std::max(p.vy, -3.5f);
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
    afterMove();
}

// Flying: no gravity, the stick moves where the camera looks (look down to dive, up to
// climb), and speed grows with height so the whole island is reachable in minutes.
void Game::flyUpdate(float dt, const InputState& in, float mx, float my, const Vec3& fwd, const Vec3& right) {
    Player& p = player_;
    float cp = std::cos(p.pitch), spch = std::sin(p.pitch);
    Vec3 look{fwd.x * cp, spch, fwd.z * cp};
    float speed = std::clamp(12.0f + p.altitude * 0.7f, 12.0f, 3000.0f);
    if (in.sprint) speed *= 3.0f;
    if (in.travel) speed *= 6.0f;
    float up = (in.ascend ? 1.0f : 0.0f) - (in.descend ? 1.0f : 0.0f);
    Vec3 v = look * (my * speed) + right * (mx * speed);
    v.y += up * speed * 0.6f;
    DVec3 next = p.pos + DVec3{v.x * dt, v.y * dt, v.z * dt};
    next.x = std::clamp(next.x, 1.0, terrain_.sizeX() - 1.0);
    next.z = std::clamp(next.z, 1.0, terrain_.sizeZ() - 1.0);
    terrain_.update(next.x, next.z);
    terrain_.ensureLoaded(next.x, next.z);
    float ground = terrain_.heightAt(next.x, next.z);
    float floor = std::max(ground, terrain_.waterAt(next.x, next.z)) + 0.5f;
    next.y = std::clamp(next.y, (double)floor, (double)kFlyCeiling);
    p.pos = next;
    p.altitude = (float)(p.pos.y - floor);
    p.onGround = false;
    p.swimming = false;
    p.vy = 0;
}

FrameInfo Game::frame(float aspect) const {
    FrameInfo f;
    // Rendering is camera-relative: the view matrix puts the camera at the origin and
    // every draw adds its own offset from the camera (computed in double precision).
    f.camWorld = player_.pos + DVec3{0, kEyeHeight, 0};
    Mat4 view = viewFromYawPitch(Vec3{0, 0, 0}, player_.yaw, player_.pitch);
    Mat4 proj = perspectiveReverseZ(70.0f * kPi / 180.0f, aspect, 0.1f);
    f.viewProj = proj * view;
    // Late-afternoon sun from the south-west.
    f.sunDir = normalize(Vec3{-0.55f, 0.42f, 0.45f});
    f.fogColor = srgb(0.66f, 0.71f, 0.76f);
    f.zenithColor = srgb(0.33f, 0.50f, 0.74f);
    f.time = time_;
    f.fogStart = 300.0f;
    f.fogEnd = 4000.0f;
    if (player_.flying) {
        // The view opens up while flying, more the higher you go (far terrain fills it in).
        float h = std::max(player_.altitude, 0.0f);
        f.fogEnd = std::min(25000.0f + h * 40.0f, 400000.0f);
        f.fogStart = f.fogEnd * 0.2f;
    }
    return f;
}

}  // namespace rpg
