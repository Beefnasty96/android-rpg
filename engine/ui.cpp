#include "ui.h"

#include "font_data.h"
#include "textures.h"

namespace rpg {

namespace {
constexpr int kSolidGlyph = 95;  // the font's solid white cell

// Texture coordinates of a glyph cell.
void glyphCell(int g, float& u0, float& v0, float& layer) {
    int idx = g % 64;
    layer = (float)(kTexFont0 + g / 64);
    u0 = (idx % kFontPerRow) * kFontCell / 256.0f;
    v0 = (idx / kFontPerRow) * kFontCell / 256.0f;
}
}  // namespace

void UiBatch::begin(float width, float height) {
    v_.clear();
    w_ = width;
    h_ = height;
}

void UiBatch::quad(float x0, float y0, float x1, float y1, float u0, float v0, float u1, float v1, float layer,
                   UiColor c) {
    auto vx = [&](float x, float y, float u, float v) {
        UiVertex o;
        o.pos[0] = x / w_ * 2.0f - 1.0f;
        o.pos[1] = y / h_ * 2.0f - 1.0f;  // Vulkan: y points down
        o.uv[0] = u;
        o.uv[1] = v;
        o.layer = layer;
        o.color[0] = c.r; o.color[1] = c.g; o.color[2] = c.b; o.color[3] = c.a;
        v_.push_back(o);
    };
    vx(x0, y0, u0, v0); vx(x1, y0, u1, v0); vx(x1, y1, u1, v1);
    vx(x0, y0, u0, v0); vx(x1, y1, u1, v1); vx(x0, y1, u0, v1);
}

void UiBatch::rect(float x, float y, float w, float h, UiColor c) {
    float u0, v0, layer;
    glyphCell(kSolidGlyph, u0, v0, layer);
    // Sample the middle of the solid cell so filtering never reaches its edges.
    float m = 16.0f / 256.0f;
    quad(x, y, x + w, y + h, u0 + m, v0 + m, u0 + m, v0 + m, layer, c);
}

void UiBatch::frame(float x, float y, float w, float h, float t, UiColor c) {
    rect(x, y, w, t, c);
    rect(x, y + h - t, w, t, c);
    rect(x, y + t, t, h - 2 * t, c);
    rect(x + w - t, y + t, t, h - 2 * t, c);
}

float UiBatch::textWidth(const std::string& s, float size) const {
    float k = size / kFontPixelSize, w = 0;
    for (unsigned char ch : s) {
        int g = (ch >= 32 && ch < 127) ? ch - 32 : '?' - 32;
        w += kFontAdvance[g] * k;
    }
    return w;
}

std::string UiBatch::fit(const std::string& s, float size, float maxWidth) const {
    if (textWidth(s, size) <= maxWidth) return s;
    std::string t = s;
    while (!t.empty() && textWidth(t + "...", size) > maxWidth) t.pop_back();
    return t + "...";
}

float UiBatch::text(float x, float y, float size, const std::string& s, UiColor c, int align) {
    float k = size / kFontPixelSize;
    float width = textWidth(s, size);
    if (align == 1) x -= width * 0.5f;
    if (align == 2) x -= width;
    // The glyph's cell: its baseline sits kFontBaseline px down; text "top" is the ascent.
    float top = y - (kFontBaseline - kFontPixelSize) * k - 2.0f * k;
    for (unsigned char ch : s) {
        int g = (ch >= 32 && ch < 127) ? ch - 32 : '?' - 32;
        if (g != 0) {
            float u0, v0, layer;
            glyphCell(g, u0, v0, layer);
            float cx = x - kFontPadLeft * k;
            float d = kFontCell / 256.0f;
            quad(cx, top, cx + kFontCell * k, top + kFontCell * k, u0, v0, u0 + d, v0 + d, layer, c);
        }
        x += kFontAdvance[g] * k;
    }
    return width;
}

}  // namespace rpg
