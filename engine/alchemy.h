// Alchemy: the plants and mushrooms that grow in the world, the ingredients picked from them,
// the effects those ingredients carry, and brewing potions from them.
//
// Every ingredient has four effects. Eating one teaches you its first effect; brewing two or
// three ingredients together makes a potion of every effect that at least two of them share
// (and teaches you those effects on each ingredient).
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace rpg {

enum Effect : uint8_t {
    kRestoreHealth = 0,
    kRestoreStamina,
    kRestoreMagicka,
    kRegenerate,        // health slowly comes back
    kFortifyHealth,
    kFortifyStrength,   // carry more
    kSwiftness,         // run faster
    kLeaping,           // jump higher
    kFeatherFall,       // fall slowly
    kWaterBreathing,
    kNightEye,
    kInvisibility,
    kResistFire,
    kResistFrost,
    kResistPoison,
    kCureDisease,
    kFortifyMagicka,
    kDamageHealth,      // harmful from here on
    kDamageStamina,
    kDamageMagicka,
    kParalysis,
    kSlow,
    kWeaknessFire,
    kWeaknessFrost,
    kFrenzy,
    kFear,
    kCalm,
    kLingeringPoison,
    kEffectCount
};

struct EffectInfo {
    const char* name;
    bool harmful;      // makes a poison rather than a potion
    float magnitude;   // points, percent or metres per second, per the effect
    float duration;    // seconds; 0 = happens at once
    const char* blurb; // one line for the satchel screen
};
const EffectInfo& effectInfo(uint32_t e);

// How a plant looks: its overall form, and the part you pick from it.
enum PlantForm : uint8_t {
    kFormRosette,    // leaves flat round the base, flowers on stalks above
    kFormTuft,       // a clump of grass blades, flowers on some of them
    kFormShrub,      // a small leafy bush, blooms or berries dotted over it
    kFormFern,       // arching fronds
    kFormMushrooms,  // a cluster of mushrooms (the caps are what you pick)
    kFormMat,        // a low mat or cushion hugging the ground
    kFormStalk,      // a few tall leafy stems, flowers at the top
    kFormReeds,      // tall straight blades with a head on top
    kFormVine,       // creeping runners along the ground with pods on them
    kFormSucculent,  // thick pointed leaves in a rosette
    kFormCactus,     // a ball cactus, fruit on top
    kFormLily,       // flat round pads on the ground with a bloom in the middle
    kFormPuffballs,  // round puffballs sitting in the moss
    kFormLichen,     // crusty patches on a stone
};
enum BloomKind : uint8_t {
    kBloomNone,     // the leaves or stalks are the ingredient
    kBloomCup,      // open cup-shaped flowers
    kBloomStar,     // flat star-shaped flowers
    kBloomBell,     // hanging bells
    kBloomSpike,    // a spike of many little flowers
    kBloomBerries,  // clusters of berries
    kBloomPods,     // seed pods or fruit
    kBloomPuff,     // fluffy seed heads
    kBloomUmbel,    // flat clusters of tiny flowers
    kBloomDisc,     // one big round flower head
    kBloomCaps,     // mushroom caps (mushroom forms)
};

struct PlantLook {
    PlantForm form;
    BloomKind bloom;
    float leaf[3];   // sRGB colour of leaves / stems / caps (0.73 = the texture's own brightness)
    float bloom3[3]; // sRGB colour of the picked part
    float height;    // metres
    bool glow;       // blooms glow softly
};

// Where in its biome a plant likes to grow.
enum Habitat : uint8_t { kHabAny, kHabShade, kHabOpen, kHabWet, kHabRocky };

constexpr uint8_t kAnyRegion = 255;

struct PlantDef {
    const char* name;        // the plant, as seen in the world
    const char* ingredient;  // what you pick from it
    uint8_t home;            // Region it is native to, or kAnyRegion
    float weight;            // how common: 1 common, 0.5 uncommon, 0.2 rare
    Habitat habitat;
    PlantLook look;
    uint8_t effects[4];
    uint16_t value;          // gold, for trading later
};

constexpr uint32_t kPlantCount = 80;
const PlantDef& plantDef(uint32_t i);

// ---------------------------------------------------------------------------------------
// The player's satchel: ingredients, what you know about them, potions, alchemy skill.
// ---------------------------------------------------------------------------------------
struct Potion {
    uint32_t effects = 0;   // bit mask of Effect
    float strength = 1;     // multiplies every effect's magnitude and duration
    uint32_t count = 0;
};

struct ActiveEffect {
    Effect effect;
    float magnitude;
    float remaining;  // seconds
};

class Satchel {
public:
    Satchel();
    uint32_t count(uint32_t ingredient) const { return counts_[ingredient]; }
    void add(uint32_t ingredient, uint32_t n = 1) { counts_[ingredient] += n; }
    bool known(uint32_t ingredient, int slot) const { return (known_[ingredient] >> slot) & 1u; }
    void learn(uint32_t ingredient, int slot) { known_[ingredient] |= 1u << slot; }
    int knownCount(uint32_t ingredient) const;

    // Effects a mix would have (bit mask): those found on at least two of the ingredients.
    static uint32_t mixEffects(const std::vector<uint32_t>& ingredients);
    // Brews one potion from 2 or 3 different ingredients you have. Returns the potion's index
    // in potions(), or -1 if they share no effect (the ingredients are still used up).
    int brew(const std::vector<uint32_t>& ingredients);
    // Eats one ingredient: learns its first unknown effect and applies all four weakly.
    // Returns the effect learnt, or -1 if all were already known.
    int eat(uint32_t ingredient, std::vector<ActiveEffect>& out);
    // Drinks one of a potion; its effects go to `out`.
    bool drink(size_t potion, std::vector<ActiveEffect>& out);

    const std::vector<Potion>& potions() const { return potions_; }
    float skill() const { return skill_; }  // alchemy skill, 15..100
    float potionStrength() const { return 1.0f + (skill_ - 15.0f) / 60.0f; }

    std::string serialize() const;
    void deserialize(const std::string& s);

private:
    void gainSkill(float xp);
    std::vector<uint32_t> counts_;
    std::vector<uint8_t> known_;   // bit per effect slot
    std::vector<Potion> potions_;
    float skill_ = 15, xp_ = 0;
};

// "Potion of Swiftness", "Poison of Paralysis", "Potion of Restore Health and Swiftness"...
std::string potionName(uint32_t effects);

}  // namespace rpg
