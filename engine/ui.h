// Screen-space drawing for the HUD and menus: flat boxes and text, collected into one vertex
// list per frame that the renderer draws on top of the world (shaders/ui.*).
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace rpg {

struct UiVertex {
    float pos[2];       // normalized device coordinates
    float uv[2];        // texture coordinates in the font layer
    float layer;        // texture array layer
    uint8_t color[4];   // sRGB colour and opacity
};

struct UiColor { uint8_t r, g, b, a; };

// Coordinates are pixels from the top-left corner of a screen `width` x `height` big.
class UiBatch {
public:
    void begin(float width, float height);
    float width() const { return w_; }
    float height() const { return h_; }
    // A filled box.
    void rect(float x, float y, float w, float h, UiColor c);
    // A box outline `t` pixels thick.
    void frame(float x, float y, float w, float h, float t, UiColor c);
    // Text whose top-left is (x, y), `size` pixels tall (cap to descender). align: 0 left,
    // 1 centred on x, 2 right-aligned to x. Returns the width drawn.
    float text(float x, float y, float size, const std::string& s, UiColor c, int align = 0);
    float textWidth(const std::string& s, float size) const;
    // Shortens `s` with "..." to fit `maxWidth`.
    std::string fit(const std::string& s, float size, float maxWidth) const;
    const std::vector<UiVertex>& vertices() const { return v_; }

private:
    void quad(float x0, float y0, float x1, float y1, float u0, float v0, float u1, float v1, float layer, UiColor c);
    std::vector<UiVertex> v_;
    float w_ = 1, h_ = 1;
};

}  // namespace rpg
