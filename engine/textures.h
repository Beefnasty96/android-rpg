// Procedurally painted, tiling textures for the ground and the props (trees, rocks).
// Generated at startup, so no image files ship with the app.
#pragma once
#include <cstdint>
#include <vector>

namespace rpg {

// Texture array layers. Keep in sync with the defines in shaders/common.glsl.
enum TexLayer : uint32_t {
    kTexGrass = 0,
    kTexForestFloor,
    kTexDirt,
    kTexRock,
    kTexSand,
    kTexSnow,
    kTexBark,     // greyscale, tinted by the prop's colour
    kTexFoliage,  // greyscale, tinted by the prop's colour
    kTexMud,      // swamp mud with puddle sheen
    kTexMoss,     // mushroom-forest moss (violet / teal)
    kTexBirch,    // greyscale papery bark with dark bands and lenticels (birch, beech)
    kTexFungus,   // greyscale smooth, softly speckled skin (mushroom stalks, cacti, crystals)
    kTexFont0,    // UI text: white glyphs, coverage in alpha (font_data.h)
    kTexFont1,
    kTexLayerCount
};

constexpr uint32_t kTexSize = 256;

struct TextureArrayData {
    uint32_t size = 0, layers = 0, mipLevels = 0;
    // RGBA8 sRGB, ordered layer by layer, each layer mip 0 first then smaller mips.
    std::vector<uint8_t> pixels;
    // Byte offset of (layer, mip) inside pixels.
    size_t offset(uint32_t layer, uint32_t mip) const;
};

TextureArrayData generateWorldTextures();

}  // namespace rpg
