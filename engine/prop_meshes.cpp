// Low-poly meshes for every prop: bushes, rocks and all tree species.
//
// Each mesh is built from a few primitives (tapered trunks, lumpy leaf blobs, needle tiers,
// fronds, hanging strands, mushroom caps) in three detail levels:
//   LOD 0: close-up (under ~110 m), a few hundred triangles
//   LOD 1: middle distance, roughly 40-150 triangles
//   LOD 2: far away, a trunk and one blob, roughly 10-40 triangles
// Most trees on screen are far away, so LOD 2 is kept very cheap.
#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <string>
#include <tuple>

#include "alchemy.h"
#include "noise.h"
#include "textures.h"
#include "vegetation.h"

namespace rpg {

namespace {

struct RGB { float r, g, b; };  // sRGB 0..1; 0.73 = the texture's own brightness

constexpr uint32_t kGlow = 0x80;  // OR-ed into a part's texture layer: lit from within
// Set on far-away meshes: the shader stretches them by the instance's model (height, width).
constexpr uint32_t kScaledByInstance = 0x40;

// The model being built. Each species has six models, made by bending and reshuffling the base
// design (model 0): 1 taller and slimmer, 2 shorter and wider, 3 wind-bent and twisted,
// 4 young and slender, 5 old and broad. All but 0 also reshuffle their random layout
// (different seeds), move their leaf clumps about and grow more or fewer repeated parts.
struct Variant {
    int v = 0;
    uint32_t seed = 0;     // added to every random seed
    float h = 1, w = 1;    // height and width scale
    Vec3 lean;             // sideways offset at the top, metres
    float twist = 0;       // radians of turn from foot to top
    float jitter = 0;      // how far leaf clumps wander, as a share of their size
    int parts = 0;         // -1 fewer, +1 more fronds, roots, poles...
    int clumps = 0;        // -1 drops a leaf clump, +1 adds one
    float droop = 1;       // conifer tier droop
    int tiers = 0;         // extra conifer tiers
    float top = 10;        // the species' height, metres
    bool farShared = false;  // far-away mesh shared by all models (see buildPropMeshes)
};
Variant g;

struct VariantStyle { float lean, twist, jitter; int parts, clumps; float droop; int tiers; };
const VariantStyle kStyles[kPropVariants] = {
    {0.0f, 0.0f, 0.0f, 0, 0, 1.0f, 0},      // base
    {0.07f, 0.5f, 0.42f, -1, -1, 0.7f, 1},  // tall, slim
    {0.09f, -0.6f, 0.42f, 1, 1, 1.4f, -1},  // short, wide
    {0.17f, 0.9f, 0.55f, 0, -1, 1.1f, 0},   // wind-bent, twisted
    {0.03f, -0.3f, 0.3f, -1, -1, 0.8f, 0},  // young, slender
    {0.05f, 0.25f, 0.5f, 1, 1, 1.25f, 1},   // old, broad
};

void setVariant(int v, float height, uint32_t type) {
    g = Variant{};
    g.v = v;
    g.top = height;
    if (v == 0) return;
    const VariantStyle& st = kStyles[v];
    float a = hash01((int)type, v, 77u) * 2 * kPi;
    g.seed = 7919u * (uint32_t)v + 101u * type;
    g.h = kVariantHeight[v];
    g.w = kVariantWidth[v];
    g.lean = Vec3{std::cos(a), 0, std::sin(a)} * (height * st.lean);
    g.twist = st.twist;
    g.jitter = st.jitter;
    g.parts = st.parts;
    g.clumps = st.clumps;
    g.droop = st.droop;
    g.tiers = st.tiers;
}

float rnd(int a, int b, uint32_t seed) { return hash01(a, b, seed + g.seed); }

// More or fewer of a repeated part (fronds, roots, poles...) depending on the model.
int vn(int n) {
    if (n < 4 || g.parts == 0) return n;
    return std::max(1, n + (int)std::lround(n * 0.25f) * g.parts);
}

// Bends a point of the base design into the current model.
Vec3 warp(Vec3 p) {
    if (g.v == 0) return p;
    float t = std::clamp(p.y / g.top, 0.0f, 1.2f);
    float tw = g.twist * t, c = std::cos(tw), sn = std::sin(tw);
    Vec3 q{(c * p.x - sn * p.z) * g.w, p.y * g.h, (sn * p.x + c * p.z) * g.w};
    return q + g.lean * std::pow(t, 1.5f);
}

// Collects triangles for one part of a mesh, then computes normals and appends them.
class Part {
public:
    Part(RGB color, uint32_t layer, bool twoSided = false)
        : color_(color), layer_(layer), twoSided_(twoSided) {}
    void tri(Vec3 a, Vec3 b, Vec3 c, float aoA, float aoB, float aoC) {
        p_.push_back(a); p_.push_back(b); p_.push_back(c);
        ao_.push_back(aoA); ao_.push_back(aoB); ao_.push_back(aoC);
    }
    void tri(Vec3 a, Vec3 b, Vec3 c, float ao = 1) { tri(a, b, c, ao, ao, ao); }
    void quad(Vec3 a, Vec3 b, Vec3 c, Vec3 d, float aoAB, float aoCD) {
        tri(a, b, c, aoAB, aoAB, aoCD);
        tri(a, c, d, aoAB, aoCD, aoCD);
    }
    // smooth: average normals of corners at the same position. radialCenter: if set,
    // bend normals away from that point (soft, rounded lighting for foliage).
    void emit(PropMesh& m, bool smooth, const Vec3* radialCenterIn = nullptr, float radialMix = 0.6f) {
        for (Vec3& p : p_) p = warp(p);
        Vec3 rc = radialCenterIn ? warp(*radialCenterIn) : Vec3{};
        const Vec3* radialCenter = radialCenterIn ? &rc : nullptr;
        std::vector<Vec3> fn(p_.size());
        for (size_t i = 0; i < p_.size(); i += 3) {
            Vec3 n = normalize(cross(p_[i + 1] - p_[i], p_[i + 2] - p_[i]));
            fn[i] = fn[i + 1] = fn[i + 2] = n;
        }
        if (smooth) {
            std::map<std::tuple<int, int, int>, Vec3> acc;
            auto key = [](const Vec3& v) {
                return std::make_tuple((int)std::lround(v.x * 1000), (int)std::lround(v.y * 1000),
                                       (int)std::lround(v.z * 1000));
            };
            for (size_t i = 0; i < p_.size(); ++i) acc[key(p_[i])] += fn[i];
            for (size_t i = 0; i < p_.size(); ++i) fn[i] = normalize(acc[key(p_[i])]);
        }
        for (int side = 0; side < (twoSided_ ? 2 : 1); ++side)
            for (size_t i = 0; i < p_.size(); ++i) {
                // The back side is a copy pushed 2 cm behind, wound the other way, lit from behind.
                size_t k = side ? (i - i % 3) + 2 - i % 3 : i;
                Vec3 n = fn[k];
                if (radialCenter) {
                    Vec3 r = normalize(p_[k] - *radialCenter);
                    n = normalize(n * (1 - radialMix) + r * radialMix);
                }
                Vec3 pos = p_[k];
                if (side) { pos = pos - fn[k] * 0.02f; n = n * -1.0f; }
                PropVertex v;
                v.pos[0] = pos.x; v.pos[1] = pos.y; v.pos[2] = pos.z;
                v.normal[0] = (int8_t)std::lround(n.x * 127);
                v.normal[1] = (int8_t)std::lround(n.y * 127);
                v.normal[2] = (int8_t)std::lround(n.z * 127);
                v.normal[3] = (int8_t)std::lround(std::clamp(ao_[k], 0.0f, 1.0f) * 127);
                v.color[0] = (uint8_t)std::lround(std::clamp(color_.r, 0.0f, 1.0f) * 255);
                v.color[1] = (uint8_t)std::lround(std::clamp(color_.g, 0.0f, 1.0f) * 255);
                v.color[2] = (uint8_t)std::lround(std::clamp(color_.b, 0.0f, 1.0f) * 255);
                v.color[3] = (uint8_t)(layer_ | (g.farShared ? kScaledByInstance : 0u));
                m.indices.push_back((uint16_t)m.vertices.size());
                m.vertices.push_back(v);
            }
    }
    bool empty() const { return p_.empty(); }

private:
    RGB color_;
    uint32_t layer_;
    bool twoSided_;
    std::vector<Vec3> p_;
    std::vector<float> ao_;
};

Vec3 dirFromYaw(float yaw, float up = 0) {
    float c = std::cos(up);
    return {std::cos(yaw) * c, std::sin(up), std::sin(yaw) * c};
}

// Tapered cylinder from y0 to y1, optionally leaning.
void addTrunk(Part& part, int sides, float y0, float y1, float r0, float r1, Vec3 lean = {}) {
    for (int i = 0; i < sides; ++i) {
        float a0 = i * 2 * kPi / sides, a1 = (i + 1) * 2 * kPi / sides;
        Vec3 b0{std::cos(a0) * r0, y0, std::sin(a0) * r0}, b1{std::cos(a1) * r0, y0, std::sin(a1) * r0};
        Vec3 t0 = Vec3{std::cos(a0) * r1, y1, std::sin(a0) * r1} + lean;
        Vec3 t1 = Vec3{std::cos(a1) * r1, y1, std::sin(a1) * r1} + lean;
        part.tri(b0, t1, b1, 0.55f, 0.9f, 0.55f);
        part.tri(b0, t0, t1, 0.55f, 0.9f, 0.9f);
    }
}

// Cylinder between two points (branches, roots, cactus arms).
void addLimb(Part& part, int sides, Vec3 a, Vec3 b, float ra, float rb, float aoA = 0.6f, float aoB = 0.8f) {
    Vec3 d = normalize(b - a);
    Vec3 ref = std::fabs(d.y) > 0.9f ? Vec3{1, 0, 0} : Vec3{0, 1, 0};
    Vec3 s = normalize(cross(d, ref)), u = normalize(cross(s, d));
    for (int i = 0; i < sides; ++i) {
        float a0 = i * 2 * kPi / sides, a1 = (i + 1) * 2 * kPi / sides;
        Vec3 o0 = s * std::cos(a0) + u * std::sin(a0), o1 = s * std::cos(a1) + u * std::sin(a1);
        part.tri(a + o0 * ra, b + o0 * rb, b + o1 * rb, aoA, aoB, aoB);
        part.tri(a + o0 * ra, b + o1 * rb, a + o1 * ra, aoA, aoB, aoA);
    }
}

// A trunk that follows a bent path through several points, radius tapering along it.
void addPath(Part& part, int sides, const std::vector<Vec3>& ptsIn, float r0, float r1, float ao0 = 0.55f,
             float ao1 = 0.9f) {
    std::vector<Vec3> pts = ptsIn;
    if (g.v != 0)  // inner bends move about
        for (size_t i = 1; i + 1 < pts.size(); ++i) {
            float seg = length(pts[i] - pts[i - 1]) * 0.12f;
            pts[i] += Vec3{(rnd((int)i, 11, 31u) - 0.5f) * 2 * seg, 0, (rnd((int)i, 12, 31u) - 0.5f) * 2 * seg};
        }
    float total = 0;
    for (size_t i = 1; i < pts.size(); ++i) total += length(pts[i] - pts[i - 1]);
    float run = 0;
    for (size_t i = 1; i < pts.size(); ++i) {
        float seg = length(pts[i] - pts[i - 1]);
        float t0 = run / total, t1 = (run + seg) / total;
        addLimb(part, sides, pts[i - 1], pts[i], lerpf(r0, r1, t0), lerpf(r0, r1, t1), lerpf(ao0, ao1, t0),
                lerpf(ao0, ao1, t1));
        run += seg;
    }
}

// A drooping, slightly ragged cone of needles (one tier of a conifer).
void addTier(Part& part, int sides, float yBase, float height, float radius, float droop,
             uint32_t seed, float aoBase, Vec3 offset = {}) {
    Vec3 apex = Vec3{0, yBase + height, 0} + offset;
    Vec3 under = Vec3{0, yBase + height * 0.18f, 0} + offset;
    std::vector<Vec3> ring(sides);
    for (int i = 0; i < sides; ++i) {
        float a = (i + 0.5f * rnd(i, 0, seed)) * 2 * kPi / sides;
        float r = radius * (0.82f + 0.36f * rnd(i, 1, seed));
        ring[i] = Vec3{std::cos(a) * r, yBase - droop * (0.7f + 0.6f * rnd(i, 2, seed)), std::sin(a) * r} + offset;
    }
    for (int i = 0; i < sides; ++i) {
        const Vec3& a = ring[i];
        const Vec3& b = ring[(i + 1) % sides];
        part.tri(a, apex, b, aoBase, 1.0f, aoBase);
        part.tri(a, b, under, aoBase * 0.7f, aoBase * 0.7f, aoBase * 0.35f);  // dark underside
    }
}

// Snow lying on a tier: a thinner cone over its upper half.
void addSnowCap(Part& snow, int sides, float yBase, float height, float radius, float droop, uint32_t seed) {
    Vec3 apex{0, yBase + height + 0.12f, 0};
    std::vector<Vec3> ring(sides);
    for (int i = 0; i < sides; ++i) {
        // Same jitter as the tier below, so the snow follows its ragged edge.
        float a = (i + 0.5f * rnd(i, 0, seed)) * 2 * kPi / sides;
        float r = radius * (0.82f + 0.36f * rnd(i, 1, seed));
        float ringY = yBase - droop * (0.7f + 0.6f * rnd(i, 2, seed));
        float y = yBase + height * 0.3f;
        float f = (y - ringY) / (yBase + height - ringY);
        r *= (1.0f - f) * 1.12f;
        ring[i] = {std::cos(a) * r, y + 0.1f, std::sin(a) * r};
    }
    for (int i = 0; i < sides; ++i) snow.tri(ring[i], apex, ring[(i + 1) % sides], 0.9f, 1.0f, 0.9f);
}

// Icosphere (subdiv 0 = 20 faces, 1 = 80), lumpy, scaled per axis.
void addBlob(Part& part, int subdiv, Vec3 center, Vec3 radius, float lump, uint32_t seed,
             float aoBottom, float aoTop) {
    const float t = (1.0f + std::sqrt(5.0f)) / 2.0f;
    std::vector<Vec3> v = {{-1, t, 0}, {1, t, 0}, {-1, -t, 0}, {1, -t, 0}, {0, -1, t}, {0, 1, t},
                           {0, -1, -t}, {0, 1, -t}, {t, 0, -1}, {t, 0, 1}, {-t, 0, -1}, {-t, 0, 1}};
    for (auto& p : v) p = normalize(p);
    std::vector<std::array<int, 3>> f = {
        {0, 11, 5}, {0, 5, 1}, {0, 1, 7}, {0, 7, 10}, {0, 10, 11}, {1, 5, 9}, {5, 11, 4},
        {11, 10, 2}, {10, 7, 6}, {7, 1, 8}, {3, 9, 4}, {3, 4, 2}, {3, 2, 6}, {3, 6, 8},
        {3, 8, 9}, {4, 9, 5}, {2, 4, 11}, {6, 2, 10}, {8, 6, 7}, {9, 8, 1}};
    for (int s = 0; s < subdiv; ++s) {
        std::map<std::pair<int, int>, int> mid;
        auto midpoint = [&](int a, int b) {
            auto k = std::make_pair(std::min(a, b), std::max(a, b));
            auto it = mid.find(k);
            if (it != mid.end()) return it->second;
            v.push_back(normalize((v[a] + v[b]) * 0.5f));
            return mid[k] = (int)v.size() - 1;
        };
        std::vector<std::array<int, 3>> nf;
        for (auto& tri : f) {
            int a = midpoint(tri[0], tri[1]), b = midpoint(tri[1], tri[2]), c = midpoint(tri[2], tri[0]);
            nf.push_back({tri[0], a, c});
            nf.push_back({tri[1], b, a});
            nf.push_back({tri[2], c, b});
            nf.push_back({a, b, c});
        }
        f.swap(nf);
    }
    std::vector<Vec3> p(v.size());
    std::vector<float> ao(v.size());
    for (size_t i = 0; i < v.size(); ++i) {
        float k = 1.0f + lump * (valueNoise(v[i].x * 2.3f + 5, v[i].z * 2.3f + v[i].y * 1.7f, seed + g.seed) - 0.5f) * 2;
        p[i] = center + Vec3{v[i].x * radius.x * k, v[i].y * radius.y * k, v[i].z * radius.z * k};
        ao[i] = lerpf(aoBottom, aoTop, v[i].y * 0.5f + 0.5f);
    }
    for (auto& tri : f) part.tri(p[tri[0]], p[tri[1]], p[tri[2]], ao[tri[0]], ao[tri[1]], ao[tri[2]]);
}

// A crown made of several leaf blobs. LOD 0: every blob, finely; LOD 1: every blob, coarsely;
// LOD 2: one coarse blob covering them all.
struct Blob { Vec3 c, r; };
void addCrown(Part& part, int lod, const std::vector<Blob>& base, float lump, uint32_t seed,
              float aoBottom = 0.35f, float aoTop = 1.0f) {
    // Other models: clumps wander and change size; model 1 loses its last clump, model 2
    // grows an extra one between two others.
    std::vector<Blob> blobs = base;
    if (g.v != 0) {
        for (size_t i = 0; i < blobs.size(); ++i) {
            Blob& b = blobs[i];
            float j = g.jitter;
            b.c += Vec3{(rnd((int)i, 1, seed) - 0.5f) * 2 * j * b.r.x, (rnd((int)i, 2, seed) - 0.5f) * j * b.r.y,
                        (rnd((int)i, 3, seed) - 0.5f) * 2 * j * b.r.z};
            b.r = b.r * (0.82f + 0.36f * rnd((int)i, 4, seed));
        }
        if (g.clumps < 0 && blobs.size() > 3) blobs.erase(blobs.begin() + 1 + (size_t)(rnd(6, 0, seed) * (blobs.size() - 1)));
        if (g.clumps > 0 && blobs.size() >= 2) {
            size_t a = (size_t)(rnd(5, 0, seed) * blobs.size()) % blobs.size(), b = (a + 1) % blobs.size();
            Blob n{(blobs[a].c + blobs[b].c) * 0.5f + Vec3{0, blobs[a].r.y * 0.4f, 0}, (blobs[a].r + blobs[b].r) * 0.42f};
            blobs.push_back(n);
        }
    }
    if (lod < 2) {
        for (size_t i = 0; i < blobs.size(); ++i)
            addBlob(part, lod == 0 ? 1 : 0, blobs[i].c, blobs[i].r, lump, seed + (uint32_t)i, aoBottom, aoTop);
        return;
    }
    Vec3 mn{1e9f, 1e9f, 1e9f}, mx{-1e9f, -1e9f, -1e9f};
    for (const Blob& b : blobs) {
        mn = {std::min(mn.x, b.c.x - b.r.x), std::min(mn.y, b.c.y - b.r.y), std::min(mn.z, b.c.z - b.r.z)};
        mx = {std::max(mx.x, b.c.x + b.r.x), std::max(mx.y, b.c.y + b.r.y), std::max(mx.z, b.c.z + b.r.z)};
    }
    addBlob(part, 0, (mn + mx) * 0.5f, (mx - mn) * 0.47f, lump * 0.6f, seed, aoBottom + 0.1f, aoTop);
}

// A frond (palm or fern leaf): a folded strip that arches out and droops at the tip.
void addFrond(Part& part, Vec3 base, float yaw, float rise, float len, float width, float droop, int segs) {
    Vec3 out = dirFromYaw(yaw), side{-out.z, 0, out.x};
    std::vector<Vec3> spine(segs + 1);
    std::vector<float> w(segs + 1);
    for (int i = 0; i <= segs; ++i) {
        float t = i / (float)segs;
        spine[i] = base + out * (len * t) + Vec3{0, rise * len * t - droop * len * t * t, 0};
        w[i] = width * std::sin(kPi * std::min(1.0f, 0.12f + t * 0.95f));
    }
    for (int i = 0; i < segs; ++i) {
        float ao0 = 0.6f + 0.4f * i / segs, ao1 = 0.6f + 0.4f * (i + 1) / segs;
        Vec3 l0 = spine[i] + side * w[i] - Vec3{0, w[i] * 0.35f, 0};
        Vec3 l1 = spine[i + 1] + side * w[i + 1] - Vec3{0, w[i + 1] * 0.35f, 0};
        Vec3 r0 = spine[i] - side * w[i] - Vec3{0, w[i] * 0.35f, 0};
        Vec3 r1 = spine[i + 1] - side * w[i + 1] - Vec3{0, w[i + 1] * 0.35f, 0};
        part.tri(spine[i], l0, l1, ao0, ao0, ao1);
        part.tri(spine[i], l1, spine[i + 1], ao0, ao1, ao1);
        part.tri(spine[i], spine[i + 1], r1, ao0, ao1, ao1);
        part.tri(spine[i], r1, r0, ao0, ao1, ao0);
    }
}

// A hanging strand (willow twig, hanging moss, aerial root curtain): a thin ribbon.
void addStrand(Part& part, Vec3 top, float len, float width, float yaw, float curl) {
    Vec3 s = dirFromYaw(yaw) * (width * 0.5f);
    Vec3 mid = top + Vec3{curl, -len * 0.5f, curl * 0.3f};
    Vec3 bot = top + Vec3{curl * 1.4f, -len, curl * 0.6f};
    part.quad(top - s, top + s, mid + s * 0.8f, mid - s * 0.8f, 0.85f, 0.65f);
    part.quad(mid - s * 0.8f, mid + s * 0.8f, bot + s * 0.2f, bot - s * 0.2f, 0.65f, 0.45f);
}

// Spikes radiating from a point (yucca leaves, crystal shards).
void addSpike(Part& part, Vec3 base, Vec3 dir, float len, float width, float aoBase = 0.6f) {
    Vec3 d = normalize(dir);
    Vec3 ref = std::fabs(d.y) > 0.9f ? Vec3{1, 0, 0} : Vec3{0, 1, 0};
    Vec3 s = normalize(cross(d, ref)) * width, u = normalize(cross(normalize(cross(d, ref)), d)) * width;
    Vec3 tip = base + d * len;
    Vec3 a = base + s, b = base + u * 0.9f - s * 0.5f, c = base - u * 0.9f - s * 0.5f;
    part.tri(a, tip, b, aoBase, 1.0f, aoBase);
    part.tri(b, tip, c, aoBase, 1.0f, aoBase);
    part.tri(c, tip, a, aoBase, 1.0f, aoBase);
}

// A long, faceted crystal: a six-sided prism with a pointed tip.
void addCrystal(Part& part, Vec3 base, Vec3 dir, float len, float r) {
    Vec3 d = normalize(dir);
    Vec3 ref = std::fabs(d.y) > 0.9f ? Vec3{1, 0, 0} : Vec3{0, 1, 0};
    Vec3 s = normalize(cross(d, ref)), u = normalize(cross(s, d));
    Vec3 top = base + d * (len * 0.75f), tip = base + d * len;
    const int n = 4;
    for (int i = 0; i < n; ++i) {
        float a0 = i * 2 * kPi / n, a1 = (i + 1) * 2 * kPi / n;
        Vec3 o0 = s * std::cos(a0) + u * std::sin(a0), o1 = s * std::cos(a1) + u * std::sin(a1);
        part.quad(base + o0 * r, base + o1 * r, top + o1 * r, top + o0 * r, 0.6f, 1.0f);
        part.tri(top + o0 * r, top + o1 * r, tip, 1.0f);
    }
}

// Mushroom cap: a dome on top, a darker gilled underside. height > radius makes a bell.
void addCap(Part& top, Part& gills, int sides, Vec3 c, float radius, float height, uint32_t seed,
            float rim = 0.15f, int rings = 3) {
    std::vector<Vec3> prev(sides, c + Vec3{0, height, 0});
    for (int r = 1; r <= rings; ++r) {
        float t = r / (float)rings;
        std::vector<Vec3> ring(sides);
        for (int i = 0; i < sides; ++i) {
            float a = i * 2 * kPi / sides;
            float rr = radius * std::sin(t * kPi * 0.5f) * (0.92f + 0.16f * rnd(i, r, seed));
            float y = height * std::cos(t * kPi * 0.5f) - (r == rings ? height * rim : 0.0f);
            ring[i] = c + Vec3{std::cos(a) * rr, y, std::sin(a) * rr};
        }
        for (int i = 0; i < sides; ++i) {
            int j = (i + 1) % sides;
            if (r == 1) top.tri(prev[0], ring[j], ring[i], 1.0f);
            else {
                top.tri(prev[i], ring[j], ring[i], 1.0f - t * 0.2f);
                top.tri(prev[i], prev[j], ring[j], 1.0f - t * 0.2f);
            }
        }
        prev = ring;
    }
    Vec3 under = c + Vec3{0, height * 0.05f, 0};
    for (int i = 0; i < sides; ++i) gills.tri(prev[i], prev[(i + 1) % sides], under, 0.8f, 0.8f, 0.3f);
}

// Bracket fungus: a half-disc shelf sticking out of a trunk.
void addShelf(Part& top, Part& under, int sides, Vec3 at, float yaw, float radius, float thick) {
    Vec3 out = dirFromYaw(yaw), side{-out.z, 0, out.x};
    Vec3 hub = at + Vec3{0, thick, 0};
    std::vector<Vec3> rim(sides + 1);
    for (int i = 0; i <= sides; ++i) {
        float a = -kPi * 0.5f + kPi * i / sides;
        float r = radius * (0.9f + 0.1f * std::cos(a * 3.0f));
        rim[i] = at + out * (std::cos(a) * r) + side * (std::sin(a) * r * 1.1f) - Vec3{0, thick * 0.3f, 0};
    }
    for (int i = 0; i < sides; ++i) {
        top.tri(hub, rim[i + 1], rim[i], 1.0f, 0.85f, 0.85f);
        under.tri(at - Vec3{0, thick * 0.5f, 0}, rim[i], rim[i + 1], 0.35f, 0.7f, 0.7f);
    }
}

int sidesFor(int lod, int s0, int s1, int s2) { return lod == 0 ? s0 : lod == 1 ? s1 : s2; }

// ---------------------------------------------------------------------------------------
// Colours
// ---------------------------------------------------------------------------------------
const RGB kBushLeaves{0.34f, 0.42f, 0.23f};
const RGB kRockColor{0.73f, 0.73f, 0.73f};  // x2 in the shader = the rock texture's own colour
const RGB kSnowColor{0.76f, 0.76f, 0.78f};

// ---------------------------------------------------------------------------------------
// Bush and rock
// ---------------------------------------------------------------------------------------
void buildBush(PropMesh& m, int lod) {
    Part leaves(kBushLeaves, kTexFoliage);
    Vec3 c{0, 0.4f, 0};
    if (lod == 0) {
        addBlob(leaves, 1, Vec3{0, 0.7f, 0}, {1.3f, 1.0f, 1.3f}, 0.4f, 500u, 0.35f, 1.0f);
        addBlob(leaves, 1, Vec3{0.9f, 0.5f, 0.5f}, {0.8f, 0.7f, 0.8f}, 0.4f, 501u, 0.35f, 1.0f);
    } else {
        addBlob(leaves, 0, Vec3{0.3f, 0.6f, 0.2f}, {1.6f, 1.1f, 1.5f}, 0.3f, 510u, 0.4f, 1.0f);
    }
    leaves.emit(m, true, &c, 0.5f);
}

void buildRock(PropMesh& m, int lod) {
    Part stone(kRockColor, kTexRock);
    addBlob(stone, lod == 0 ? 1 : 0, Vec3{0, 0.25f, 0}, {1.2f, 0.75f, 1.0f}, 0.55f, 600u, 0.45f, 1.0f);
    stone.emit(m, false);  // faceted
}

// ---------------------------------------------------------------------------------------
// Generic shapes shared by several species
// ---------------------------------------------------------------------------------------

// A conifer: trunk plus stacked tiers of needles, optionally snow-laden.
struct ConiferSpec {
    RGB bark, needles;
    float height, trunkR, baseY, radius, topRadius, droop;
    int tiers;
    bool snow = false;
    uint32_t seed = 100;
    float fill = 2.0f;  // tier height in tier steps: < 1.5 leaves gaps that show the trunk
};
void buildConifer(PropMesh& m, int lod, const ConiferSpec& c) {
    Part bark(c.bark, kTexBark), needles(c.needles, kTexFoliage), snow(kSnowColor, kTexSnow);
    Vec3 crown{0, c.height * 0.5f, 0};
    int base = c.tiers + g.tiers;
    int tiers = lod == 0 ? base : lod == 1 ? std::max(2, base / 2) : 1;
    float droopK = g.droop;
    int sides = sidesFor(lod, 9, 6, 5);
    if (lod < 2) addTrunk(bark, lod == 0 ? 6 : 4, -1.0f, c.height * (lod == 0 ? 0.95f : 0.5f), c.trunkR, c.trunkR * 0.2f);
    if (lod == 2) {
        addTrunk(bark, 3, -1.0f, c.baseY + 0.5f, c.trunkR, c.trunkR * 0.8f);
        addTier(needles, 5, c.baseY - 0.4f, c.height - c.baseY + 0.4f, c.radius, 0.4f, c.seed + 50, 0.6f);
        if (c.snow) addSnowCap(snow, 5, c.baseY - 0.4f, c.height - c.baseY + 0.4f, c.radius, 0.4f, c.seed + 50);
    } else {
        float span = c.height - c.baseY;
        float step = span / (tiers + 0.6f);
        for (int i = 0; i < tiers; ++i) {
            float t = tiers == 1 ? 0 : i / (float)(tiers - 1);
            float y = c.baseY + i * step;
            float h = step * (lod == 0 ? c.fill : std::max(1.6f, c.fill)) * (1 - t * 0.25f);
            float r = lerpf(c.radius, c.topRadius, t);
            addTier(needles, sides, y, h, r, droopK * c.droop * (1 - t * 0.5f), c.seed + i, 0.45f + 0.4f * t);
            if (c.snow) addSnowCap(snow, sides, y, h, r, droopK * c.droop * (1 - t * 0.5f), c.seed + i);
        }
    }
    bark.emit(m, true);
    needles.emit(m, true, &crown, 0.35f);
    if (!snow.empty()) snow.emit(m, true);
}

// A broadleaf tree: a (bent) trunk, a few limbs, and a crown of blobs.
struct LimbSpec { Vec3 a, b; float ra, rb; };
void buildBroad(PropMesh& m, int lod, RGB barkC, RGB leafC, const std::vector<Vec3>& trunk, float r0,
                float r1, const std::vector<LimbSpec>& limbs, const std::vector<Blob>& crown, float lump,
                uint32_t seed, uint32_t barkLayer = kTexBark, float radial = 0.65f) {
    Part bark(barkC, barkLayer), leaves(leafC, kTexFoliage);
    int sides = sidesFor(lod, 7, 5, 3);
    if (lod == 2) addPath(bark, 3, {trunk.front(), trunk.back()}, r0, r1);
    else addPath(bark, sides, trunk, r0, r1);
    if (lod < 2)
        for (size_t i = 0; i < limbs.size(); ++i) {
            if (lod == 1 && i >= 2) break;
            addLimb(bark, lod == 0 ? 4 : 3, limbs[i].a, limbs[i].b, limbs[i].ra, limbs[i].rb);
        }
    addCrown(leaves, lod, crown, lump, seed);
    Vec3 mid{0, 0, 0};
    for (const Blob& b : crown) mid += b.c;
    mid = mid * (1.0f / crown.size());
    bark.emit(m, true);
    leaves.emit(m, true, &mid, radial);
}

// A palm: curved trunk with a crown of fronds.
void buildPalm(PropMesh& m, int lod, RGB trunkC, RGB frondC, RGB fruitC, float height, float bend,
               int fronds, float frondLen, uint32_t seed) {
    Part bark(trunkC, kTexBark), leaves(frondC, kTexFoliage, lod < 2), fruit(fruitC, kTexFungus);
    std::vector<Vec3> path;
    int segs = lod == 0 ? 6 : lod == 1 ? 3 : 1;
    for (int i = 0; i <= segs; ++i) {
        float t = i / (float)segs;
        path.push_back({bend * t * t, -0.5f + (height + 0.5f) * t, bend * 0.3f * t * t});
    }
    addPath(bark, sidesFor(lod, 7, 5, 3), path, 0.42f, 0.24f);
    // Ring scars on the trunk, close up.
    if (lod == 0)
        for (int i = 1; i < 6; ++i) {
            float t = i / 6.0f;
            Vec3 p{bend * t * t, -0.5f + (height + 0.5f) * t, bend * 0.3f * t * t};
            addLimb(bark, 7, p, p + Vec3{0, 0.12f, 0}, 0.42f - 0.16f * t + 0.05f, 0.42f - 0.16f * t + 0.03f, 0.7f, 0.7f);
        }
    Vec3 top = path.back();
    if (lod == 2) {
        // Far away: a flat star of four simple fronds.
        for (int k = 0; k < 4; ++k)
            addFrond(leaves, top, k * kPi * 0.5f + 0.4f, 0.3f, frondLen, frondLen * 0.18f, 0.9f, 1);
    } else {
        int n = vn(lod == 0 ? fronds : std::max(5, fronds / 2 + 1));
        int fs = lod == 0 ? 5 : 2;
        for (int k = 0; k < n; ++k) {
            float yaw = k * 2 * kPi / n + 0.3f * rnd(k, 1, seed);
            float rise = 0.15f + 0.5f * rnd(k, 2, seed);
            addFrond(leaves, top, yaw, rise, frondLen * (0.85f + 0.3f * rnd(k, 3, seed)), frondLen * 0.16f,
                     0.9f + 0.4f * rnd(k, 4, seed), fs);
        }
        if (lod == 0)
            for (int k = 0; k < 3; ++k) {
                float a = k * 2.1f + 0.5f;
                addBlob(fruit, 0, top + Vec3{std::cos(a) * 0.45f, -0.45f, std::sin(a) * 0.45f}, {0.25f, 0.28f, 0.25f},
                        0.1f, seed + 9 + k, 0.5f, 1.0f);
            }
    }
    bark.emit(m, true);
    leaves.emit(m, false);
    if (!fruit.empty()) fruit.emit(m, true);
}

// ---------------------------------------------------------------------------------------
// Shared species
// ---------------------------------------------------------------------------------------
void buildOak(PropMesh& m, int lod) {
    std::vector<Vec3> trunk = {{0, -1, 0}, {0.2f, 2.5f, 0.1f}, {0.1f, 5.0f, -0.2f}};
    std::vector<LimbSpec> limbs = {
        {{0.1f, 4.2f, 0}, {4.2f, 7.8f, 1.4f}, 0.42f, 0.18f},
        {{0.1f, 4.6f, 0}, {-3.8f, 8.2f, -1.2f}, 0.4f, 0.17f},
        {{0.1f, 4.8f, -0.1f}, {0.8f, 8.6f, -3.9f}, 0.36f, 0.15f},
        {{0.1f, 4.4f, 0.1f}, {-0.9f, 7.6f, 3.8f}, 0.34f, 0.14f}};
    std::vector<Blob> crown = {{{0.3f, 10.0f, 0}, {4.6f, 3.2f, 4.6f}},   {{4.6f, 8.8f, 1.4f}, {3.2f, 2.4f, 3.0f}},
                               {{-4.0f, 9.0f, -1.3f}, {3.2f, 2.5f, 3.2f}}, {{0.8f, 9.0f, -4.2f}, {3.0f, 2.3f, 3.0f}},
                               {{-1.0f, 8.6f, 4.0f}, {3.0f, 2.3f, 3.0f}}};
    buildBroad(m, lod, {0.42f, 0.36f, 0.30f}, {0.30f, 0.40f, 0.19f}, trunk, 0.85f, 0.5f, limbs, crown, 0.4f, 1100u);
}

void buildWandererPine(PropMesh& m, int lod) {
    // Tall, bare orange-brown trunk; flat irregular clumps of needles near the top.
    std::vector<Vec3> trunk = {{0, -1, 0}, {0.3f, 6, 0.1f}, {-0.1f, 11, 0.3f}, {0.4f, 15.5f, 0.2f}};
    std::vector<LimbSpec> limbs = {
        {{0.0f, 11.5f, 0.3f}, {2.8f, 13.6f, 0.8f}, 0.18f, 0.08f},
        {{0.2f, 12.8f, 0.2f}, {-2.6f, 14.6f, -0.6f}, 0.16f, 0.07f},
        {{0.3f, 13.8f, 0.2f}, {0.6f, 15.4f, -2.4f}, 0.14f, 0.06f}};
    std::vector<Blob> crown = {{{0.4f, 16.4f, 0.2f}, {2.6f, 1.3f, 2.6f}}, {{2.9f, 14.2f, 0.8f}, {2.0f, 1.0f, 1.8f}},
                               {{-2.6f, 15.1f, -0.6f}, {2.0f, 1.0f, 2.0f}}, {{0.6f, 15.6f, -2.5f}, {1.8f, 0.9f, 1.8f}}};
    buildBroad(m, lod, {0.68f, 0.46f, 0.34f}, {0.22f, 0.33f, 0.24f}, trunk, 0.4f, 0.16f, limbs, crown, 0.45f, 1200u,
               kTexBark, 0.4f);
}

void buildSnag(PropMesh& m, int lod) {
    Part bark({0.50f, 0.48f, 0.44f}, kTexBark);
    int sides = lod == 0 ? 6 : 4;
    addPath(bark, sides, {{0, -1, 0}, {0.4f, 4.0f, -0.1f}, {1.0f, 8.5f, -0.4f}}, 0.55f, 0.12f);
    if (lod < 2) {
        const Vec3 base[5] = {{0.3f, 4.0f, -0.1f}, {0.5f, 5.2f, -0.2f}, {0.7f, 6.3f, -0.3f},
                              {0.4f, 4.6f, -0.15f}, {0.8f, 7.2f, -0.3f}};
        const Vec3 tip[5] = {{-2.6f, 6.8f, 0.8f}, {2.8f, 7.6f, 1.2f}, {0.2f, 9.6f, -2.4f},
                             {2.0f, 5.6f, -2.2f}, {2.2f, 9.8f, 0.4f}};
        int n = lod == 0 ? 5 : 3;
        for (int k = 0; k < n; ++k) {
            addLimb(bark, 3, base[k], tip[k], 0.17f, 0.04f);
            if (lod == 0) {
                Vec3 mid = base[k] + (tip[k] - base[k]) * 0.6f;
                addLimb(bark, 3, mid, mid + Vec3{0.6f, 1.2f, -0.5f + k * 0.25f}, 0.06f, 0.02f);
            }
        }
    }
    bark.emit(m, true);
}

// ---------------------------------------------------------------------------------------
// Forest
// ---------------------------------------------------------------------------------------
void buildFir(PropMesh& m, int lod) {
    buildConifer(m, lod, {{0.62f, 0.46f, 0.38f}, {0.25f, 0.34f, 0.24f}, 17.0f, 0.4f, 2.2f, 3.7f, 1.0f, 1.3f, 6});
}

void buildMaple(PropMesh& m, int lod) {
    std::vector<Vec3> trunk = {{0, -1, 0}, {0.3f, 4, 0.1f}, {0.4f, 8.5f, 0.2f}};
    std::vector<LimbSpec> limbs = {{{0.3f, 5.5f, 0.1f}, {2.6f, 9.0f, 1.2f}, 0.2f, 0.09f},
                                   {{0.4f, 6.5f, 0.2f}, {-2.2f, 9.6f, -1.4f}, 0.2f, 0.09f},
                                   {{0.4f, 7.0f, 0.2f}, {0.6f, 10.0f, 2.6f}, 0.16f, 0.07f}};
    std::vector<Blob> crown = {{{0.3f, 11.2f, 0.1f}, {4.2f, 3.8f, 4.2f}}, {{3.0f, 9.2f, 1.5f}, {3.0f, 2.6f, 3.0f}},
                               {{-2.6f, 9.6f, -1.7f}, {3.1f, 2.7f, 3.1f}}, {{0.8f, 9.8f, 3.0f}, {2.7f, 2.4f, 2.7f}}};
    buildBroad(m, lod, {0.38f, 0.33f, 0.28f}, {0.32f, 0.40f, 0.21f}, trunk, 0.6f, 0.3f, limbs, crown, 0.35f, 400u);
}

void buildBirch(PropMesh& m, int lod) {
    // Two or three slender white stems from one root, airy light-green crowns.
    Part bark({0.76f, 0.75f, 0.72f}, kTexBirch), leaves({0.44f, 0.54f, 0.25f}, kTexFoliage);
    int sides = sidesFor(lod, 6, 4, 3);
    const Vec3 lean[3] = {{0.9f, 0, 0.3f}, {-0.8f, 0, 0.5f}, {0.1f, 0, -1.0f}};
    const float hgt[3] = {14.0f, 12.0f, 10.5f};
    int stems = lod == 2 ? 1 : 3;
    std::vector<Blob> all;
    for (int s = 0; s < stems; ++s) {
        Vec3 top = Vec3{0, hgt[s], 0} + lean[s] * 1.6f;
        addPath(bark, sides, {{lean[s].x * 0.1f, -1, lean[s].z * 0.1f}, Vec3{0, hgt[s] * 0.5f, 0} + lean[s] * 0.6f, top},
                0.26f, 0.08f);
        std::vector<Blob> b = {{top + Vec3{0, -0.8f, 0}, {1.9f, 2.8f, 1.9f}},
                               {top + Vec3{0.9f, -3.2f, 0.4f}, {1.6f, 2.0f, 1.6f}},
                               {top + Vec3{-0.8f, -4.4f, -0.5f}, {1.5f, 1.8f, 1.5f}}};
        if (lod == 1) b.resize(2);
        all.insert(all.end(), b.begin(), b.end());
    }
    if (lod == 2) all = {{{1.0f, 10.0f, 0.3f}, {3.2f, 4.6f, 3.2f}}};
    for (size_t i = 0; i < all.size(); ++i)
        addBlob(leaves, lod == 0 ? 1 : 0, all[i].c, all[i].r, 0.45f, 1300u + (uint32_t)i, 0.4f, 1.0f);
    Vec3 mid{0, 11, 0};
    bark.emit(m, true);
    leaves.emit(m, true, &mid, 0.55f);
}

void buildBeech(PropMesh& m, int lod) {
    // Smooth grey column of a trunk, a tall dense oval crown.
    std::vector<Vec3> trunk = {{0, -1, 0}, {0.1f, 5, 0}, {0.2f, 12, 0.1f}};
    std::vector<LimbSpec> limbs = {{{0.15f, 8, 0}, {2.4f, 12, 0.8f}, 0.22f, 0.1f},
                                   {{0.15f, 9, 0}, {-2.2f, 13, -0.6f}, 0.2f, 0.09f}};
    std::vector<Blob> crown = {{{0.2f, 15.5f, 0.1f}, {3.6f, 4.2f, 3.6f}}, {{1.6f, 12.0f, 0.8f}, {3.4f, 3.0f, 3.2f}},
                               {{-1.6f, 12.4f, -0.8f}, {3.2f, 3.0f, 3.4f}}, {{0.2f, 10.6f, -1.6f}, {3.0f, 2.4f, 3.0f}},
                               {{0.0f, 18.4f, 0.0f}, {2.2f, 2.2f, 2.2f}}};
    buildBroad(m, lod, {0.66f, 0.66f, 0.64f}, {0.34f, 0.45f, 0.20f}, trunk, 0.55f, 0.3f, limbs, crown, 0.3f, 1400u,
               kTexBirch, 0.6f);
}

void buildElm(PropMesh& m, int lod) {
    // Vase shape: the trunk splits low into limbs that fan upward to a wide, high crown.
    std::vector<Vec3> trunk = {{0, -1, 0}, {0.1f, 2.5f, 0}, {0.1f, 5.0f, 0.1f}};
    std::vector<LimbSpec> limbs;
    std::vector<Blob> crown;
    for (int k = 0; k < 4; ++k) {
        float a = k * kPi * 0.5f + 0.3f;
        Vec3 tip{std::cos(a) * 4.0f, 12.5f, std::sin(a) * 4.0f};
        limbs.push_back({{0.1f, 4.6f, 0.1f}, tip, 0.34f, 0.12f});
        crown.push_back({tip + Vec3{std::cos(a) * 1.0f, 1.6f, std::sin(a) * 1.0f}, {3.4f, 2.4f, 3.4f}});
    }
    crown.push_back({{0, 15.2f, 0}, {4.0f, 2.2f, 4.0f}});
    buildBroad(m, lod, {0.40f, 0.35f, 0.30f}, {0.30f, 0.42f, 0.20f}, trunk, 0.6f, 0.45f, limbs, crown, 0.35f, 1500u);
}

void buildElder(PropMesh& m, int lod) {
    // The Elderwood giant: a massive, ancient tree with buttress roots and a vast crown.
    Part bark({0.36f, 0.32f, 0.27f}, kTexBark), leaves({0.24f, 0.36f, 0.18f}, kTexFoliage);
    int sides = sidesFor(lod, 9, 6, 4);
    addPath(bark, sides, {{0, -1.5f, 0}, {0.3f, 6, 0.2f}, {0.6f, 14, 0}, {0.4f, 20, 0.3f}}, 2.1f, 0.9f);
    if (lod < 2) {
        int roots = vn(lod == 0 ? 6 : 4);
        for (int k = 0; k < roots; ++k) {
            float a = k * 2 * kPi / roots + 0.2f;
            addLimb(bark, 3, Vec3{std::cos(a) * 3.6f, -0.8f, std::sin(a) * 3.6f}, Vec3{0, 4.5f, 0}, 0.55f, 0.3f);
        }
        const Vec3 tips[5] = {{8, 21, 2}, {-7, 22, -3}, {1, 22, -8}, {-2, 20, 8}, {5, 24, -5}};
        for (int k = 0; k < (lod == 0 ? 5 : 3); ++k)
            addLimb(bark, lod == 0 ? 5 : 3, Vec3{0.5f, 15.0f + k, 0.1f}, tips[k], 0.7f, 0.25f);
    }
    std::vector<Blob> crown = {{{0.5f, 26, 0}, {8, 5, 8}},     {{8, 22.5f, 2}, {5.5f, 3.8f, 5.5f}},
                               {{-7, 23.5f, -3}, {5.5f, 4, 5.5f}}, {{1, 23.5f, -8}, {5, 3.6f, 5}},
                               {{-2, 21.5f, 8}, {5, 3.6f, 5}},     {{5, 26, -5}, {4.5f, 3.4f, 4.5f}}};
    addCrown(leaves, lod, crown, 0.4f, 1600u);
    Vec3 mid{0, 24, 0};
    bark.emit(m, true);
    leaves.emit(m, true, &mid, 0.6f);
}

// ---------------------------------------------------------------------------------------
// Plains
// ---------------------------------------------------------------------------------------
void buildPoplar(PropMesh& m, int lod) {
    std::vector<Vec3> trunk = {{0, -1, 0}, {0.05f, 8, 0}, {0.1f, 17, 0.05f}};
    std::vector<Blob> crown = {{{0.1f, 11.0f, 0.05f}, {2.2f, 6.5f, 2.2f}}, {{0.1f, 17.0f, 0.1f}, {1.4f, 3.2f, 1.4f}},
                               {{0.3f, 7.5f, 0.2f}, {1.8f, 3.0f, 1.8f}}};
    buildBroad(m, lod, {0.55f, 0.52f, 0.45f}, {0.36f, 0.46f, 0.20f}, trunk, 0.4f, 0.1f, {}, crown, 0.3f, 1700u,
               kTexBark, 0.5f);
}

void buildBlossom(PropMesh& m, int lod) {
    // A small orchard tree in bloom: dark twisting stem, round crown of blossom.
    std::vector<Vec3> trunk = {{0, -1, 0}, {0.3f, 1.8f, 0.2f}, {0.1f, 3.2f, -0.1f}};
    std::vector<LimbSpec> limbs = {{{0.1f, 2.8f, 0}, {2.0f, 4.6f, 0.8f}, 0.14f, 0.06f},
                                   {{0.1f, 3.0f, 0}, {-1.8f, 4.8f, -0.6f}, 0.13f, 0.06f},
                                   {{0.1f, 3.1f, 0}, {0.2f, 5.0f, -1.9f}, 0.12f, 0.05f}};
    std::vector<Blob> crown = {{{0.2f, 5.4f, 0}, {2.8f, 1.9f, 2.8f}}, {{2.1f, 4.9f, 0.8f}, {1.8f, 1.4f, 1.8f}},
                               {{-1.9f, 5.0f, -0.6f}, {1.8f, 1.4f, 1.8f}}, {{0.2f, 5.0f, -2.0f}, {1.6f, 1.3f, 1.6f}}};
    buildBroad(m, lod, {0.36f, 0.28f, 0.24f}, {0.82f, 0.62f, 0.70f}, trunk, 0.24f, 0.14f, limbs, crown, 0.6f, 1800u,
               kTexBark, 0.5f);
}

void buildHawthorn(PropMesh& m, int lod) {
    // A gnarled little hedge tree, several stems, dusted with white flowers.
    Part bark({0.38f, 0.32f, 0.28f}, kTexBark), leaves({0.32f, 0.42f, 0.22f}, kTexFoliage),
        flowers({0.92f, 0.92f, 0.86f}, kTexFoliage);
    int sides = sidesFor(lod, 5, 4, 3);
    addPath(bark, sides, {{0, -1, 0}, {0.5f, 1.5f, 0.2f}, {0.2f, 3.0f, 0.5f}}, 0.26f, 0.12f);
    if (lod < 2) {
        addPath(bark, sides, {{0.1f, -1, 0}, {-0.6f, 1.4f, -0.3f}, {-1.0f, 2.8f, 0.1f}}, 0.2f, 0.1f);
        addPath(bark, 3, {{0, -1, 0.1f}, {0.2f, 1.2f, -0.8f}, {0.6f, 2.6f, -1.2f}}, 0.16f, 0.08f);
    }
    std::vector<Blob> crown = {{{0.2f, 4.0f, 0.4f}, {2.4f, 1.6f, 2.2f}}, {{-1.2f, 3.6f, 0.0f}, {1.8f, 1.4f, 1.8f}},
                               {{0.7f, 3.4f, -1.3f}, {1.7f, 1.3f, 1.7f}}};
    addCrown(leaves, lod, crown, 0.5f, 1900u);
    if (lod == 0)  // flowers dotted over the crown's surface
        for (size_t c = 0; c < crown.size(); ++c)
            for (int k = 0; k < 7; ++k) {
                float a = rnd(k, (int)c, 1901u) * 2 * kPi, up = 0.15f + 1.1f * rnd(k, (int)c + 9, 1901u);
                Vec3 d{std::cos(a) * std::cos(up), std::sin(up), std::sin(a) * std::cos(up)};
                Vec3 p = crown[c].c + Vec3{d.x * crown[c].r.x, d.y * crown[c].r.y, d.z * crown[c].r.z} * 1.02f;
                addBlob(flowers, 0, p, {0.22f, 0.16f, 0.22f}, 0.3f, 1902u + k, 0.8f, 1.0f);
            }
    Vec3 mid{0, 3.8f, 0};
    bark.emit(m, true);
    leaves.emit(m, true, &mid, 0.5f);
    if (!flowers.empty()) flowers.emit(m, true, &mid, 0.5f);
}

void buildChestnut(PropMesh& m, int lod) {
    std::vector<Vec3> trunk = {{0, -1, 0}, {0.2f, 3, 0.1f}, {0.3f, 6.5f, 0.1f}};
    std::vector<LimbSpec> limbs = {{{0.3f, 5.0f, 0.1f}, {3.6f, 8.0f, 1.0f}, 0.3f, 0.12f},
                                   {{0.3f, 5.4f, 0.1f}, {-3.2f, 8.4f, -1.4f}, 0.3f, 0.12f},
                                   {{0.3f, 5.6f, 0.1f}, {0.4f, 8.6f, 3.4f}, 0.26f, 0.1f}};
    std::vector<Blob> crown = {{{0.3f, 11.0f, 0.1f}, {5.4f, 4.2f, 5.4f}}, {{4.2f, 8.4f, 1.2f}, {3.6f, 3.0f, 3.4f}},
                               {{-3.8f, 8.8f, -1.6f}, {3.6f, 3.0f, 3.6f}}, {{0.4f, 8.6f, 3.8f}, {3.4f, 2.9f, 3.2f}},
                               {{0.2f, 8.4f, -3.8f}, {3.4f, 2.8f, 3.4f}}};
    buildBroad(m, lod, {0.40f, 0.33f, 0.27f}, {0.27f, 0.38f, 0.17f}, trunk, 0.8f, 0.45f, limbs, crown, 0.3f, 2000u);
}

void buildGoldAsh(PropMesh& m, int lod) {
    // Light, open crown of many small clumps in yellow-green; a pale trunk.
    std::vector<Vec3> trunk = {{0, -1, 0}, {-0.2f, 4, 0.1f}, {0.1f, 8, 0}};
    std::vector<LimbSpec> limbs = {{{0, 6, 0}, {2.8f, 10.0f, 0.6f}, 0.18f, 0.07f},
                                   {{0, 6.5f, 0}, {-2.4f, 10.6f, -1.0f}, 0.17f, 0.07f},
                                   {{0, 7.0f, 0}, {0.4f, 11.0f, 2.6f}, 0.15f, 0.06f},
                                   {{0, 7.2f, 0}, {0.6f, 10.8f, -2.6f}, 0.15f, 0.06f}};
    std::vector<Blob> crown = {{{2.9f, 10.6f, 0.6f}, {2.0f, 1.6f, 2.0f}}, {{-2.5f, 11.2f, -1.0f}, {2.0f, 1.6f, 2.0f}},
                               {{0.4f, 11.6f, 2.7f}, {1.9f, 1.5f, 1.9f}}, {{0.6f, 11.4f, -2.7f}, {1.9f, 1.5f, 1.9f}},
                               {{0.1f, 12.8f, 0.0f}, {2.4f, 1.8f, 2.4f}}, {{1.6f, 9.2f, -1.2f}, {1.5f, 1.2f, 1.5f}}};
    buildBroad(m, lod, {0.60f, 0.57f, 0.50f}, {0.56f, 0.55f, 0.22f}, trunk, 0.45f, 0.22f, limbs, crown, 0.45f, 2100u);
}

// ---------------------------------------------------------------------------------------
// Arctic
// ---------------------------------------------------------------------------------------
void buildFrostSpruce(PropMesh& m, int lod) {
    ConiferSpec c{{0.48f, 0.40f, 0.36f}, {0.20f, 0.30f, 0.26f}, 15.0f, 0.32f, 1.4f, 2.4f, 0.7f, 0.9f, 7};
    c.snow = true;
    c.seed = 2200;
    buildConifer(m, lod, c);
}

void buildKrummholz(PropMesh& m, int lod) {
    // A wind-crippled spruce: a crooked trunk, needles only on the sheltered side, and a
    // thick low mat at its foot where the snow protects it. Bare stubs face the wind.
    Part bark({0.44f, 0.39f, 0.34f}, kTexBark), needles({0.24f, 0.32f, 0.24f}, kTexFoliage),
        snow(kSnowColor, kTexSnow);
    std::vector<Vec3> trunk = {{0, -0.5f, 0}, {0.3f, 1.4f, 0.1f}, {0.9f, 2.9f, 0.2f}, {1.2f, 4.2f, 0.1f}};
    if (lod == 0) addPath(bark, 5, trunk, 0.26f, 0.07f);
    else addPath(bark, 3, {trunk.front(), trunk.back()}, 0.26f, 0.09f);
    if (lod == 0) {
        addLimb(bark, 3, {0.4f, 1.8f, 0.1f}, {-0.9f, 2.4f, 0.3f}, 0.07f, 0.02f);
        addLimb(bark, 3, {0.8f, 2.8f, 0.2f}, {-0.3f, 3.3f, -0.4f}, 0.06f, 0.02f);
    }
    std::vector<Blob> crown = {{{0.4f, 0.5f, 0.1f}, {2.6f, 0.75f, 2.0f}},
                               {{1.6f, 2.2f, 0.2f}, {1.4f, 0.55f, 0.9f}},
                               {{1.9f, 3.3f, 0.2f}, {1.1f, 0.45f, 0.7f}},
                               {{1.6f, 4.2f, 0.1f}, {0.7f, 0.4f, 0.5f}}};
    if (lod == 1) crown.resize(2);
    for (size_t i = 0; i < crown.size(); ++i)
        addBlob(needles, lod == 0 ? 1 : 0, crown[i].c, crown[i].r, 0.5f, 2300u + (uint32_t)i, 0.4f, 1.0f);
    if (lod == 0) addBlob(snow, 0, {0.4f, 1.05f, 0.1f}, {1.9f, 0.3f, 1.4f}, 0.4f, 2310u, 0.9f, 1.0f);
    Vec3 mid{0.9f, 1.0f, 0};
    bark.emit(m, true);
    needles.emit(m, true, &mid, 0.5f);
    if (!snow.empty()) snow.emit(m, true);
}

void buildLarch(PropMesh& m, int lod) {
    // Airy golden conifer: few sides, sparse tiers.
    ConiferSpec c{{0.48f, 0.36f, 0.30f}, {0.64f, 0.52f, 0.22f}, 17.0f, 0.34f, 2.6f, 3.4f, 0.7f, 1.1f, 7};
    c.seed = 2400;
    c.fill = 1.3f;
    buildConifer(m, lod, c);
}

void buildWhitewood(PropMesh& m, int lod) {
    // Pale-barked northern tree with frosted, blue-white leaves.
    std::vector<Vec3> trunk = {{0, -1, 0}, {0.3f, 4, 0}, {-0.1f, 9, 0.2f}};
    std::vector<LimbSpec> limbs = {{{0, 6, 0.1f}, {2.2f, 9.0f, 0.4f}, 0.14f, 0.06f},
                                   {{0, 6.6f, 0.1f}, {-2.0f, 9.6f, -0.4f}, 0.13f, 0.05f}};
    std::vector<Blob> crown = {{{-0.1f, 10.6f, 0.2f}, {2.6f, 3.0f, 2.6f}}, {{2.2f, 9.2f, 0.4f}, {1.8f, 1.8f, 1.8f}},
                               {{-2.0f, 9.8f, -0.4f}, {1.8f, 1.8f, 1.8f}}, {{0.4f, 8.0f, -1.4f}, {1.6f, 1.5f, 1.6f}}};
    buildBroad(m, lod, {0.86f, 0.87f, 0.90f}, {0.62f, 0.72f, 0.74f}, trunk, 0.32f, 0.16f, limbs, crown, 0.45f, 2500u,
               kTexBirch, 0.55f);
}

void buildIcebloom(PropMesh& m, int lod) {
    // A fantasy tree of ice: pale twisting trunk, crown of glowing crystal shards.
    Part bark({0.74f, 0.82f, 0.90f}, kTexBirch), ice({0.55f, 0.80f, 0.95f}, kTexFungus | kGlow);
    int sides = sidesFor(lod, 6, 4, 3);
    addPath(bark, sides, {{0, -1, 0}, {0.5f, 2.5f, 0.2f}, {-0.3f, 5.0f, -0.1f}, {0.2f, 7.0f, 0.1f}}, 0.38f, 0.12f);
    Vec3 hub{0.2f, 7.0f, 0.1f};
    int n = vn(lod == 0 ? 16 : lod == 1 ? 7 : 4);
    for (int k = 0; k < n; ++k) {
        float yaw = k * 2.39996f;
        float up = 0.55f + 0.85f * rnd(k, 1, 2600u);
        float len = 3.0f + 3.2f * rnd(k, 2, 2600u);
        Vec3 base = hub + Vec3{0, -0.6f + 1.2f * rnd(k, 3, 2600u), 0};
        addCrystal(ice, base, dirFromYaw(yaw, up), len, lod == 2 ? 0.7f : 0.42f);
    }
    bark.emit(m, true);
    ice.emit(m, false);
}

void buildJuniper(PropMesh& m, int lod) {
    // Low, spreading blue-green shrub-tree.
    Part bark({0.40f, 0.33f, 0.28f}, kTexBark), needles({0.24f, 0.32f, 0.27f}, kTexFoliage);
    if (lod == 0) addPath(bark, 4, {{0, -0.5f, 0}, {0.2f, 0.8f, 0.1f}, {0, 1.6f, -0.1f}}, 0.16f, 0.06f);
    std::vector<Blob> crown = {{{0, 1.5f, 0}, {1.6f, 1.2f, 1.6f}}, {{1.2f, 0.9f, 0.6f}, {1.2f, 0.9f, 1.2f}},
                               {{-1.0f, 0.9f, -0.6f}, {1.2f, 0.8f, 1.2f}}};
    if (lod > 0) crown = {{{0.1f, 1.2f, 0}, {2.2f, 1.4f, 2.0f}}};
    for (size_t i = 0; i < crown.size(); ++i)
        addBlob(needles, lod == 0 ? 1 : 0, crown[i].c, crown[i].r, 0.5f, 2700u + (uint32_t)i, 0.4f, 1.0f);
    Vec3 mid{0, 0.6f, 0};
    bark.emit(m, true);
    needles.emit(m, true, &mid, 0.5f);
}

// ---------------------------------------------------------------------------------------
// Mountains
// ---------------------------------------------------------------------------------------
void buildCragPine(PropMesh& m, int lod) {
    // Wind-bent pine: leaning trunk, flat table of needles pushed to the lee side.
    std::vector<Vec3> trunk = {{0, -1, 0}, {0.8f, 3.5f, 0.1f}, {2.2f, 7.0f, 0.3f}, {3.0f, 9.2f, 0.2f}};
    std::vector<LimbSpec> limbs = {{{1.6f, 6.0f, 0.2f}, {4.8f, 7.2f, 0.9f}, 0.16f, 0.07f},
                                   {{2.4f, 7.6f, 0.3f}, {5.6f, 8.6f, -0.6f}, 0.14f, 0.06f}};
    std::vector<Blob> crown = {{{3.6f, 9.6f, 0.2f}, {3.2f, 1.0f, 2.4f}}, {{5.2f, 7.6f, 0.8f}, {2.2f, 0.8f, 1.6f}},
                               {{5.8f, 8.8f, -0.6f}, {2.0f, 0.7f, 1.5f}}};
    buildBroad(m, lod, {0.45f, 0.38f, 0.32f}, {0.22f, 0.32f, 0.22f}, trunk, 0.42f, 0.16f, limbs, crown, 0.45f, 2800u,
               kTexBark, 0.4f);
}

void buildBristlecone(PropMesh& m, int lod) {
    // Ancient and twisted: a thick, silvered, half-dead trunk with a few tufts of needles.
    Part bark({0.64f, 0.60f, 0.54f}, kTexBark), needles({0.20f, 0.28f, 0.22f}, kTexFoliage);
    int sides = sidesFor(lod, 7, 5, 3);
    addPath(bark, sides, {{0, -1, 0}, {0.6f, 1.6f, 0.4f}, {-0.2f, 3.4f, 0.6f}, {0.4f, 5.4f, -0.2f}}, 0.85f, 0.25f);
    if (lod < 2) {
        addLimb(bark, 3, {0.2f, 3.0f, 0.5f}, {-2.6f, 5.6f, 1.2f}, 0.2f, 0.05f);   // dead, bare
        addLimb(bark, 3, {0.4f, 4.4f, 0.0f}, {2.4f, 6.2f, -0.8f}, 0.18f, 0.07f);
        addLimb(bark, 3, {0.3f, 5.0f, -0.1f}, {-0.6f, 7.0f, -1.8f}, 0.16f, 0.06f);
    }
    std::vector<Blob> tufts = {{{2.6f, 6.4f, -0.8f}, {1.4f, 0.9f, 1.2f}}, {{-0.7f, 7.3f, -1.9f}, {1.3f, 0.9f, 1.2f}},
                               {{0.5f, 6.2f, -0.2f}, {1.2f, 1.0f, 1.2f}}};
    addCrown(needles, lod, tufts, 0.5f, 2900u);
    Vec3 mid{0.6f, 6.4f, -0.8f};
    bark.emit(m, true);
    needles.emit(m, true, &mid, 0.4f);
}

void buildStoneCedar(PropMesh& m, int lod) {
    // Broad, flat plates of blue-green needles in layers along a tall trunk.
    Part bark({0.42f, 0.34f, 0.28f}, kTexBark), needles({0.24f, 0.36f, 0.28f}, kTexFoliage);
    int sides = sidesFor(lod, 7, 5, 3);
    addPath(bark, sides, {{0, -1, 0}, {0.2f, 6, 0.1f}, {0.1f, 14, 0}}, 0.7f, 0.2f);
    struct Plate { float y, r, dx, dz; };
    const Plate plates[5] = {{5.5f, 5.6f, 0.8f, 0.4f}, {8.0f, 4.8f, -0.8f, -0.2f}, {10.4f, 4.0f, 0.5f, -0.6f},
                             {12.4f, 3.0f, -0.3f, 0.5f}, {14.2f, 2.0f, 0.1f, 0}};
    int n = lod == 0 ? 5 : lod == 1 ? 3 : 0;
    for (int k = 0; k < n; ++k) {
        int i = lod == 1 ? k * 2 : k;
        addBlob(needles, lod == 0 ? 1 : 0, {plates[i].dx, plates[i].y, plates[i].dz}, {plates[i].r, 0.85f, plates[i].r},
                0.4f, 3000u + i, 0.35f, 1.0f);
        if (lod == 0 && i < 3)
            addLimb(bark, 3, {0.2f, plates[i].y - 0.6f, 0.1f}, {plates[i].dx * 3, plates[i].y - 0.2f, plates[i].dz * 3},
                    0.2f, 0.08f);
    }
    if (lod == 2) addTier(needles, 6, 4.6f, 10.5f, 5.2f, 0.3f, 3010u, 0.5f);
    Vec3 mid{0, 9, 0};
    bark.emit(m, true);
    needles.emit(m, true, &mid, 0.35f);
}

void buildRowan(PropMesh& m, int lod) {
    // Mountain ash: a small tree with a feathery crown and bright red berry clusters.
    Part bark({0.52f, 0.48f, 0.44f}, kTexBark), leaves({0.32f, 0.44f, 0.20f}, kTexFoliage),
        berries({0.86f, 0.20f, 0.12f}, kTexBark);
    int sides = sidesFor(lod, 5, 4, 3);
    addPath(bark, sides, {{0, -1, 0}, {0.2f, 3, 0}, {0.1f, 6, 0.2f}}, 0.24f, 0.1f);
    if (lod < 2) {
        addLimb(bark, 3, {0.15f, 4.0f, 0.1f}, {1.8f, 6.6f, 0.4f}, 0.1f, 0.04f);
        addLimb(bark, 3, {0.15f, 4.4f, 0.1f}, {-1.6f, 6.8f, -0.6f}, 0.1f, 0.04f);
    }
    std::vector<Blob> crown = {{{0.1f, 7.6f, 0.2f}, {2.2f, 1.8f, 2.2f}}, {{1.8f, 6.8f, 0.4f}, {1.6f, 1.3f, 1.5f}},
                               {{-1.6f, 7.0f, -0.6f}, {1.6f, 1.3f, 1.6f}}};
    addCrown(leaves, lod, crown, 0.5f, 3100u);
    if (lod == 0)
        for (int k = 0; k < 7; ++k) {
            float a = k * 0.9f, r = 1.7f + 0.5f * rnd(k, 0, 3101u);
            addBlob(berries, 0, {std::cos(a) * r, 6.2f + 1.4f * rnd(k, 1, 3101u), std::sin(a) * r},
                    {0.32f, 0.26f, 0.32f}, 0.5f, 3102u + k, 0.6f, 1.0f);
        }
    else if (lod == 1)
        for (int k = 0; k < 3; ++k) {
            float a = k * 2.1f;
            addBlob(berries, 0, {std::cos(a) * 2.0f, 6.6f, std::sin(a) * 2.0f}, {0.4f, 0.32f, 0.4f}, 0.3f, 3110u + k,
                    0.6f, 1.0f);
        }
    Vec3 mid{0, 7, 0};
    bark.emit(m, true);
    leaves.emit(m, true, &mid, 0.5f);
    if (!berries.empty()) berries.emit(m, true);
}

void buildEmberleaf(PropMesh& m, int lod) {
    // Grows on old lava fields: charred black bark, crimson and ember-orange leaves.
    std::vector<Vec3> trunk = {{0, -1, 0}, {-0.4f, 3, 0.2f}, {0.3f, 6.5f, -0.2f}, {0.0f, 9, 0}};
    std::vector<LimbSpec> limbs = {{{0, 6, 0}, {2.8f, 9.0f, 1.0f}, 0.2f, 0.08f},
                                   {{0, 6.5f, 0}, {-2.6f, 9.6f, -0.8f}, 0.2f, 0.08f},
                                   {{0, 7.4f, 0}, {0.6f, 10.2f, -2.4f}, 0.16f, 0.06f}};
    std::vector<Blob> crown = {{{0, 10.8f, 0}, {3.2f, 2.4f, 3.2f}}, {{2.9f, 9.6f, 1.0f}, {2.2f, 1.7f, 2.2f}},
                               {{-2.7f, 10.0f, -0.8f}, {2.2f, 1.7f, 2.2f}}, {{0.6f, 10.4f, -2.5f}, {2.0f, 1.6f, 2.0f}}};
    buildBroad(m, lod, {0.18f, 0.16f, 0.15f}, {0.74f, 0.30f, 0.16f}, trunk, 0.45f, 0.2f, limbs, crown, 0.45f, 3200u);
}

// ---------------------------------------------------------------------------------------
// Desert
// ---------------------------------------------------------------------------------------
void buildColumnCactus(PropMesh& m, int lod) {
    Part body({0.40f, 0.52f, 0.30f}, kTexBark), flowers({0.92f, 0.86f, 0.70f}, kTexFungus);
    int sides = sidesFor(lod, 9, 6, 4);
    addLimb(body, sides, Vec3{0, -0.5f, 0}, Vec3{0, 5.4f, 0}, 0.42f, 0.36f, 0.6f, 0.9f);
    addBlob(body, 0, Vec3{0, 5.4f, 0}, {0.36f, 0.32f, 0.36f}, 0.0f, 950u, 0.9f, 1.0f);
    if (lod < 2) {
        const Vec3 at[3] = {{0, 1.9f, 0}, {0, 2.8f, 0}, {0, 3.4f, 0}};
        const Vec3 dir[3] = {{1, 0, 0.2f}, {-0.9f, 0, -0.3f}, {0.1f, 0, 1.0f}};
        int arms = lod == 0 ? 3 : 2;
        for (int k = 0; k < arms; ++k) {
            Vec3 elbow = at[k] + dir[k] * 0.95f + Vec3{0, 0.25f, 0};
            Vec3 top = elbow + Vec3{0, k == 1 ? 1.3f : k == 2 ? 0.9f : 1.8f, 0};
            addLimb(body, sides, at[k], elbow, 0.24f, 0.22f, 0.6f, 0.8f);
            addLimb(body, sides, elbow, top, 0.22f, 0.2f, 0.8f, 0.95f);
            if (lod == 0) {
                addBlob(body, 0, top, {0.2f, 0.17f, 0.2f}, 0.0f, 951u + k, 0.9f, 1.0f);
                addBlob(flowers, 0, top + Vec3{0, 0.18f, 0}, {0.12f, 0.08f, 0.12f}, 0.2f, 960u + k, 0.9f, 1.0f);
            }
        }
    }
    body.emit(m, true);
    if (!flowers.empty()) flowers.emit(m, true);
}

void buildSpikecrown(PropMesh& m, int lod) {
    // Forked, shaggy-barked trunk with a spiky rosette at the end of each branch.
    Part bark({0.50f, 0.44f, 0.36f}, kTexBark), spikes({0.42f, 0.52f, 0.30f}, kTexFoliage);
    int sides = sidesFor(lod, 6, 4, 3);
    addPath(bark, sides, {{0, -0.5f, 0}, {0.1f, 2.6f, 0}, {0.2f, 3.6f, 0.1f}}, 0.4f, 0.28f);
    const Vec3 tips[4] = {{1.8f, 5.6f, 0.5f}, {-1.6f, 6.2f, -0.4f}, {0.3f, 6.8f, -1.4f}, {-0.2f, 5.0f, 1.6f}};
    int branches = lod == 2 ? 2 : g.parts < 0 ? 3 : 4;
    for (int k = 0; k < branches; ++k) {
        Vec3 elbow = Vec3{0.2f, 3.6f, 0.1f} + (tips[k] - Vec3{0.2f, 3.6f, 0.1f}) * 0.5f + Vec3{0, 0.3f, 0};
        if (lod == 2) addLimb(bark, 3, {0.2f, 3.4f, 0.1f}, tips[k], 0.24f, 0.18f);
        else addPath(bark, sides, {{0.2f, 3.4f, 0.1f}, elbow, tips[k]}, 0.24f, 0.18f);
        int n = lod == 0 ? 14 : lod == 1 ? 6 : 0;
        for (int i = 0; i < n; ++i) {
            float yaw = i * 2.39996f + k;
            float up = -0.3f + 1.6f * (i + 0.5f) / n;
            addSpike(spikes, tips[k], dirFromYaw(yaw, std::min(up, 1.45f)), 1.5f, 0.13f);
        }
        if (lod == 2) addBlob(spikes, 0, tips[k], {1.3f, 1.1f, 1.3f}, 0.5f, 3300u + k, 0.5f, 1.0f);
    }
    bark.emit(m, true);
    spikes.emit(m, lod == 2);
}

void buildDatePalm(PropMesh& m, int lod) {
    buildPalm(m, lod, {0.56f, 0.46f, 0.34f}, {0.40f, 0.48f, 0.24f}, {0.58f, 0.32f, 0.12f}, 11.0f, 0.4f, 14, 4.6f,
              3400u);
}

void buildJugtree(PropMesh& m, int lod) {
    // Fat, bottle-shaped trunk that stores water; short stubby branches; sparse leaves.
    Part bark({0.64f, 0.57f, 0.50f}, kTexBark), leaves({0.36f, 0.46f, 0.22f}, kTexFoliage);
    int sides = sidesFor(lod, 10, 7, 5);
    addLimb(bark, sides, {0, -1, 0}, {0, 1.5f, 0}, 1.7f, 2.0f, 0.5f, 0.75f);
    addLimb(bark, sides, {0, 1.5f, 0}, {0, 4.5f, 0}, 2.0f, 1.6f, 0.75f, 0.85f);
    addLimb(bark, sides, {0, 4.5f, 0}, {0, 7.0f, 0}, 1.6f, 0.6f, 0.85f, 0.9f);
    std::vector<Blob> crown;
    int n = vn(lod == 0 ? 6 : lod == 1 ? 4 : 0);
    for (int k = 0; k < n; ++k) {
        float a = k * 2 * kPi / n;
        Vec3 tip{std::cos(a) * 3.0f, 8.4f + 0.6f * rnd(k, 0, 3500u), std::sin(a) * 3.0f};
        addLimb(bark, 4, {0, 6.6f, 0}, tip, 0.32f, 0.14f);
        crown.push_back({tip + Vec3{0, 0.4f, 0}, {1.5f, 0.9f, 1.5f}});
    }
    if (lod == 2) crown = {{{0, 8.6f, 0}, {3.8f, 1.2f, 3.8f}}};
    for (size_t i = 0; i < crown.size(); ++i)
        addBlob(leaves, lod == 0 ? 1 : 0, crown[i].c, crown[i].r, 0.5f, 3510u + (uint32_t)i, 0.4f, 1.0f);
    Vec3 mid{0, 8.5f, 0};
    bark.emit(m, true);
    leaves.emit(m, true, &mid, 0.5f);
}

void buildThornAcacia(PropMesh& m, int lod) {
    // Thin forking trunk and a wide, flat-topped umbrella of dusty olive leaves.
    std::vector<Vec3> trunk = {{0, -1, 0}, {0.3f, 2.5f, 0.1f}, {0.2f, 3.6f, 0}};
    std::vector<LimbSpec> limbs = {{{0.2f, 3.4f, 0}, {2.8f, 6.6f, 0.8f}, 0.18f, 0.08f},
                                   {{0.2f, 3.4f, 0}, {-2.6f, 6.8f, -0.6f}, 0.17f, 0.08f},
                                   {{0.2f, 3.6f, 0}, {0.4f, 6.9f, -2.4f}, 0.15f, 0.07f}};
    std::vector<Blob> crown = {{{0.2f, 7.2f, 0}, {5.2f, 0.9f, 5.0f}}, {{2.6f, 7.0f, 1.0f}, {2.6f, 0.7f, 2.4f}},
                               {{-2.6f, 7.1f, -0.8f}, {2.6f, 0.7f, 2.4f}}};
    buildBroad(m, lod, {0.38f, 0.32f, 0.28f}, {0.44f, 0.48f, 0.24f}, trunk, 0.26f, 0.18f, limbs, crown, 0.4f, 3600u,
               kTexBark, 0.45f);
}

void buildPaddleCactus(PropMesh& m, int lod) {
    // A clump of flat oval pads stacked on each other, with pink fruit on top.
    Part body({0.44f, 0.56f, 0.32f}, kTexFungus), fruit({0.80f, 0.32f, 0.48f}, kTexFungus);
    struct Pad { Vec3 c; float yaw, tilt; float r; };
    const Pad pads[7] = {{{0, 0.5f, 0}, 0.2f, 0, 0.75f},     {{0.6f, 1.3f, 0.1f}, 0.8f, 0.4f, 0.6f},
                         {{-0.5f, 1.2f, 0}, -0.3f, -0.3f, 0.6f}, {{0.9f, 2.0f, 0.3f}, 1.2f, 0.2f, 0.5f},
                         {{-0.8f, 1.9f, 0.1f}, 0.1f, -0.5f, 0.5f}, {{0.2f, 1.4f, 0.5f}, 2.0f, 0.1f, 0.55f},
                         {{0.1f, 2.1f, 0.6f}, 1.7f, 0.3f, 0.45f}};
    int n = lod == 0 ? 7 : 4;
    for (int k = 0; k < n; ++k) {
        const Pad& p = pads[k];
        Vec3 r{p.r * std::fabs(std::cos(p.yaw)) + 0.12f, p.r * 1.25f, p.r * std::fabs(std::sin(p.yaw)) + 0.12f};
        addBlob(body, 0, p.c, r, 0.08f, 3700u + k, 0.5f, 1.0f);
        if (lod == 0 && k >= 3)
            addBlob(fruit, 0, p.c + Vec3{0, p.r * 1.25f, 0}, {0.1f, 0.13f, 0.1f}, 0.1f, 3710u + k, 0.8f, 1.0f);
    }
    body.emit(m, true);
    if (!fruit.empty()) fruit.emit(m, true);
}

// ---------------------------------------------------------------------------------------
// Swamp
// ---------------------------------------------------------------------------------------
void addHangingMoss(Part& moss, int lod, const std::vector<Blob>& over, int perBlob, uint32_t seed) {
    if (lod == 2) return;
    int n = lod == 0 ? perBlob : std::max(1, perBlob / 3);
    for (size_t b = 0; b < over.size(); ++b)
        for (int k = 0; k < n; ++k) {
            float a = rnd(k, (int)b, seed) * 2 * kPi, rr = 0.5f + 0.45f * rnd(k, (int)b + 50, seed);
            Vec3 top = over[b].c + Vec3{std::cos(a) * over[b].r.x * rr, -over[b].r.y * 0.6f, std::sin(a) * over[b].r.z * rr};
            float len = 1.4f + 2.2f * rnd(k, (int)b + 90, seed);
            addStrand(moss, top, len, lod == 0 ? 0.35f : 0.7f, a, 0.15f);
        }
}

void buildCypress(PropMesh& m, int lod) {
    // Swollen, fluted base with knees poking up around it; tall trunk; narrow flat-topped crown.
    Part bark({0.50f, 0.42f, 0.36f}, kTexBark), needles({0.34f, 0.40f, 0.22f}, kTexFoliage),
        moss({0.60f, 0.62f, 0.52f}, kTexFoliage, true);
    int sides = sidesFor(lod, 8, 5, 3);
    addLimb(bark, sides, {0, -1, 0}, {0, 2.2f, 0}, 1.5f, 0.55f, 0.45f, 0.8f);
    addLimb(bark, sides, {0, 2.2f, 0}, {0.2f, 15.5f, 0.1f}, 0.55f, 0.2f, 0.8f, 0.9f);
    if (lod == 0)
        for (int k = 0; k < 6; ++k) {
            float a = k * 1.1f + 0.3f, r = 2.4f + 1.4f * rnd(k, 0, 3800u);
            addLimb(bark, 4, {std::cos(a) * r, -0.4f, std::sin(a) * r}, {std::cos(a) * r, 0.5f + 0.4f * rnd(k, 1, 3800u), std::sin(a) * r},
                    0.2f, 0.06f);
        }
    std::vector<Blob> crown = {{{0.2f, 15.2f, 0.1f}, {3.4f, 1.6f, 3.4f}}, {{1.6f, 12.6f, 0.6f}, {2.4f, 1.3f, 2.2f}},
                               {{-1.4f, 11.0f, -0.6f}, {2.2f, 1.2f, 2.2f}}, {{0.4f, 9.4f, -1.2f}, {1.8f, 1.0f, 1.8f}}};
    addCrown(needles, lod, crown, 0.45f, 3810u);
    addHangingMoss(moss, lod, crown, 4, 3820u);
    if (lod < 2)
        for (const Blob& b : crown) addLimb(bark, 3, {0.15f, b.c.y - 0.6f, 0.05f}, b.c, 0.12f, 0.05f);
    Vec3 mid{0, 13, 0};
    bark.emit(m, true);
    needles.emit(m, true, &mid, 0.45f);
    if (!moss.empty()) moss.emit(m, false);
}

void buildWillow(PropMesh& m, int lod) {
    // Short, thick trunk; a dome of leaves with long strands hanging almost to the ground.
    Part bark({0.40f, 0.36f, 0.30f}, kTexBark), leaves({0.40f, 0.50f, 0.22f}, kTexFoliage),
        strands({0.36f, 0.45f, 0.20f}, kTexFoliage, true);
    int sides = sidesFor(lod, 7, 5, 3);
    addPath(bark, sides, {{0, -1, 0}, {0.4f, 2.5f, 0.1f}, {0.2f, 4.5f, 0}}, 0.75f, 0.4f);
    if (lod < 2) {
        addLimb(bark, 4, {0.2f, 4.2f, 0}, {3.0f, 7.8f, 0.8f}, 0.3f, 0.12f);
        addLimb(bark, 4, {0.2f, 4.4f, 0}, {-2.8f, 8.0f, -0.6f}, 0.3f, 0.12f);
    }
    std::vector<Blob> crown = {{{0.2f, 8.8f, 0}, {4.6f, 2.6f, 4.6f}}, {{3.0f, 8.0f, 0.8f}, {2.6f, 1.8f, 2.6f}},
                               {{-2.8f, 8.2f, -0.6f}, {2.6f, 1.8f, 2.6f}}};
    addCrown(leaves, lod, crown, 0.35f, 3900u);
    if (lod < 2) {
        int n = vn(lod == 0 ? 44 : 14);
        for (int k = 0; k < n; ++k) {
            float a = k * 2.39996f, rr = 3.0f + 2.0f * rnd(k, 0, 3901u);
            Vec3 top{0.2f + std::cos(a) * rr, 8.4f - 0.4f * rr + 0.6f * rnd(k, 1, 3901u), std::sin(a) * rr};
            float len = 4.0f + 2.2f * rnd(k, 2, 3901u);
            addStrand(strands, top, len, lod == 0 ? 0.55f : 1.3f, a + kPi * 0.5f, 0.25f);
        }
    } else {
        // Far away: the curtain reads as a skirt under the dome.
        addTier(leaves, 6, 2.6f, 6.2f, 5.0f, 0.0f, 3902u, 0.5f);
    }
    Vec3 mid{0, 7, 0};
    bark.emit(m, true);
    leaves.emit(m, true, &mid, 0.55f);
    if (!strands.empty()) strands.emit(m, false);
}

void buildMangrove(PropMesh& m, int lod) {
    // Arching stilt roots lift the trunk off the mud; a dense dark rounded crown.
    Part bark({0.46f, 0.40f, 0.33f}, kTexBark), leaves({0.22f, 0.34f, 0.16f}, kTexFoliage);
    int sides = sidesFor(lod, 6, 4, 3);
    addPath(bark, sides, {{0, 1.8f, 0}, {0.2f, 4.5f, 0.1f}, {0.1f, 6.5f, 0}}, 0.36f, 0.2f);
    int roots = vn(lod == 0 ? 8 : lod == 1 ? 5 : 3);
    for (int k = 0; k < roots; ++k) {
        float a = k * 2 * kPi / roots + 0.3f * rnd(k, 0, 4000u);
        float r = 2.0f + 1.0f * rnd(k, 1, 4000u);
        Vec3 out{std::cos(a), 0, std::sin(a)};
        Vec3 start = Vec3{0, 2.6f + 0.8f * rnd(k, 2, 4000u), 0};
        Vec3 knee = out * (r * 0.6f) + Vec3{0, 2.4f, 0};
        Vec3 foot = out * r + Vec3{0, -0.8f, 0};
        if (lod == 2) addLimb(bark, 3, start, foot, 0.14f, 0.12f);
        else addPath(bark, lod == 0 ? 4 : 3, {start, knee, foot}, 0.14f, 0.11f);
    }
    std::vector<Blob> crown = {{{0.1f, 8.0f, 0}, {3.8f, 2.4f, 3.8f}}, {{2.4f, 7.0f, 1.0f}, {2.4f, 1.7f, 2.4f}},
                               {{-2.2f, 7.2f, -0.8f}, {2.4f, 1.7f, 2.4f}}, {{0.4f, 7.0f, -2.4f}, {2.2f, 1.6f, 2.2f}}};
    addCrown(leaves, lod, crown, 0.4f, 4010u);
    Vec3 mid{0, 7.4f, 0};
    bark.emit(m, true);
    leaves.emit(m, true, &mid, 0.55f);
}

void buildMossOak(PropMesh& m, int lod) {
    // Low, wide limbs reaching sideways, sparse leaves, draped in grey hanging moss.
    Part bark({0.36f, 0.34f, 0.30f}, kTexBark), leaves({0.26f, 0.34f, 0.17f}, kTexFoliage),
        moss({0.58f, 0.60f, 0.50f}, kTexFoliage, true);
    int sides = sidesFor(lod, 7, 5, 3);
    addPath(bark, sides, {{0, -1, 0}, {0.2f, 2, 0.1f}, {0.1f, 3.6f, 0}}, 0.95f, 0.6f);
    const Vec3 tips[4] = {{7.0f, 5.4f, 1.6f}, {-6.4f, 5.8f, -1.8f}, {1.2f, 6.4f, -6.2f}, {-1.4f, 5.0f, 6.4f}};
    std::vector<Blob> crown;
    for (int k = 0; k < 4; ++k) {
        Vec3 mid = Vec3{0.1f, 3.4f, 0} + (tips[k] - Vec3{0.1f, 3.4f, 0}) * 0.5f + Vec3{0, 1.4f, 0};
        if (lod < 2) addPath(bark, lod == 0 ? 5 : 3, {{0.1f, 3.2f, 0}, mid, tips[k]}, 0.48f, 0.16f);
        crown.push_back({tips[k] + Vec3{0, 1.0f, 0}, {2.8f, 1.5f, 2.6f}});
        crown.push_back({mid + Vec3{0, 1.6f, 0}, {2.4f, 1.4f, 2.4f}});
    }
    if (lod == 1) crown.resize(4);
    addCrown(leaves, lod, crown, 0.45f, 4100u);
    addHangingMoss(moss, lod, crown, 4, 4110u);
    Vec3 c{0, 6, 0};
    bark.emit(m, true);
    leaves.emit(m, true, &c, 0.5f);
    if (!moss.empty()) moss.emit(m, false);
}

void buildTupelo(PropMesh& m, int lod) {
    // Straight trunk with a swollen base and a narrow, dark, glossy crown.
    Part bark({0.38f, 0.34f, 0.30f}, kTexBark), leaves({0.22f, 0.32f, 0.15f}, kTexFoliage);
    int sides = sidesFor(lod, 7, 5, 3);
    addLimb(bark, sides, {0, -1, 0}, {0, 1.6f, 0}, 1.0f, 0.4f, 0.45f, 0.75f);
    addLimb(bark, sides, {0, 1.6f, 0}, {0.1f, 12, 0.1f}, 0.4f, 0.15f, 0.75f, 0.9f);
    std::vector<Blob> crown = {{{0.1f, 12.0f, 0.1f}, {2.4f, 3.6f, 2.4f}}, {{0.8f, 9.0f, 0.4f}, {2.2f, 2.2f, 2.0f}},
                               {{-0.7f, 7.6f, -0.4f}, {1.9f, 1.8f, 1.9f}}, {{0.1f, 14.6f, 0}, {1.4f, 1.6f, 1.4f}}};
    addCrown(leaves, lod, crown, 0.35f, 4200u);
    Vec3 mid{0, 11, 0};
    bark.emit(m, true);
    leaves.emit(m, true, &mid, 0.5f);
}

// ---------------------------------------------------------------------------------------
// Jungle
// ---------------------------------------------------------------------------------------
void buildKapok(PropMesh& m, int lod) {
    // The emergent giant: buttress roots, a tall pale trunk and a broad umbrella crown.
    Part bark({0.62f, 0.58f, 0.50f}, kTexBark), leaves({0.22f, 0.36f, 0.15f}, kTexFoliage);
    Vec3 crownC{0.6f, 22.5f, 0.2f};
    int sides = sidesFor(lod, 8, 5, 3);
    Vec3 lean{0.8f, 0, 0.3f};
    if (lod < 2) {
        int roots = lod == 0 ? 5 : 3;
        for (int k = 0; k < roots; ++k) {
            float a = k * 2 * kPi / roots + 0.4f;
            Vec3 foot{std::cos(a) * 2.6f, -0.6f, std::sin(a) * 2.6f};
            // A buttress is a thin fin: a flattened wedge from the trunk down to the ground.
            Vec3 top{0, 4.5f, 0}, in{std::cos(a) * 0.5f, -0.6f, std::sin(a) * 0.5f};
            Vec3 side = Vec3{-std::sin(a), 0, std::cos(a)} * 0.18f;
            bark.quad(top + side, foot + side, foot - side, top - side, 0.8f, 0.5f);
            bark.tri(top + side, in + side, foot + side, 0.7f, 0.4f, 0.4f);
            bark.tri(top - side, foot - side, in - side, 0.7f, 0.4f, 0.4f);
        }
    }
    addTrunk(bark, sides, -1.0f, 21.0f, 0.75f, 0.32f, lean);
    std::vector<Blob> crown = {{{0.6f, 23.0f, 0.2f}, {5.4f, 2.2f, 5.4f}}, {{4.2f, 21.6f, 1.8f}, {3.6f, 1.6f, 3.4f}},
                               {{-3.0f, 22.0f, -2.0f}, {3.8f, 1.7f, 3.6f}}, {{1.4f, 21.4f, -3.6f}, {3.2f, 1.5f, 3.2f}},
                               {{-0.8f, 21.2f, 3.8f}, {3.2f, 1.5f, 3.2f}}};
    addCrown(leaves, lod, crown, 0.4f, 800u);
    if (lod == 0)
        for (int k = 1; k < 5; ++k) addLimb(bark, 3, Vec3{0.7f, 18.5f + k * 0.4f, 0.25f}, crown[k].c, 0.2f, 0.08f);
    bark.emit(m, true);
    leaves.emit(m, true, &crownC, 0.6f);
}

void buildCoconutPalm(PropMesh& m, int lod) {
    buildPalm(m, lod, {0.60f, 0.52f, 0.42f}, {0.34f, 0.50f, 0.18f}, {0.42f, 0.34f, 0.18f}, 14.0f, 2.6f, 12, 5.4f,
              4300u);
}

void buildBanyan(PropMesh& m, int lod) {
    // A wide crown held up by many pillar-like aerial roots.
    Part bark({0.56f, 0.51f, 0.45f}, kTexBark), leaves({0.20f, 0.34f, 0.14f}, kTexFoliage);
    int sides = sidesFor(lod, 8, 5, 3);
    addPath(bark, sides, {{0, -1, 0}, {0.3f, 4, 0}, {0, 8, 0.2f}}, 1.3f, 0.8f);
    std::vector<Blob> crown = {{{0, 11.0f, 0}, {6.5f, 2.8f, 6.5f}}, {{6.0f, 10.0f, 1.0f}, {4.2f, 2.2f, 4.0f}},
                               {{-5.6f, 10.2f, -1.4f}, {4.2f, 2.2f, 4.2f}}, {{0.8f, 10.0f, -6.0f}, {4.0f, 2.0f, 4.0f}},
                               {{-1.0f, 9.8f, 5.8f}, {4.0f, 2.0f, 4.0f}}};
    addCrown(leaves, lod, crown, 0.35f, 4400u);
    if (lod < 2) {
        for (int k = 1; k < 5; ++k) addLimb(bark, lod == 0 ? 5 : 3, {0, 7.5f, 0}, crown[k].c - Vec3{0, 1.0f, 0}, 0.5f, 0.25f);
        int n = vn(lod == 0 ? 14 : 6);
        for (int k = 0; k < n; ++k) {
            float a = k * 2.39996f, r = 3.0f + 5.0f * rnd(k, 0, 4401u);
            Vec3 top{std::cos(a) * r, 9.0f - r * 0.12f, std::sin(a) * r};
            addLimb(bark, lod == 0 ? 4 : 3, top, top + Vec3{0.1f, -top.y - 1.0f, 0.05f}, 0.12f + 0.1f * rnd(k, 1, 4401u),
                    0.18f + 0.12f * rnd(k, 1, 4401u), 0.5f, 0.5f);
        }
    }
    Vec3 mid{0, 9, 0};
    bark.emit(m, true);
    leaves.emit(m, true, &mid, 0.55f);
}

void buildFern(PropMesh& m, int lod) {
    // Tree fern: a thin, furry dark trunk with a crown of long arching fronds.
    Part bark({0.30f, 0.24f, 0.18f}, kTexBark), fronds({0.30f, 0.50f, 0.18f}, kTexFoliage, lod < 2);
    addPath(bark, sidesFor(lod, 6, 4, 3), {{0, -0.5f, 0}, {0.2f, 2.5f, 0.1f}, {0.1f, 5.0f, 0}}, 0.3f, 0.22f);
    Vec3 top{0.1f, 5.0f, 0};
    int n = vn(lod == 0 ? 12 : lod == 1 ? 6 : 4);
    for (int k = 0; k < n; ++k) {
        float yaw = k * 2 * kPi / n + 0.25f * rnd(k, 0, 4500u);
        addFrond(fronds, top, yaw, 0.6f + 0.4f * rnd(k, 1, 4500u), 3.6f, 0.75f, 1.2f, lod == 0 ? 5 : lod == 1 ? 3 : 1);
    }
    bark.emit(m, true);
    fronds.emit(m, false);
}

void buildBamboo(PropMesh& m, int lod) {
    // A clump of tall, slender green poles with tufts of leaves near the top.
    Part poles({0.56f, 0.66f, 0.32f}, kTexFungus), leaves({0.36f, 0.52f, 0.20f}, kTexFoliage);
    int n = vn(lod == 0 ? 11 : lod == 1 ? 6 : 3);
    for (int k = 0; k < n; ++k) {
        float a = k * 2.39996f, r = 0.3f + 1.1f * rnd(k, 0, 4600u);
        Vec3 base{std::cos(a) * r, -0.5f, std::sin(a) * r};
        float h = 10.0f + 6.0f * rnd(k, 1, 4600u);
        Vec3 top = base + Vec3{std::cos(a) * h * 0.12f, h, std::sin(a) * h * 0.12f};
        if (lod == 2) {
            addLimb(poles, 3, base, top, 0.12f, 0.08f);
        } else {
            int segs = lod == 0 ? 4 : 2;
            for (int s = 0; s < segs; ++s) {  // segments with a slight joint bulge
                Vec3 p0 = base + (top - base) * (s / (float)segs), p1 = base + (top - base) * ((s + 1) / (float)segs);
                addLimb(poles, lod == 0 ? 5 : 3, p0, p1, 0.11f, 0.095f, 0.7f, 0.95f);
            }
        }
        Vec3 tuft = base + (top - base) * 0.9f + Vec3{std::cos(a) * 0.4f, 0, std::sin(a) * 0.4f};
        addBlob(leaves, 0, tuft, {0.9f, 1.7f, 0.9f}, 0.6f, 4610u + k, 0.4f, 1.0f);
        if (lod == 0)
            addBlob(leaves, 0, base + (top - base) * 0.72f + Vec3{std::cos(a + 2) * 0.7f, 0, std::sin(a + 2) * 0.7f},
                    {0.7f, 1.2f, 0.7f}, 0.6f, 4630u + k, 0.4f, 1.0f);
    }
    Vec3 mid{0, 11, 0};
    poles.emit(m, true);
    leaves.emit(m, true, &mid, 0.4f);
}

void buildFlameTree(PropMesh& m, int lod) {
    // A spreading umbrella crown smothered in scarlet-orange flowers.
    std::vector<Vec3> trunk = {{0, -1, 0}, {0.4f, 3, 0.1f}, {0.2f, 5, 0}};
    std::vector<LimbSpec> limbs = {{{0.2f, 4.6f, 0}, {4.0f, 8.0f, 1.0f}, 0.24f, 0.1f},
                                   {{0.2f, 4.8f, 0}, {-3.6f, 8.2f, -1.2f}, 0.24f, 0.1f},
                                   {{0.2f, 5.0f, 0}, {0.6f, 8.4f, -3.8f}, 0.2f, 0.09f},
                                   {{0.2f, 4.9f, 0}, {-0.4f, 8.2f, 3.8f}, 0.2f, 0.09f}};
    std::vector<Blob> crown = {{{0.2f, 9.6f, 0}, {4.2f, 1.6f, 4.2f}}, {{4.2f, 8.8f, 1.0f}, {2.8f, 1.2f, 2.6f}},
                               {{-3.8f, 9.0f, -1.2f}, {2.8f, 1.2f, 2.8f}}, {{0.6f, 9.0f, -4.0f}, {2.6f, 1.1f, 2.6f}},
                               {{-0.4f, 8.8f, 4.0f}, {2.6f, 1.1f, 2.6f}}};
    buildBroad(m, lod, {0.40f, 0.34f, 0.28f}, {0.84f, 0.34f, 0.16f}, trunk, 0.5f, 0.3f, limbs, crown, 0.45f, 4700u);
}

// ---------------------------------------------------------------------------------------
// Mushroom forest
// ---------------------------------------------------------------------------------------
void buildParasol(PropMesh& m, int lod) {
    Part stalk({0.64f, 0.60f, 0.54f}, kTexFungus), cap({0.56f, 0.40f, 0.64f}, kTexFoliage),
        gills({0.40f, 0.32f, 0.38f}, kTexFungus);
    int sides = sidesFor(lod, 12, 8, 6);
    Vec3 p0{0, -1.0f, 0}, p1{0.2f, 3.0f, 0.1f}, p2{0.6f, 7.0f, 0.3f}, p3{0.7f, 9.0f, 0.35f};
    addLimb(stalk, sides, p0, Vec3{0, 0.6f, 0}, 1.3f, 0.75f, 0.5f, 0.7f);
    addLimb(stalk, sides, Vec3{0, 0.6f, 0}, p1, 0.75f, 0.6f, 0.7f, 0.8f);
    addLimb(stalk, sides, p1, p2, 0.6f, 0.5f, 0.8f, 0.6f);
    addLimb(stalk, sides, p2, p3, 0.5f, 0.45f, 0.6f, 0.4f);
    addCap(cap, gills, sidesFor(lod, 16, 10, 7), p3 + Vec3{0, -0.6f, 0}, 5.2f, 2.6f, 700u);
    if (lod == 0) addCap(cap, gills, 8, Vec3{0.9f, 3.4f, 0.4f}, 1.3f, 0.6f, 701u);
    stalk.emit(m, true);
    Vec3 top = p3;
    cap.emit(m, true, &top, 0.3f);
    gills.emit(m, false);
}

void buildShelfTower(PropMesh& m, int lod) {
    // A tall rotting column ringed with bracket fungi spiralling up it.
    Part stalk({0.48f, 0.40f, 0.33f}, kTexBark), top({0.80f, 0.62f, 0.40f}, kTexFoliage),
        under({0.62f, 0.55f, 0.44f}, kTexFungus);
    int sides = sidesFor(lod, 8, 6, 4);
    addPath(stalk, sides, {{0, -1, 0}, {0.3f, 5, 0.1f}, {0.1f, 11, 0.2f}}, 1.1f, 0.7f);
    int n = vn(lod == 0 ? 10 : lod == 1 ? 5 : 3);
    for (int k = 0; k < n; ++k) {
        float t = (k + 0.5f) / n;
        float yaw = k * 2.2f;
        float y = 1.5f + 9.5f * t;
        float r = lerpf(3.0f, 1.6f, t) * (0.8f + 0.4f * rnd(k, 0, 4800u));
        Vec3 at = Vec3{0.2f, y, 0.15f} + dirFromYaw(yaw) * 0.7f;
        addShelf(top, under, lod == 0 ? 7 : 4, at, yaw, r, 0.4f);
    }
    if (lod > 0) addCap(top, under, 6, {0.1f, 10.8f, 0.2f}, 1.6f, 0.8f, 4801u);
    else addCap(top, under, 10, {0.1f, 10.8f, 0.2f}, 1.6f, 0.8f, 4801u);
    stalk.emit(m, true);
    Vec3 c{0.2f, 6, 0.15f};
    top.emit(m, true, &c, 0.3f);
    under.emit(m, false);
}

void buildPuffball(PropMesh& m, int lod) {
    // A cluster of huge pale spheres sitting on the moss.
    Part skin({0.78f, 0.75f, 0.68f}, kTexFungus);
    const Blob balls[5] = {{{0, 2.2f, 0}, {2.8f, 2.6f, 2.8f}},   {{3.4f, 1.3f, 1.0f}, {1.8f, 1.6f, 1.8f}},
                           {{-2.6f, 1.0f, 2.2f}, {1.4f, 1.2f, 1.4f}}, {{-1.8f, 0.7f, -2.6f}, {1.0f, 0.9f, 1.0f}},
                           {{1.6f, 0.5f, -2.8f}, {0.8f, 0.7f, 0.8f}}};
    int n = lod == 0 ? 5 : lod == 1 ? 3 : 2;
    for (int k = 0; k < n; ++k)
        addBlob(skin, lod == 0 ? 1 : 0, balls[k].c, balls[k].r, 0.12f, 4900u + k, 0.4f, 1.0f);
    skin.emit(m, true);
}

void buildMorel(PropMesh& m, int lod) {
    // A tall honeycombed cone on a thick pale stalk.
    Part stalk({0.80f, 0.76f, 0.66f}, kTexFungus), cap({0.52f, 0.40f, 0.30f}, kTexFoliage);
    int sides = sidesFor(lod, 9, 6, 4);
    addLimb(stalk, sides, {0, -1, 0}, {0, 3.0f, 0}, 1.0f, 0.75f, 0.5f, 0.8f);
    addBlob(cap, lod == 0 ? 2 : lod == 1 ? 1 : 0, {0, 7.4f, 0}, {2.0f, 4.8f, 2.0f}, lod == 0 ? 0.75f : 0.4f, 5000u, 0.4f,
            1.0f);
    stalk.emit(m, true);
    cap.emit(m, false);  // faceted: the pits read as honeycomb
}

void buildInkcap(PropMesh& m, int lod) {
    // Clusters of tall, narrow bell-shaped caps, darkening to ink at the rim.
    Part stalk({0.86f, 0.84f, 0.80f}, kTexFungus), cap({0.82f, 0.80f, 0.76f}, kTexFoliage),
        ink({0.24f, 0.21f, 0.25f}, kTexFungus);
    struct Shroom { Vec3 base; float h, r; };
    const Shroom s[3] = {{{0, -0.5f, 0}, 9.0f, 1.6f}, {{2.0f, -0.5f, 1.0f}, 6.5f, 1.2f}, {{-1.4f, -0.5f, 1.8f}, 4.8f, 1.0f}};
    int n = lod == 2 ? 1 : 3;
    for (int k = 0; k < n; ++k) {
        Vec3 top = s[k].base + Vec3{0.3f * k, s[k].h, 0};
        addLimb(stalk, sidesFor(lod, 7, 5, 3), s[k].base, top, s[k].r * 0.32f, s[k].r * 0.22f);
        addCap(cap, ink, sidesFor(lod, 10, 7, 5), top - Vec3{0, s[k].r * 1.9f, 0}, s[k].r, s[k].r * 2.5f, 5100u + k, 0.0f,
               lod == 0 ? 4 : 2);
        if (lod == 0)  // the inky, curling rim
            addLimb(ink, 10, top - Vec3{0, s[k].r * 2.05f, 0}, top - Vec3{0, s[k].r * 1.75f, 0}, s[k].r * 1.04f,
                    s[k].r * 1.02f, 0.6f, 0.8f);
    }
    stalk.emit(m, true);
    Vec3 c{0, 7, 0};
    cap.emit(m, true, &c, 0.2f);
    ink.emit(m, true);
}

void buildGlowcap(PropMesh& m, int lod) {
    // A bunch of thin curving stalks of different heights, each topped with a glowing cap.
    Part stalk({0.70f, 0.74f, 0.66f}, kTexFungus), cap({0.45f, 0.85f, 0.75f}, kTexFungus | kGlow),
        gills({0.40f, 0.70f, 0.62f}, kTexFungus | kGlow);
    int n = vn(lod == 0 ? 9 : lod == 1 ? 5 : 3);
    for (int k = 0; k < n; ++k) {
        float a = k * 2.39996f, r = 0.4f + 1.8f * rnd(k, 0, 5200u);
        float h = 2.5f + 5.0f * rnd(k, 1, 5200u) * (1.0f - r * 0.2f);
        Vec3 base{std::cos(a) * r, -0.4f, std::sin(a) * r};
        Vec3 mid = base + Vec3{std::cos(a) * 0.4f, h * 0.55f, std::sin(a) * 0.4f};
        Vec3 top = base + Vec3{std::cos(a) * 0.9f, h, std::sin(a) * 0.9f};
        if (lod == 2) addLimb(stalk, 3, base, top, 0.16f, 0.1f);
        else addPath(stalk, lod == 0 ? 5 : 3, {base, mid, top}, 0.18f, 0.1f);
        float cr = 0.6f + 0.5f * rnd(k, 2, 5200u);
        addCap(cap, gills, sidesFor(lod, 8, 6, 5), top - Vec3{0, cr * 0.3f, 0}, cr, cr * 0.7f, 5210u + k);
    }
    stalk.emit(m, true);
    cap.emit(m, true);
    gills.emit(m, false);
}

// ---------------------------------------------------------------------------------------
// Pickable plants and mushrooms (alchemy ingredients)
// ---------------------------------------------------------------------------------------
// Every plant is built from its entry in the plant table (alchemy.cpp): a form (rosette, tuft,
// shrub...) and the part you pick (cups, bells, berries, caps...). Models 0-2 are three looks
// of the plant; 3-5 are the same looks once picked. Blooms are marked so the far-away mesh,
// which all six models share, can hide them on picked plants (see props.vert).
constexpr uint32_t kBloomFlag = 0x20;
bool gPicked = false;

// A tiny octahedron: berries, buds, beads in a flower spike. scale stretches it per axis.
void addGem(Part& part, Vec3 c, Vec3 r) {
    Vec3 px = c + Vec3{r.x, 0, 0}, nx = c - Vec3{r.x, 0, 0}, py = c + Vec3{0, r.y, 0}, ny = c - Vec3{0, r.y, 0},
         pz = c + Vec3{0, 0, r.z}, nz = c - Vec3{0, 0, r.z};
    part.tri(py, pz, px, 1.0f); part.tri(py, px, nz, 1.0f); part.tri(py, nz, nx, 1.0f); part.tri(py, nx, pz, 1.0f);
    part.tri(ny, px, pz, 0.6f); part.tri(ny, nz, px, 0.6f); part.tri(ny, nx, nz, 0.6f); part.tri(ny, pz, nx, 0.6f);
}

// A grass blade or reed leaf: a tapering strip that bends over as it rises (two-sided part).
void addBlade(Part& part, Vec3 base, float yaw, float len, float width, float bend, int segs) {
    Vec3 out = dirFromYaw(yaw), side{-out.z, 0, out.x};
    Vec3 prevL = base - side * (width * 0.5f), prevR = base + side * (width * 0.5f);
    for (int i = 1; i <= segs; ++i) {
        float t = i / (float)segs;
        Vec3 c = base + out * (bend * len * t * t) + Vec3{0, len * t * (1.0f - 0.35f * bend * t), 0};
        float w = width * 0.5f * (1.0f - t * 0.92f);
        Vec3 l = c - side * w, r = c + side * w;
        float ao0 = 0.45f + 0.55f * (i - 1) / segs, ao1 = 0.45f + 0.55f * t;
        part.quad(prevL, prevR, r, l, ao0, ao1);
        prevL = l;
        prevR = r;
    }
}

// A flat leaf (oval, folded a little along its midrib) from base pointing out along yaw,
// tilted up by `rise` radians (two-sided part).
void addLeaf(Part& part, Vec3 base, float yaw, float rise, float len, float width, int segs = 3) {
    Vec3 out = dirFromYaw(yaw, rise), side = normalize(cross(out, Vec3{0, 1, 0}));
    Vec3 up = normalize(cross(side, out));
    Vec3 prevC = base, prevL = base, prevR = base;
    for (int i = 1; i <= segs; ++i) {
        float t = i / (float)segs;
        Vec3 c = base + out * (len * t) - Vec3{0, len * 0.25f * t * t, 0};  // tip droops
        float w = width * 0.5f * std::sin(kPi * std::min(t, 0.999f));
        Vec3 l = c - side * w - up * (w * 0.25f), r = c + side * w - up * (w * 0.25f);
        float ao0 = 0.55f + 0.45f * (i - 1) / segs, ao1 = 0.55f + 0.45f * t;
        part.quad(prevC, prevL, l, c, ao0, ao1);
        part.quad(prevC, c, r, prevR, ao0, ao1);
        prevC = c; prevL = l; prevR = r;
    }
}

// One flower or fruit head of the given kind at `p`, `s` across, facing up (or hanging for bells).
void addBloom(Part& petals, Part& centre, BloomKind kind, Vec3 p, float s, uint32_t seed, int lod) {
    switch (kind) {
        case kBloomCup: case kBloomStar: {
            int n = lod == 0 ? 5 : 3;
            float lift = kind == kBloomCup ? 0.75f : 0.15f;
            for (int i = 0; i < n; ++i) {
                float a = (i + 0.3f * rnd(i, 1, seed)) * 2 * kPi / n;
                Vec3 o = dirFromYaw(a), side{-o.z, 0, o.x};
                Vec3 tip = p + o * (s * 0.5f) + Vec3{0, s * 0.5f * lift, 0};
                Vec3 mid = p + o * (s * 0.3f) + Vec3{0, s * 0.2f * lift, 0};
                petals.tri(p, mid + side * (s * 0.17f), tip, 0.7f, 0.95f, 1.0f);
                petals.tri(p, tip, mid - side * (s * 0.17f), 0.7f, 1.0f, 0.95f);
            }
            if (lod == 0) addGem(centre, p + Vec3{0, s * 0.06f, 0}, {s * 0.1f, s * 0.08f, s * 0.1f});
            break;
        }
        case kBloomBell: {
            // Hanging bell: a short flared tube pointing down.
            int sides = lod == 0 ? 5 : 3;
            Vec3 top = p, bot = p - Vec3{0, s * 0.7f, 0};
            addLimb(petals, sides, top, bot, s * 0.14f, s * 0.36f, 0.6f, 1.0f);
            break;
        }
        case kBloomSpike: {
            int n = lod == 0 ? 7 : 3;
            for (int i = 0; i < n; ++i) {
                float t = i / (float)n;
                float a = i * 2.39996f;
                float r = s * 0.16f * (1.0f - t * 0.6f);
                addGem(petals, p + Vec3{std::cos(a) * r, s * 1.4f * t, std::sin(a) * r},
                       Vec3{s, s * 1.2f, s} * (0.15f * (1.0f - t * 0.5f)));
            }
            break;
        }
        case kBloomBerries: {
            int n = lod == 0 ? 5 : 2;
            for (int i = 0; i < n; ++i) {
                float a = i * 2.39996f + seed, r = s * 0.22f * std::sqrt((i + 0.5f) / n);
                addGem(petals, p + Vec3{std::cos(a) * r, -s * 0.12f * (i % 3), std::sin(a) * r}, {s * 0.19f, s * 0.19f, s * 0.19f});
            }
            break;
        }
        case kBloomPods: {
            addGem(petals, p, {s * 0.2f, s * 0.42f, s * 0.2f});
            break;
        }
        case kBloomPuff: {
            addBlob(petals, lod == 0 ? 1 : 0, p + Vec3{0, s * 0.2f, 0}, {s * 0.32f, s * 0.32f, s * 0.32f}, 0.15f, seed, 0.7f, 1.0f);
            break;
        }
        case kBloomUmbel: {
            // A flat dome of tiny flowers.
            int n = lod == 0 ? 7 : 4;
            Vec3 c = p + Vec3{0, s * 0.08f, 0};
            for (int i = 0; i < n; ++i) {
                float a0 = i * 2 * kPi / n, a1 = (i + 1) * 2 * kPi / n;
                petals.tri(c + Vec3{0, s * 0.12f, 0}, c + dirFromYaw(a1) * (s * 0.5f), c + dirFromYaw(a0) * (s * 0.5f), 1.0f, 0.8f, 0.8f);
            }
            break;
        }
        case kBloomDisc: {
            // A big round head: dark seed disc and a ring of petals, facing sideways and up.
            int n = lod == 0 ? 12 : 6;
            Vec3 f = normalize(Vec3{0.8f, 0.6f, 0}), side{0, 0, 1}, up = normalize(cross(side, f));
            for (int i = 0; i < n; ++i) {
                float a = i * 2 * kPi / n, b = (i + 0.5f) * 2 * kPi / n, c = (i + 1) * 2 * kPi / n;
                Vec3 ra = side * std::cos(a) + up * std::sin(a), rb = side * std::cos(b) + up * std::sin(b),
                     rc = side * std::cos(c) + up * std::sin(c);
                centre.tri(p + f * (s * 0.06f), p + ra * (s * 0.25f), p + rc * (s * 0.25f), 0.8f);
                petals.tri(p + ra * (s * 0.22f), p + rb * (s * 0.5f) - f * (s * 0.05f), p + rc * (s * 0.22f), 0.9f, 1.0f, 0.9f);
            }
            break;
        }
        case kBloomCaps: case kBloomNone: break;
    }
}

void buildPlant(PropMesh& m, int lod, uint32_t plant) {
    const PlantDef& d = plantDef(plant);
    const PlantLook& L = d.look;
    const float H = L.height;
    const uint32_t seed = 9000u + plant * 37u;
    const RGB leafC{L.leaf[0], L.leaf[1], L.leaf[2]}, bloomC{L.bloom3[0], L.bloom3[1], L.bloom3[2]};
    const RGB stemC{L.leaf[0] * 0.85f, L.leaf[1] * 0.9f, L.leaf[2] * 0.8f};
    const uint32_t bloomLayer = kTexFungus | kBloomFlag | (L.glow ? kGlow : 0u);
    Part leaves(leafC, kTexFoliage, true), stems(stemC, kTexFoliage), petals(bloomC, bloomLayer, true),
        centre({0.80f, 0.62f, 0.16f}, kTexFungus | kBloomFlag), body(leafC, kTexFungus);
    if (L.bloom == kBloomDisc) centre = Part({0.22f, 0.14f, 0.08f}, kTexFungus | kBloomFlag);
    const bool picked = gPicked;
    const bool hasBloom = L.bloom != kBloomNone && L.bloom != kBloomCaps;
    const bool showBloom = hasBloom && !picked;
    // Picking a leafy plant (no flowers) cuts it back.
    const float cut = (picked && !hasBloom) ? 0.5f : 1.0f;
    auto few = [&](int n0, int n1) { return lod == 0 ? vn(n0) : n1; };

    switch (L.form) {
        case kFormRosette: {
            bool big = H > 0.9f;  // elephant ears: big leaves held up on stalks
            int n = few(big ? 6 : 8, 4);
            for (int i = 0; i < n; ++i) {
                float a = (i + 0.4f * rnd(i, 0, seed)) * 2 * kPi / n;
                if (big) {
                    float h = H * (0.5f + 0.4f * rnd(i, 1, seed)) * cut;
                    Vec3 tip = dirFromYaw(a) * (H * 0.25f) + Vec3{0, h, 0};
                    addLimb(stems, 3, {0, 0, 0}, tip, 0.015f, 0.01f);
                    addLeaf(leaves, tip, a, -0.5f, H * 0.55f * cut, H * 0.4f * cut, lod == 0 ? 3 : 2);
                } else {
                    addLeaf(leaves, Vec3{0, 0.01f, 0}, a, 0.35f + 0.3f * rnd(i, 1, seed), H * 0.55f * cut,
                            H * 0.22f * cut, lod == 0 ? 3 : 2);
                }
            }
            if (!hasBloom) break;
            int stalks = few(3, 2);
            for (int k = 0; k < stalks; ++k) {
                float a = k * 2.39996f + 0.7f, r = H * 0.12f * (k > 0);
                Vec3 base = dirFromYaw(a) * r;
                float h = H * (0.8f + 0.25f * rnd(k, 3, seed));
                if (picked) { addLimb(stems, 3, base, base + Vec3{0, h * 0.25f, 0}, 0.012f, 0.01f); continue; }
                if (L.bloom == kBloomBell) {
                    // Arching stalk with bells hanging along its outer half.
                    Vec3 mid = base + Vec3{0, h, 0}, tip = base + dirFromYaw(a) * (H * 0.35f) + Vec3{0, h * 0.8f, 0};
                    addLimb(stems, 3, base, mid, 0.012f, 0.009f);
                    addLimb(stems, 3, mid, tip, 0.009f, 0.006f);
                    int bells = lod == 0 ? 3 : 1;
                    for (int b = 0; b < bells; ++b) {
                        float t = (b + 1.0f) / (bells + 0.5f);
                        addBloom(petals, centre, kBloomBell, mid + (tip - mid) * t, H * 0.25f, seed + k, lod);
                    }
                } else {
                    Vec3 top = base + Vec3{0, h, 0};
                    addLimb(stems, 3, base, top, 0.012f, 0.009f);
                    addBloom(petals, centre, L.bloom, top, H * (L.bloom == kBloomSpike ? 0.25f : 0.4f), seed + k, lod);
                }
            }
            break;
        }
        case kFormTuft: {
            int n = few(14, 6);
            for (int i = 0; i < n; ++i) {
                float a = rnd(i, 0, seed) * 2 * kPi, r = 0.08f * H * rnd(i, 1, seed);
                addBlade(leaves, dirFromYaw(a) * r, a, H * (0.55f + 0.4f * rnd(i, 2, seed)) * cut, 0.02f + H * 0.03f,
                         0.3f + 0.5f * rnd(i, 3, seed), lod == 0 ? 3 : 2);
            }
            if (!hasBloom) break;
            int stalks = few(5, 3);
            for (int k = 0; k < stalks; ++k) {
                float a = k * 2.39996f, r = H * 0.12f * rnd(k, 5, seed);
                Vec3 base = dirFromYaw(a) * r;
                Vec3 top = base + dirFromYaw(a) * (H * 0.15f) + Vec3{0, H * (0.85f + 0.3f * rnd(k, 6, seed)), 0};
                if (picked) { addLimb(stems, 3, base, base + (top - base) * 0.3f, 0.008f, 0.006f); continue; }
                addLimb(stems, 3, base, top, 0.008f, 0.006f);
                float s = L.bloom == kBloomSpike ? H * 0.2f : H * 0.25f;
                addBloom(petals, centre, L.bloom, top, s, seed + k, lod);
            }
            break;
        }
        case kFormShrub: {
            float sc = picked && !hasBloom ? 0.65f : 1.0f;
            // A loose clump of small leafy balls rather than one big lump.
            std::vector<Blob> blobs = {{{0, H * 0.5f * sc, 0}, {H * 0.36f * sc, H * 0.36f * sc, H * 0.36f * sc}},
                                       {{H * 0.3f * sc, H * 0.32f * sc, H * 0.12f * sc}, {H * 0.28f * sc, H * 0.3f * sc, H * 0.28f * sc}},
                                       {{-H * 0.26f * sc, H * 0.3f * sc, -H * 0.16f * sc}, {H * 0.27f * sc, H * 0.28f * sc, H * 0.27f * sc}},
                                       {{-H * 0.05f * sc, H * 0.28f * sc, H * 0.3f * sc}, {H * 0.25f * sc, H * 0.26f * sc, H * 0.25f * sc}}};
            if (lod > 0) blobs.resize(1);
            Part bush(leafC, kTexFoliage);
            for (size_t i = 0; i < blobs.size(); ++i)
                addBlob(bush, lod == 0 ? 1 : 0, blobs[i].c, blobs[i].r, 0.35f, seed + (uint32_t)i, 0.35f, 1.0f);
            Vec3 c{0, H * 0.3f, 0};
            bush.emit(m, true, &c, 0.5f);
            if (!showBloom) break;
            int n = few(11, 5);
            for (int k = 0; k < n; ++k) {
                // On the outside of the bush, mostly its upper half.
                float a = k * 2.39996f + rnd(k, 0, seed), up = 0.15f + 0.9f * rnd(k, 1, seed);
                Vec3 dir = normalize(Vec3{std::cos(a), up, std::sin(a)});
                Vec3 p = Vec3{0, H * 0.42f, 0} + Vec3{dir.x * H * 0.5f, dir.y * H * 0.42f, dir.z * H * 0.5f};
                addBloom(petals, centre, L.bloom, p, H * (L.bloom == kBloomPods ? 0.2f : 0.22f), seed + k, lod);
            }
            break;
        }
        case kFormFern: {
            int n = few(picked ? 4 : 8, picked ? 3 : 5);
            for (int i = 0; i < n; ++i) {
                float a = (i + 0.4f * rnd(i, 0, seed)) * 2 * kPi / n;
                addFrond(leaves, {0, 0.02f, 0}, a, 1.6f + 0.6f * rnd(i, 1, seed), H * (0.7f + 0.3f * rnd(i, 2, seed)) * cut,
                         H * 0.13f, 1.3f, lod == 0 ? 5 : 3);
            }
            if (lod == 0 && !picked)  // curled fiddleheads in the middle
                for (int k = 0; k < 3; ++k)
                    addGem(stems, Vec3{std::cos(k * 2.1f) * 0.04f, H * 0.18f, std::sin(k * 2.1f) * 0.04f},
                           {H * 0.04f, H * 0.04f, H * 0.04f});
            break;
        }
        case kFormMushrooms: {
            bool ring = std::string(d.name) == "Fairy Ring";
            if (std::string(d.name) == "Toadstool") stems = Part({0.92f, 0.90f, 0.86f}, kTexFungus | kBloomFlag);
            int n = ring ? few(9, 5) : few(5, 2);
            Part caps(bloomC, kTexFungus | kBloomFlag | (L.glow ? kGlow : 0u)),
                gills({L.leaf[0] * 0.8f, L.leaf[1] * 0.78f, L.leaf[2] * 0.75f}, kTexFungus | kBloomFlag);
            for (int k = 0; k < n; ++k) {
                float a = ring ? k * 2 * kPi / n : k * 2.39996f;
                float r = ring ? 0.55f : H * 0.6f * std::sqrt(k / (float)n);
                float sz = (ring ? 0.85f + 0.3f * rnd(k, 0, seed) : 1.0f - 0.45f * k / n) * H;
                Vec3 base = dirFromYaw(a) * r;
                float h = sz * (0.7f + 0.3f * rnd(k, 1, seed)), cr = sz * 0.5f;
                if (picked) {
                    addLimb(body, lod == 0 ? 5 : 3, base, base + Vec3{0, h * 0.25f, 0}, sz * 0.11f, sz * 0.1f);
                    continue;
                }
                Vec3 top = base + Vec3{dirFromYaw(a).x * sz * 0.1f, h, dirFromYaw(a).z * sz * 0.1f};
                addLimb(body, lod == 0 ? 5 : 3, base, top, sz * 0.12f, sz * 0.09f);
                // Chanterelles and dustcaps are funnels; frostcaps and sleepcaps bells; the rest domes.
                float capH = cr * 0.55f;
                if (L.bloom3[0] > 0.85f && L.bloom3[1] > 0.55f && L.bloom3[2] < 0.3f) capH = -cr * 0.2f;
                addCap(caps, gills, sidesFor(lod, 8, 5, 4), top - Vec3{0, std::max(capH, 0.0f) * 0.2f, 0}, cr,
                       capH < 0 ? cr * 0.15f : capH, seed + k, 0.15f, lod == 0 ? 2 : 1);
                if (lod == 0 && std::string(d.name) == "Toadstool")  // white spots
                    for (int sp = 0; sp < 5; ++sp) {
                        float sa = sp * 2.39996f, sr = cr * 0.55f * std::sqrt((sp + 0.5f) / 5);
                        addGem(stems, top + Vec3{std::cos(sa) * sr, capH * 0.85f * (1.0f - sr / cr * 0.6f), std::sin(sa) * sr},
                               {cr * 0.09f, cr * 0.04f, cr * 0.09f});
                    }
            }
            body.emit(m, true);
            caps.emit(m, true);
            gills.emit(m, false);
            break;
        }
        case kFormMat: {
            float r = 0.12f + H * 1.1f;
            Part cushion(leafC, kTexFoliage);
            addBlob(cushion, lod == 0 ? 1 : 0, {0, H * 0.2f, 0}, {r, H * 0.6f, r * 0.85f}, 0.4f, seed, 0.4f, 0.9f);
            cushion.emit(m, true);
            if (lod == 0)
                for (int i = 0; i < 6; ++i) {
                    float a = i * kPi / 3 + rnd(i, 0, seed);
                    addLeaf(leaves, dirFromYaw(a) * (r * 0.7f) + Vec3{0, H * 0.3f, 0}, a, 0.2f, r * 0.5f, r * 0.25f, 2);
                }
            if (!showBloom) break;
            int n = few(9, 4);
            for (int k = 0; k < n; ++k) {
                float a = k * 2.39996f + rnd(k, 0, seed), rr = r * 0.8f * std::sqrt((k + 0.5f) / n);
                float y = H * 0.2f + H * 0.75f * std::sqrt(std::max(0.0f, 1.0f - (rr / r) * (rr / r)));
                addBloom(petals, centre, L.bloom, Vec3{std::cos(a) * rr, y, std::sin(a) * rr}, 0.06f + H * 0.25f, seed + k, lod);
            }
            break;
        }
        case kFormStalk: {
            int n = few(4, 2);
            for (int k = 0; k < n; ++k) {
                float a = k * 2.39996f + rnd(k, 0, seed), r = H * 0.07f * (k > 0);
                Vec3 base = dirFromYaw(a) * r;
                float h = H * (0.75f + 0.25f * rnd(k, 1, seed)) * (picked ? 0.6f : 1.0f) * cut;
                Vec3 top = base + dirFromYaw(a) * (H * 0.06f) + Vec3{0, h, 0};
                addLimb(stems, 3, base, top, 0.008f + H * 0.008f, 0.005f + H * 0.004f);
                int pairs = lod == 0 ? (H > 0.8f ? 3 : 2) : 1;
                for (int p = 0; p < pairs; ++p) {
                    float t = 0.2f + 0.55f * p / std::max(1, pairs);
                    Vec3 at = base + (top - base) * t;
                    float la = a + p * 1.6f, len = H * (0.28f - 0.08f * t);
                    addLeaf(leaves, at, la, 0.2f, len, len * 0.45f, 2);
                    addLeaf(leaves, at, la + kPi, 0.2f, len, len * 0.45f, 2);
                }
                if (!showBloom) continue;
                switch (L.bloom) {
                    case kBloomBell: case kBloomPods: {
                        // Foxglove-style: bells (or pods) hanging along the top of the stem.
                        int b = lod == 0 ? 5 : 2;
                        for (int i = 0; i < b; ++i) {
                            float t = 0.6f + 0.38f * i / b;
                            Vec3 at = base + (top - base) * t + dirFromYaw(a + i * 2.1f) * (H * 0.04f);
                            addBloom(petals, centre, L.bloom, at, H * 0.12f, seed + k * 7 + i, lod);
                        }
                        break;
                    }
                    case kBloomSpike:
                        addBloom(petals, centre, kBloomSpike, top - Vec3{0, H * 0.25f, 0}, H * 0.2f, seed + k, lod);
                        break;
                    case kBloomDisc:
                        addBloom(petals, centre, kBloomDisc, top, H * 0.3f, seed + k, lod);
                        break;
                    default:
                        addBloom(petals, centre, L.bloom, top, H * (L.bloom == kBloomUmbel ? 0.3f : 0.22f), seed + k, lod);
                        break;
                }
            }
            break;
        }
        case kFormReeds: {
            int n = few(9, 4);
            for (int i = 0; i < n; ++i) {
                float a = rnd(i, 0, seed) * 2 * kPi, r = H * 0.1f * rnd(i, 1, seed);
                Vec3 base = dirFromYaw(a) * r;
                float h = H * (0.6f + 0.4f * rnd(i, 2, seed)) * (picked ? 0.55f : 1.0f);
                if (L.bloom == kBloomBell) {
                    // Ghostpipe: pale waxy stems nodding over at the top.
                    Vec3 top = base + Vec3{0, h, 0}, nod = top + dirFromYaw(a) * (h * 0.15f) - Vec3{0, h * 0.08f, 0};
                    addLimb(body, 4, base, top, 0.012f, 0.01f);
                    if (!picked) addBloom(petals, centre, kBloomBell, nod, h * 0.3f, seed + i, lod);
                    continue;
                }
                addBlade(leaves, base, a, h, 0.025f + H * 0.012f, 0.12f, lod == 0 ? 3 : 2);
            }
            if (!showBloom || L.bloom == kBloomBell) break;
            int heads = few(4, 2);
            for (int k = 0; k < heads; ++k) {
                float a = k * 2.39996f + 1.0f;
                Vec3 base = dirFromYaw(a) * (H * 0.06f);
                Vec3 top = base + Vec3{0, H * (0.9f + 0.15f * rnd(k, 4, seed)), 0};
                addLimb(stems, 3, base, top, 0.008f, 0.006f);
                if (L.bloom == kBloomPods)  // cattail: a long brown sausage below the tip
                    addLimb(petals, lod == 0 ? 6 : 4, top - Vec3{0, H * 0.22f, 0}, top - Vec3{0, H * 0.05f, 0}, H * 0.025f,
                            H * 0.025f, 0.7f, 1.0f);
                else
                    addBloom(petals, centre, L.bloom, top, H * 0.15f, seed + k, lod);
            }
            break;
        }
        case kFormVine: {
            int runners = few(4, 2);
            for (int k = 0; k < runners; ++k) {
                float a = k * 2 * kPi / runners + rnd(k, 0, seed);
                std::vector<Vec3> pts;
                for (int i = 0; i <= 3; ++i) {
                    float t = i / 3.0f;
                    pts.push_back(dirFromYaw(a + t * 0.8f) * (0.9f * t) + Vec3{0, 0.03f, 0});
                }
                addPath(stems, 3, pts, 0.015f, 0.008f);
                int lv = lod == 0 ? 4 : 1;
                for (int i = 0; i < lv; ++i) {
                    float t = (i + 0.5f) / lv;
                    Vec3 at = dirFromYaw(a + t * 0.8f) * (0.9f * t) + Vec3{0, 0.03f, 0};
                    addLeaf(leaves, at, a + t * 0.8f + (i % 2 ? 1.4f : -1.4f), 0.3f, 0.13f, 0.1f, 2);
                }
                if (!showBloom) continue;
                Vec3 pod = dirFromYaw(a + 0.4f) * 0.5f + Vec3{0, H * 0.4f, 0};
                if (std::string(d.name) == "Ghost Gourd")
                    addBlob(petals, lod == 0 ? 1 : 0, pod - Vec3{0, H * 0.15f, 0}, {H * 0.3f, H * 0.26f, H * 0.34f}, 0.1f, seed + k, 0.5f, 1.0f);
                else
                    addBloom(petals, centre, kBloomBerries, pod, H * 0.8f, seed + k, lod);
            }
            break;
        }
        case kFormSucculent: {
            int n = few(picked && !hasBloom ? 6 : 11, 6);
            for (int i = 0; i < n; ++i) {
                float a = (i + 0.3f * rnd(i, 0, seed)) * 2.39996f;
                float up = 0.35f + 0.9f * (i / (float)n);
                Vec3 dir = normalize(Vec3{std::cos(a), up, std::sin(a)});
                addSpike(body, Vec3{0, 0.01f, 0} + dir * 0.02f, dir, H * (0.45f + 0.35f * rnd(i, 1, seed)) * cut,
                         0.02f + H * 0.06f, 0.5f);
            }
            if (!hasBloom) break;
            Vec3 top{0, H * 1.15f, 0};
            if (L.bloom == kBloomStar) top = Vec3{0, H * 0.45f, 0};  // bitterroot: flowers nestled in the leaves
            if (picked) break;
            if (top.y > H * 0.5f) addLimb(stems, 3, {0, 0, 0}, top, 0.014f, 0.01f);
            int b = L.bloom == kBloomStar ? few(3, 2) : 1;
            for (int k = 0; k < b; ++k)
                addBloom(petals, centre, L.bloom, top + dirFromYaw(k * 2.1f) * (0.05f * (b > 1)), H * 0.45f, seed + k, lod);
            break;
        }
        case kFormCactus: {
            addBlob(body, lod == 0 ? 1 : 0, {0, H * 0.32f, 0}, {H * 0.36f, H * 0.4f, H * 0.36f}, 0.1f, seed, 0.5f, 1.0f);
            if (lod == 0) {
                addBlob(body, 1, {H * 0.38f, H * 0.16f, H * 0.1f}, {H * 0.2f, H * 0.2f, H * 0.2f}, 0.1f, seed + 1, 0.5f, 1.0f);
                // Spines: thin pale spikes in rows.
                Part spines({0.86f, 0.80f, 0.62f}, kTexFungus);
                for (int i = 0; i < 16; ++i) {
                    float a = i * 2.39996f, up = -0.2f + 1.1f * ((i * 7) % 16) / 16.0f;
                    Vec3 dir = normalize(Vec3{std::cos(a), up, std::sin(a)});
                    Vec3 at = Vec3{0, H * 0.32f, 0} + Vec3{dir.x * H * 0.36f, dir.y * H * 0.4f, dir.z * H * 0.36f};
                    addSpike(spines, at, dir, H * 0.12f, 0.006f);
                }
                spines.emit(m, false);
            }
            if (!showBloom) break;
            int n = L.bloom == kBloomPods ? few(5, 3) : few(3, 2);
            for (int k = 0; k < n; ++k) {
                float a = k * 2 * kPi / n;
                Vec3 at = Vec3{0, H * 0.7f, 0} + dirFromYaw(a) * (H * 0.18f);
                addBloom(petals, centre, L.bloom, at, H * (L.bloom == kBloomPods ? 0.32f : 0.45f), seed + k, lod);
            }
            break;
        }
        case kFormLily: {
            int n = few(4, 3);
            for (int k = 0; k < n; ++k) {
                float a = k * 2.39996f, r = k == 0 ? 0.0f : 0.25f + 0.1f * rnd(k, 0, seed);
                Vec3 c = dirFromYaw(a) * r + Vec3{0, 0.07f, 0};
                float pr = 0.18f + 0.06f * rnd(k, 1, seed);
                int sides = lod == 0 ? 10 : 6;
                for (int i = 0; i < sides - 1; ++i) {  // a round pad with a notch cut out
                    float a0 = a + i * 2 * kPi / sides, a1 = a + (i + 1) * 2 * kPi / sides;
                    leaves.tri(c, c + dirFromYaw(a1) * pr, c + dirFromYaw(a0) * pr, 1.0f, 0.85f, 0.85f);
                }
            }
            if (showBloom) addBloom(petals, centre, kBloomCup, Vec3{0, 0.06f, 0}, 0.2f + H * 0.4f, seed, lod);
            break;
        }
        case kFormPuffballs: {
            int n = few(6, 3);
            for (int k = 0; k < n; ++k) {
                float a = k * 2.39996f, r = 0.32f * std::sqrt(k / (float)n);
                float s = H * (0.5f - 0.25f * k / n) * (0.8f + 0.4f * rnd(k, 0, seed));
                Vec3 c = dirFromYaw(a) * r + Vec3{0, s * (picked ? 0.25f : 0.8f), 0};
                Vec3 rad = picked ? Vec3{s * 0.9f, s * 0.3f, s * 0.9f} : Vec3{s, s * 0.9f, s};
                addBlob(body, lod == 0 ? 1 : 0, c, rad, 0.12f, seed + k, 0.45f, 1.0f);
            }
            break;
        }
        case kFormLichen: {
            Part stone({0.73f, 0.73f, 0.73f}, kTexRock);
            addBlob(stone, lod == 0 ? 1 : 0, {0, H * 0.2f, 0}, {H * 1.1f, H * 0.7f, H * 0.9f}, 0.5f, seed, 0.45f, 1.0f);
            stone.emit(m, false);
            int n = picked ? 1 : few(5, 2);
            for (int k = 0; k < n; ++k) {
                float a = k * 2.39996f, up = 0.4f + 0.5f * rnd(k, 0, seed);
                Vec3 dir = normalize(Vec3{std::cos(a), up, std::sin(a)});
                Vec3 at = Vec3{0, H * 0.2f, 0} + Vec3{dir.x * H * 1.0f, dir.y * H * 0.68f, dir.z * H * 0.8f};
                addBlob(body, 0, at, {H * 0.35f, H * 0.1f, H * 0.35f}, 0.5f, seed + k, 0.7f, 1.0f);
            }
            break;
        }
    }
    Vec3 mid{0, H * 0.4f, 0};
    if (!stems.empty()) stems.emit(m, true);
    if (!body.empty()) body.emit(m, true);
    if (!leaves.empty()) leaves.emit(m, false, &mid, 0.5f);
    if (!petals.empty()) petals.emit(m, false);
    if (!centre.empty()) centre.emit(m, false);
}

using Builder = void (*)(PropMesh&, int);

struct Entry { PropInfo info; Builder build; };

// name, height, trunk radius, draw distance, wind, small; builder.
const Entry kEntries[kPlantFirst] = {
    {{"bush", 2.5f, 0.0f, 500, 255, true}, buildBush},
    {{"rock", 2.0f, 0.0f, 800, 0, true}, buildRock},
    {{"wayside oak", 14.0f, 0.75f, 2000, 170, false}, buildOak},
    {{"wanderer pine", 18.0f, 0.4f, 2000, 120, false}, buildWandererPine},
    {{"dead snag", 10.5f, 0.45f, 1500, 40, false}, buildSnag},
    {{"fir", 18.0f, 0.38f, 2000, 140, false}, buildFir},
    {{"maple", 15.5f, 0.5f, 2000, 200, false}, buildMaple},
    {{"birch", 17.0f, 0.3f, 2000, 230, false}, buildBirch},
    {{"beech", 21.0f, 0.5f, 2000, 170, false}, buildBeech},
    {{"elm", 17.5f, 0.55f, 2000, 180, false}, buildElm},
    {{"elder giant", 31.0f, 2.0f, 2000, 60, false}, buildElder},
    {{"poplar", 20.5f, 0.38f, 2000, 230, false}, buildPoplar},
    {{"blossom tree", 7.5f, 0.24f, 1500, 180, false}, buildBlossom},
    {{"hawthorn", 6.0f, 0.3f, 1500, 160, false}, buildHawthorn},
    {{"chestnut", 15.5f, 0.75f, 2000, 160, false}, buildChestnut},
    {{"golden ash", 15.0f, 0.42f, 2000, 210, false}, buildGoldAsh},
    {{"frost spruce", 16.0f, 0.3f, 2000, 110, false}, buildFrostSpruce},
    {{"krummholz", 4.6f, 0.25f, 900, 60, true}, buildKrummholz},
    {{"larch", 17.0f, 0.32f, 2000, 150, false}, buildLarch},
    {{"whitewood", 13.5f, 0.3f, 2000, 190, false}, buildWhitewood},
    {{"icebloom", 14.0f, 0.36f, 2000, 20, false}, buildIcebloom},
    {{"juniper", 2.8f, 0.0f, 700, 80, true}, buildJuniper},
    {{"crag pine", 11.0f, 0.4f, 2000, 90, false}, buildCragPine},
    {{"bristlecone", 8.5f, 0.8f, 1500, 50, false}, buildBristlecone},
    {{"stone cedar", 16.5f, 0.65f, 2000, 110, false}, buildStoneCedar},
    {{"rowan", 9.5f, 0.24f, 1500, 190, false}, buildRowan},
    {{"emberleaf", 13.0f, 0.42f, 2000, 160, false}, buildEmberleaf},
    {{"column cactus", 6.0f, 0.42f, 900, 0, false}, buildColumnCactus},
    {{"spikecrown", 8.0f, 0.38f, 1500, 40, false}, buildSpikecrown},
    {{"date palm", 13.5f, 0.4f, 2000, 160, false}, buildDatePalm},
    {{"jugtree", 9.5f, 1.8f, 2000, 30, false}, buildJugtree},
    {{"thorn acacia", 8.2f, 0.26f, 2000, 120, false}, buildThornAcacia},
    {{"paddle cactus", 2.8f, 0.0f, 700, 0, true}, buildPaddleCactus},
    {{"bald cypress", 17.0f, 0.6f, 2000, 120, false}, buildCypress},
    {{"weeping willow", 11.5f, 0.7f, 2000, 230, false}, buildWillow},
    {{"mangrove", 10.5f, 0.35f, 2000, 140, false}, buildMangrove},
    {{"moss oak", 8.0f, 0.9f, 2000, 120, false}, buildMossOak},
    {{"tupelo", 16.5f, 0.6f, 2000, 160, false}, buildTupelo},
    {{"kapok", 25.5f, 0.75f, 2000, 120, false}, buildKapok},
    {{"coconut palm", 17.0f, 0.4f, 2000, 170, false}, buildCoconutPalm},
    {{"banyan", 14.0f, 1.25f, 2000, 100, false}, buildBanyan},
    {{"tree fern", 7.5f, 0.3f, 1500, 200, false}, buildFern},
    {{"bamboo", 17.0f, 0.9f, 2000, 220, false}, buildBamboo},
    {{"flame tree", 11.0f, 0.5f, 2000, 160, false}, buildFlameTree},
    {{"parasol", 12.0f, 0.6f, 2000, 10, false}, buildParasol},
    {{"shelf tower", 12.0f, 1.0f, 2000, 5, false}, buildShelfTower},
    {{"puffball", 5.0f, 2.4f, 1500, 0, false}, buildPuffball},
    {{"morel spire", 12.5f, 0.9f, 2000, 5, false}, buildMorel},
    {{"inkcap", 9.5f, 0.5f, 1500, 15, false}, buildInkcap},
    {{"glowcap", 8.0f, 0.0f, 1500, 30, false}, buildGlowcap},
};

}  // namespace

// Plants: small, swaying (mushrooms and lichen don't), drawn out to 140 m, never block walking.
const PropInfo& plantInfo(uint32_t plant) {
    static PropInfo infos[kPlantTypes];
    static bool built = false;
    if (!built) {
        static_assert(kPlantTypes == kPlantCount, "plant table and prop types disagree");
        for (uint32_t i = 0; i < kPlantTypes; ++i) {
            const PlantDef& d = plantDef(i);
            bool still = d.look.form == kFormMushrooms || d.look.form == kFormLichen || d.look.form == kFormPuffballs ||
                         d.look.form == kFormCactus || d.look.form == kFormLily;
            infos[i] = {d.name, d.look.height * 1.4f + 0.3f, 0.0f, 140.0f, (uint8_t)(still ? 0 : 255), true};
        }
        built = true;
    }
    return infos[plant < kPlantTypes ? plant : 0];
}

const PropInfo& propInfo(uint32_t t) {
    if (t >= kPlantFirst) return plantInfo(t - kPlantFirst);
    return kEntries[t].info;
}

void buildPropMeshes(PropMesh meshes[kPropModelCount][kPropLods]) {
    for (uint32_t t = kPlantFirst; t < kPropTypeCount; ++t)
        for (uint32_t v = 0; v < kPropVariants; ++v)
            for (int lod = 0; lod < kPropLods; ++lod) {
                PropMesh& m = meshes[propModel(t, v)][lod];
                m = {};
                // Far away (level 1 and the unused level 2) all six share the unpicked base look;
                // the shader hides its blooms on picked plants.
                bool far = lod >= 1;
                setVariant(far ? 0 : (int)(v % kPickedVariant), plantInfo(t - kPlantFirst).height, t);
                gPicked = !far && v >= kPickedVariant;
                buildPlant(m, far ? 1 : 0, t - kPlantFirst);
            }
    gPicked = false;
    for (uint32_t t = 0; t < kPlantFirst; ++t)
        for (uint32_t v = 0; v < kPropVariants; ++v)
            for (int lod = 0; lod < kPropLods; ++lod) {
                bool small = kEntries[t].info.small;
                PropMesh& m = meshes[propModel(t, v)][lod];
                m = {};
                if (lod >= sharedPropLod(small)) {
                    // Far away the three models share one mesh, stretched per instance in the
                    // shader, so a whole far cell draws each species in one call.
                    setVariant(0, kEntries[t].info.height, t);
                    g.farShared = true;
                } else {
                    setVariant((int)v, kEntries[t].info.height, t);
                }
                // Small props have only two levels; their far level is reused.
                kEntries[t].build(m, small ? std::min(lod, 1) : lod);
            }
    g = Variant{};
}

}  // namespace rpg
