#include "alchemy.h"

#include <algorithm>
#include <cstdio>
#include <sstream>

#include "biome.h"

namespace rpg {

namespace {

const EffectInfo kEffects[kEffectCount] = {
    {"Restore Health", false, 25, 0, "Heals wounds at once."},
    {"Restore Stamina", false, 30, 0, "Refills stamina at once."},
    {"Restore Magicka", false, 30, 0, "Refills magicka at once."},
    {"Regenerate", false, 2, 60, "Health slowly returns."},
    {"Fortify Health", false, 20, 120, "Raises maximum health for a while."},
    {"Fortify Strength", false, 40, 300, "Carry more for a while."},
    {"Swiftness", false, 40, 60, "Run faster for a while."},
    {"Leaping", false, 60, 60, "Jump higher for a while."},
    {"Feather Fall", false, 70, 60, "Fall gently for a while."},
    {"Water Breathing", false, 1, 120, "Breathe under water."},
    {"Night Eye", false, 1, 120, "See in the dark."},
    {"Invisibility", false, 1, 30, "Become unseen."},
    {"Resist Fire", false, 40, 120, "Fire hurts less."},
    {"Resist Frost", false, 40, 120, "Cold hurts less."},
    {"Resist Poison", false, 50, 120, "Poison hurts less."},
    {"Cure Disease", false, 1, 0, "Cures sickness."},
    {"Fortify Magicka", false, 30, 120, "Raises maximum magicka for a while."},
    {"Damage Health", true, 15, 0, "Wounds whoever drinks it."},
    {"Damage Stamina", true, 30, 0, "Drains stamina."},
    {"Damage Magicka", true, 30, 0, "Drains magicka."},
    {"Paralysis", true, 1, 4, "Freezes the drinker in place."},
    {"Slow", true, 40, 30, "Slows the drinker down."},
    {"Weakness to Fire", true, 30, 60, "Fire hurts more."},
    {"Weakness to Frost", true, 30, 60, "Cold hurts more."},
    {"Frenzy", true, 1, 20, "Drives the drinker into a rage."},
    {"Fear", true, 1, 20, "Makes the drinker flee."},
    {"Calm", false, 1, 30, "Soothes anger."},
    {"Lingering Poison", true, 1.5f, 20, "Slowly poisons the drinker."},
};

// Short names for the table below.
constexpr Effect RH = kRestoreHealth, RS = kRestoreStamina, RM = kRestoreMagicka, RG = kRegenerate,
                 FH = kFortifyHealth, FS = kFortifyStrength, SW = kSwiftness, LE = kLeaping,
                 FF = kFeatherFall, WB = kWaterBreathing, NE = kNightEye, IV = kInvisibility,
                 RF = kResistFire, RC = kResistFrost, RP = kResistPoison, CD = kCureDisease,
                 FM = kFortifyMagicka, DH = kDamageHealth, DS = kDamageStamina, DM = kDamageMagicka,
                 PA = kParalysis, SL = kSlow, WF = kWeaknessFire, WC = kWeaknessFrost, FR = kFrenzy,
                 FE = kFear, CA = kCalm, LP = kLingeringPoison;
constexpr uint8_t ANY = kAnyRegion;

// Leaf colours.
#define GREEN {0.27f, 0.40f, 0.17f}
#define DARKGREEN {0.19f, 0.31f, 0.13f}
#define PALEGREEN {0.40f, 0.50f, 0.28f}
#define GREYGREEN {0.40f, 0.46f, 0.36f}
#define OLIVE {0.38f, 0.40f, 0.20f}
#define LUSH {0.18f, 0.40f, 0.14f}

// name, ingredient, home, weight, habitat,
//   {form, bloom, leaf colour, bloom colour, height, glow}, effects, value
const PlantDef kPlants[kPlantCount] = {
    // ---- Found everywhere ----
    {"Wayside Clover", "Clover Blossom", ANY, 0.7f, kHabOpen,
     {kFormMat, kBloomUmbel, GREEN, {0.86f, 0.62f, 0.72f}, 0.22f, false}, {RS, RG, CA, FH}, 2},
    {"Bramble", "Brambleberry", ANY, 0.45f, kHabAny,
     {kFormShrub, kBloomBerries, DARKGREEN, {0.16f, 0.07f, 0.20f}, 0.7f, false}, {RH, DS, SW, WF}, 3},
    {"Yarrow", "Yarrow Flower", ANY, 0.5f, kHabOpen,
     {kFormStalk, kBloomUmbel, GREYGREEN, {0.90f, 0.88f, 0.80f}, 0.6f, false}, {RH, CD, RP, SL}, 3},
    {"Blowball", "Blowball Seeds", ANY, 0.5f, kHabOpen,
     {kFormRosette, kBloomPuff, GREEN, {0.92f, 0.92f, 0.90f}, 0.3f, false}, {FF, SW, RM, FE}, 2},
    {"Nettle", "Nettle Leaf", ANY, 0.45f, kHabShade,
     {kFormStalk, kBloomNone, DARKGREEN, {0.25f, 0.40f, 0.16f}, 0.9f, false}, {FS, DH, RS, RC}, 2},
    {"Toadstool", "Toadstool Cap", ANY, 0.3f, kHabShade,
     {kFormMushrooms, kBloomCaps, {0.86f, 0.84f, 0.76f}, {0.80f, 0.12f, 0.08f}, 0.35f, false}, {DH, FR, NE, RM}, 6},
    {"Ramson", "Ramson Bulb", ANY, 0.35f, kHabShade,
     {kFormRosette, kBloomStar, LUSH, {0.94f, 0.94f, 0.92f}, 0.35f, false}, {CD, RP, FH, DM}, 3},
    {"Woundwort", "Woundwort Leaf", ANY, 0.45f, kHabAny,
     {kFormRosette, kBloomSpike, GREEN, {0.55f, 0.30f, 0.55f}, 0.45f, false}, {RH, RG, CA, WC}, 3},

    // ---- Forest (Elderwood) ----
    {"Bluebell", "Bluebell Flowers", kRegionForest, 1.0f, kHabShade,
     {kFormRosette, kBloomBell, GREEN, {0.30f, 0.36f, 0.86f}, 0.35f, false}, {RM, CA, NE, DS}, 4},
    {"Foxglove", "Foxglove Bells", kRegionForest, 0.6f, kHabShade,
     {kFormStalk, kBloomBell, DARKGREEN, {0.72f, 0.30f, 0.64f}, 1.2f, false}, {DH, FH, PA, RG}, 8},
    {"Wood Sorrel", "Sorrel Leaves", kRegionForest, 1.0f, kHabShade,
     {kFormMat, kBloomCup, LUSH, {0.95f, 0.92f, 0.94f}, 0.15f, false}, {RS, RP, SW, DM}, 2},
    {"Lady Fern", "Fiddlehead", kRegionForest, 1.0f, kHabShade,
     {kFormFern, kBloomNone, LUSH, {0.30f, 0.48f, 0.18f}, 0.8f, false}, {RG, IV, RS, SL}, 3},
    {"Elderberry", "Elderberries", kRegionForest, 0.6f, kHabAny,
     {kFormShrub, kBloomBerries, DARKGREEN, {0.10f, 0.06f, 0.14f}, 0.9f, false}, {RH, CD, RC, LP}, 5},
    {"Chanterelle", "Chanterelle", kRegionForest, 0.6f, kHabShade,
     {kFormMushrooms, kBloomCaps, {0.90f, 0.62f, 0.18f}, {0.95f, 0.66f, 0.18f}, 0.24f, false}, {RS, FS, RF, DM}, 6},
    {"Ghostpipe", "Ghostpipe Stalk", kRegionForest, 0.25f, kHabShade,
     {kFormReeds, kBloomBell, {0.90f, 0.90f, 0.92f}, {0.94f, 0.94f, 0.96f}, 0.4f, true}, {IV, NE, DH, FM}, 14},
    {"Wolfsbane", "Wolfsbane Petals", kRegionForest, 0.35f, kHabAny,
     {kFormStalk, kBloomSpike, DARKGREEN, {0.18f, 0.18f, 0.60f}, 1.0f, false}, {LP, FE, RP, WC}, 10},
    {"Trillium", "Trillium Petals", kRegionForest, 0.6f, kHabShade,
     {kFormRosette, kBloomCup, LUSH, {0.96f, 0.95f, 0.92f}, 0.4f, false}, {RH, RM, CD, FE}, 5},

    // ---- Plains (Sunmeadows) ----
    {"Sun Poppy", "Poppy Petals", kRegionPlains, 1.0f, kHabOpen,
     {kFormStalk, kBloomCup, GREEN, {0.90f, 0.14f, 0.08f}, 0.6f, false}, {CA, PA, RH, WF}, 4},
    {"Cornflower", "Cornflower", kRegionPlains, 1.0f, kHabOpen,
     {kFormStalk, kBloomStar, GREYGREEN, {0.22f, 0.40f, 0.92f}, 0.7f, false}, {NE, RM, SW, RC}, 3},
    {"Lavender", "Lavender", kRegionPlains, 0.8f, kHabOpen,
     {kFormTuft, kBloomSpike, GREYGREEN, {0.56f, 0.42f, 0.82f}, 0.6f, false}, {CA, RM, CD, DS}, 4},
    {"Meadowsweet", "Meadowsweet", kRegionPlains, 0.7f, kHabWet,
     {kFormStalk, kBloomUmbel, GREEN, {0.95f, 0.92f, 0.78f}, 1.1f, false}, {RH, RP, RG, SL}, 4},
    {"Goldgrain", "Goldgrain Ears", kRegionPlains, 1.0f, kHabOpen,
     {kFormTuft, kBloomSpike, {0.62f, 0.58f, 0.30f}, {0.86f, 0.72f, 0.34f}, 0.9f, false}, {RS, FS, FH, WC}, 2},
    {"Sunwheel", "Sunwheel Seeds", kRegionPlains, 0.4f, kHabOpen,
     {kFormStalk, kBloomDisc, GREEN, {0.96f, 0.78f, 0.12f}, 1.8f, false}, {RF, RS, FH, FE}, 6},
    {"Wild Strawberry", "Wild Strawberries", kRegionPlains, 0.7f, kHabOpen,
     {kFormMat, kBloomBerries, LUSH, {0.86f, 0.10f, 0.10f}, 0.18f, false}, {RH, RS, SW, FR}, 4},
    {"Chamomile", "Chamomile", kRegionPlains, 0.8f, kHabOpen,
     {kFormTuft, kBloomStar, PALEGREEN, {0.98f, 0.96f, 0.90f}, 0.4f, false}, {CA, RM, RG, DM}, 3},
    {"Shepherd's Purse", "Purse Pods", kRegionPlains, 0.6f, kHabAny,
     {kFormStalk, kBloomPods, GREEN, {0.56f, 0.64f, 0.30f}, 0.5f, false}, {RH, LE, CD, DS}, 3},

    // ---- Arctic ----
    {"Snowdrop", "Snowdrop Bulb", kRegionArctic, 1.0f, kHabAny,
     {kFormRosette, kBloomBell, GREYGREEN, {0.96f, 0.97f, 0.98f}, 0.25f, false}, {RC, RH, NE, WF}, 4},
    {"Frostberry", "Frostberries", kRegionArctic, 1.0f, kHabAny,
     {kFormMat, kBloomBerries, DARKGREEN, {0.82f, 0.10f, 0.16f}, 0.25f, false}, {RC, RS, FH, SL}, 4},
    {"Rimeleaf Lichen", "Rimeleaf Lichen", kRegionArctic, 0.8f, kHabRocky,
     {kFormLichen, kBloomNone, {0.62f, 0.70f, 0.58f}, {0.70f, 0.78f, 0.66f}, 0.4f, false}, {RC, RP, IV, DM}, 5},
    {"Ice Lily", "Ice Lily Petals", kRegionArctic, 0.2f, kHabWet,
     {kFormRosette, kBloomCup, PALEGREEN, {0.62f, 0.86f, 0.98f}, 0.35f, true}, {RC, FM, RM, PA}, 20},
    {"Arctic Poppy", "Arctic Poppy", kRegionArctic, 0.8f, kHabOpen,
     {kFormStalk, kBloomCup, GREYGREEN, {0.98f, 0.86f, 0.20f}, 0.3f, false}, {RF, RS, CA, WC}, 4},
    {"Cloudberry", "Cloudberries", kRegionArctic, 0.6f, kHabWet,
     {kFormMat, kBloomBerries, GREEN, {0.96f, 0.58f, 0.18f}, 0.2f, false}, {RH, RC, RG, FS}, 5},
    {"Snow Cotton", "Snow Cotton", kRegionArctic, 0.8f, kHabWet,
     {kFormTuft, kBloomPuff, OLIVE, {0.98f, 0.98f, 0.98f}, 0.5f, false}, {FF, RC, LE, DS}, 3},
    {"Frostcap", "Frostcap", kRegionArctic, 0.4f, kHabShade,
     {kFormMushrooms, kBloomCaps, {0.86f, 0.90f, 0.94f}, {0.56f, 0.76f, 0.94f}, 0.3f, false}, {WF, PA, SL, NE}, 8},
    {"Purple Saxifrage", "Saxifrage", kRegionArctic, 0.6f, kHabRocky,
     {kFormMat, kBloomStar, DARKGREEN, {0.64f, 0.26f, 0.70f}, 0.12f, false}, {RM, FF, CD, FE}, 4},

    // ---- Mountains (Greyspine) ----
    {"Crag Star", "Crag Star", kRegionMountains, 0.5f, kHabRocky,
     {kFormRosette, kBloomStar, {0.66f, 0.70f, 0.62f}, {0.94f, 0.94f, 0.88f}, 0.2f, false}, {FF, LE, RC, RM}, 8},
    {"Stonewort", "Stonewort Leaf", kRegionMountains, 0.8f, kHabRocky,
     {kFormSucculent, kBloomNone, {0.42f, 0.50f, 0.36f}, {0.52f, 0.30f, 0.30f}, 0.2f, false}, {FH, FS, RF, SL}, 4},
    {"Fire Thistle", "Thistle Head", kRegionMountains, 0.8f, kHabOpen,
     {kFormStalk, kBloomPuff, GREYGREEN, {0.78f, 0.16f, 0.36f}, 0.9f, false}, {RF, DH, FR, WC}, 4},
    {"Goatberry", "Goatberries", kRegionMountains, 1.0f, kHabAny,
     {kFormShrub, kBloomBerries, DARKGREEN, {0.24f, 0.32f, 0.70f}, 0.6f, false}, {LE, RS, SW, DM}, 3},
    {"Mountain Gentian", "Gentian Root", kRegionMountains, 0.6f, kHabOpen,
     {kFormRosette, kBloomCup, DARKGREEN, {0.12f, 0.22f, 0.86f}, 0.2f, false}, {RM, FM, CD, FE}, 7},
    {"Alpine Rose", "Alpine Rose", kRegionMountains, 0.7f, kHabRocky,
     {kFormShrub, kBloomCup, DARKGREEN, {0.92f, 0.34f, 0.50f}, 0.7f, false}, {RH, CA, FF, WF}, 4},
    {"Rockcap", "Rockcap", kRegionMountains, 0.5f, kHabRocky,
     {kFormMushrooms, kBloomCaps, {0.66f, 0.64f, 0.60f}, {0.50f, 0.48f, 0.46f}, 0.28f, false}, {FS, RP, PA, DS}, 5},
    {"Bitterroot", "Bitterroot", kRegionMountains, 0.5f, kHabRocky,
     {kFormSucculent, kBloomStar, {0.46f, 0.52f, 0.30f}, {0.96f, 0.62f, 0.72f}, 0.15f, false}, {DH, LP, FS, RG}, 6},
    {"Cliff Sage", "Cliff Sage", kRegionMountains, 0.9f, kHabAny,
     {kFormTuft, kBloomNone, {0.52f, 0.58f, 0.50f}, {0.60f, 0.66f, 0.56f}, 0.45f, false}, {LE, RM, NE, RF}, 3},

    // ---- Desert (Saltwaste) ----
    {"Sand Lily", "Sand Lily Petals", kRegionDesert, 0.6f, kHabOpen,
     {kFormSucculent, kBloomCup, {0.50f, 0.56f, 0.40f}, {0.98f, 0.96f, 0.90f}, 0.35f, false}, {RF, WB, CA, RM}, 6},
    {"Ember Pod Cactus", "Ember Pod", kRegionDesert, 0.8f, kHabAny,
     {kFormCactus, kBloomPods, {0.34f, 0.48f, 0.30f}, {0.90f, 0.22f, 0.10f}, 0.5f, false}, {RF, FR, DH, SW}, 5},
    {"Saltbush", "Saltbush Leaves", kRegionDesert, 1.0f, kHabAny,
     {kFormShrub, kBloomNone, {0.46f, 0.52f, 0.44f}, {0.70f, 0.72f, 0.66f}, 0.6f, false}, {RS, RP, DM, FH}, 2},
    {"Dune Sage", "Dune Sage", kRegionDesert, 0.9f, kHabOpen,
     {kFormTuft, kBloomSpike, {0.56f, 0.58f, 0.44f}, {0.70f, 0.56f, 0.80f}, 0.5f, false}, {RF, RS, CD, SL}, 3},
    {"Sunscorch Aloe", "Aloe Gel", kRegionDesert, 0.6f, kHabAny,
     {kFormSucculent, kBloomSpike, {0.42f, 0.54f, 0.40f}, {0.96f, 0.46f, 0.16f}, 0.6f, false}, {RH, RF, RG, WC}, 6},
    {"Scorpion Weed", "Scorpion Weed", kRegionDesert, 0.5f, kHabRocky,
     {kFormTuft, kBloomStar, {0.50f, 0.44f, 0.30f}, {0.46f, 0.20f, 0.50f}, 0.35f, false}, {LP, PA, DH, RP}, 7},
    {"Ghost Gourd", "Ghost Gourd", kRegionDesert, 0.4f, kHabAny,
     {kFormVine, kBloomPods, {0.48f, 0.52f, 0.32f}, {0.78f, 0.80f, 0.68f}, 0.3f, false}, {IV, WB, RS, FE}, 9},
    {"Dustcap", "Dustcap", kRegionDesert, 0.5f, kHabRocky,
     {kFormMushrooms, kBloomCaps, {0.80f, 0.70f, 0.54f}, {0.74f, 0.60f, 0.42f}, 0.24f, false}, {NE, DS, FS, WF}, 5},
    {"Mirage Bloom", "Mirage Petals", kRegionDesert, 0.2f, kHabOpen,
     {kFormCactus, kBloomCup, {0.40f, 0.52f, 0.36f}, {0.98f, 0.52f, 0.82f}, 0.4f, true}, {IV, FR, RM, FM}, 18},

    // ---- Swamp (Murkfen) ----
    {"Bog Lantern", "Bog Lantern Pitcher", kRegionSwamp, 0.6f, kHabWet,
     {kFormRosette, kBloomBell, {0.34f, 0.44f, 0.18f}, {0.70f, 0.82f, 0.30f}, 0.5f, true}, {NE, LP, WB, FM}, 9},
    {"Marsh Mallow", "Mallow Root", kRegionSwamp, 0.8f, kHabWet,
     {kFormStalk, kBloomCup, GREEN, {0.96f, 0.72f, 0.80f}, 1.3f, false}, {RH, CA, CD, WB}, 4},
    {"Blackroot", "Blackroot", kRegionSwamp, 0.8f, kHabWet,
     {kFormReeds, kBloomNone, {0.20f, 0.22f, 0.14f}, {0.16f, 0.14f, 0.12f}, 1.4f, false}, {WB, RP, DM, FS}, 4},
    {"Leech Lily", "Leech Lily", kRegionSwamp, 0.7f, kHabWet,
     {kFormLily, kBloomCup, LUSH, {0.96f, 0.94f, 0.86f}, 0.2f, false}, {WB, DH, RG, CD}, 5},
    {"Cattail", "Cattail Head", kRegionSwamp, 1.0f, kHabWet,
     {kFormReeds, kBloomPods, OLIVE, {0.36f, 0.22f, 0.12f}, 1.8f, false}, {WB, RS, FF, SL}, 2},
    {"Bog Myrtle", "Bog Myrtle", kRegionSwamp, 1.0f, kHabAny,
     {kFormShrub, kBloomNone, {0.30f, 0.38f, 0.20f}, {0.40f, 0.30f, 0.20f}, 0.7f, false}, {CD, RP, FE, RC}, 3},
    {"Mirecap", "Mirecap", kRegionSwamp, 0.6f, kHabShade,
     {kFormMushrooms, kBloomCaps, {0.62f, 0.66f, 0.50f}, {0.26f, 0.32f, 0.16f}, 0.3f, false}, {LP, PA, DS, IV}, 7},
    {"Sundew", "Sundew Leaves", kRegionSwamp, 0.5f, kHabWet,
     {kFormMat, kBloomStar, {0.56f, 0.30f, 0.20f}, {0.92f, 0.24f, 0.28f}, 0.12f, false}, {PA, DH, FR, RM}, 8},
    {"Hag Fern", "Hag Fern Frond", kRegionSwamp, 0.7f, kHabShade,
     {kFormFern, kBloomNone, {0.20f, 0.26f, 0.14f}, {0.30f, 0.26f, 0.16f}, 1.0f, false}, {FE, WB, NE, WC}, 4},

    // ---- Jungle (Verdant Wilds) ----
    {"Viper Orchid", "Viper Orchid", kRegionJungle, 0.35f, kHabShade,
     {kFormStalk, kBloomStar, LUSH, {0.88f, 0.16f, 0.62f}, 0.6f, false}, {LP, PA, FM, IV}, 14},
    {"Bloodvine", "Bloodvine Pods", kRegionJungle, 0.8f, kHabAny,
     {kFormVine, kBloomPods, LUSH, {0.70f, 0.06f, 0.10f}, 0.25f, false}, {FR, DH, FH, RG}, 5},
    {"Sunfruit", "Sunfruit", kRegionJungle, 0.7f, kHabAny,
     {kFormShrub, kBloomPods, LUSH, {0.98f, 0.80f, 0.16f}, 1.0f, false}, {RS, RH, SW, RF}, 5},
    {"Jungle Pepper", "Jungle Pepper", kRegionJungle, 0.8f, kHabAny,
     {kFormShrub, kBloomPods, DARKGREEN, {0.92f, 0.18f, 0.06f}, 0.7f, false}, {RF, FR, WC, SW}, 4},
    {"Dreamleaf", "Dreamleaf", kRegionJungle, 0.8f, kHabShade,
     {kFormFern, kBloomNone, {0.24f, 0.48f, 0.32f}, {0.40f, 0.60f, 0.50f}, 1.0f, false}, {CA, IV, RM, SL}, 5},
    {"Firelily", "Firelily Petals", kRegionJungle, 0.6f, kHabOpen,
     {kFormStalk, kBloomCup, LUSH, {0.98f, 0.46f, 0.08f}, 0.9f, false}, {RF, FM, WC, FE}, 6},
    {"Elephant Ear", "Elephant Ear Leaf", kRegionJungle, 1.0f, kHabShade,
     {kFormRosette, kBloomNone, {0.16f, 0.40f, 0.14f}, {0.20f, 0.44f, 0.16f}, 1.2f, false}, {WB, RG, FH, DS}, 3},
    {"Jaguar Cap", "Jaguar Cap", kRegionJungle, 0.5f, kHabShade,
     {kFormMushrooms, kBloomCaps, {0.92f, 0.86f, 0.70f}, {0.90f, 0.56f, 0.14f}, 0.32f, false}, {SW, LE, FR, DM}, 7},
    {"Crown Flower", "Crown Flower", kRegionJungle, 0.4f, kHabOpen,
     {kFormShrub, kBloomStar, LUSH, {0.70f, 0.50f, 0.96f}, 0.8f, false}, {RH, FM, CA, LP}, 8},

    // ---- Mushroom forest (Sporehollow) ----
    {"Spore Puff", "Puff Spores", kRegionMushroom, 1.0f, kHabAny,
     {kFormPuffballs, kBloomNone, {0.86f, 0.82f, 0.74f}, {0.86f, 0.82f, 0.74f}, 0.3f, false}, {PA, IV, DS, CA}, 4},
    {"Glimmer Moss", "Glimmer Moss", kRegionMushroom, 0.8f, kHabAny,
     {kFormMat, kBloomStar, {0.30f, 0.58f, 0.56f}, {0.40f, 0.96f, 0.88f}, 0.1f, true}, {NE, RM, FM, WF}, 6},
    {"Violet Bell", "Violet Bell", kRegionMushroom, 0.7f, kHabShade,
     {kFormRosette, kBloomBell, {0.36f, 0.30f, 0.46f}, {0.66f, 0.36f, 0.96f}, 0.4f, true}, {RM, FM, IV, FE}, 7},
    {"Sleepcap", "Sleepcap", kRegionMushroom, 1.0f, kHabAny,
     {kFormMushrooms, kBloomCaps, {0.82f, 0.82f, 0.86f}, {0.28f, 0.40f, 0.86f}, 0.4f, false}, {PA, CA, SL, RM}, 5},
    {"Tongue Fungus", "Tongue Fungus", kRegionMushroom, 0.7f, kHabShade,
     {kFormMushrooms, kBloomCaps, {0.80f, 0.56f, 0.56f}, {0.82f, 0.22f, 0.30f}, 0.26f, false}, {RG, DM, FR, RH}, 5},
    {"Lantern Stalk", "Lantern Bulb", kRegionMushroom, 0.5f, kHabAny,
     {kFormReeds, kBloomBerries, {0.56f, 0.52f, 0.60f}, {0.98f, 0.82f, 0.36f}, 0.9f, true}, {NE, RF, FM, LE}, 9},
    {"Fairy Ring", "Fairy Ring Cap", kRegionMushroom, 0.4f, kHabOpen,
     {kFormMushrooms, kBloomCaps, {0.94f, 0.92f, 0.88f}, {0.96f, 0.94f, 0.90f}, 0.2f, false}, {LE, FF, IV, FR}, 8},
    {"Shadowveil", "Shadowveil Frond", kRegionMushroom, 0.6f, kHabShade,
     {kFormFern, kBloomNone, {0.24f, 0.16f, 0.30f}, {0.30f, 0.20f, 0.36f}, 0.8f, false}, {IV, FE, NE, DH}, 6},
    {"Gloomberry", "Gloomberries", kRegionMushroom, 0.6f, kHabAny,
     {kFormShrub, kBloomBerries, {0.30f, 0.24f, 0.40f}, {0.62f, 0.30f, 0.96f}, 0.7f, true}, {RM, DH, RG, NE}, 6},
};

#undef GREEN
#undef DARKGREEN
#undef PALEGREEN
#undef GREYGREEN
#undef OLIVE
#undef LUSH

}  // namespace

const EffectInfo& effectInfo(uint32_t e) { return kEffects[e < kEffectCount ? e : 0]; }
const PlantDef& plantDef(uint32_t i) { return kPlants[i < kPlantCount ? i : 0]; }

std::string potionName(uint32_t effects) {
    std::vector<uint32_t> list;
    bool harmful = false, helpful = false;
    for (uint32_t e = 0; e < kEffectCount; ++e)
        if (effects >> e & 1u) {
            list.push_back(e);
            (kEffects[e].harmful ? harmful : helpful) = true;
        }
    if (list.empty()) return "Ruined Mixture";
    std::string name = harmful && !helpful ? "Poison of " : "Potion of ";
    // Helpful effects first in a mixed potion.
    std::stable_sort(list.begin(), list.end(),
                     [](uint32_t a, uint32_t b) { return kEffects[a].harmful < kEffects[b].harmful; });
    name += kEffects[list[0]].name;
    if (list.size() == 2) name += std::string(" and ") + kEffects[list[1]].name;
    if (list.size() > 2) name += " and More";
    return name;
}

Satchel::Satchel() : counts_(kPlantCount, 0), known_(kPlantCount, 0) {}

int Satchel::knownCount(uint32_t ingredient) const {
    int n = 0;
    for (int s = 0; s < 4; ++s) n += known(ingredient, s);
    return n;
}

uint32_t Satchel::mixEffects(const std::vector<uint32_t>& ing) {
    uint32_t seen = 0, shared = 0;
    for (size_t i = 0; i < ing.size(); ++i) {
        uint32_t mine = 0;
        for (int s = 0; s < 4; ++s) mine |= 1u << kPlants[ing[i]].effects[s];
        shared |= seen & mine;
        seen |= mine;
    }
    return shared;
}

void Satchel::gainSkill(float xp) {
    if (skill_ >= 100) return;
    xp_ += xp;
    // Each level takes a little more practice than the last.
    for (float need = 10.0f + skill_ * 0.6f; xp_ >= need && skill_ < 100; need = 10.0f + skill_ * 0.6f) {
        xp_ -= need;
        skill_ += 1;
    }
}

int Satchel::brew(const std::vector<uint32_t>& ing) {
    if (ing.size() < 2 || ing.size() > 3) return -1;
    for (size_t i = 0; i < ing.size(); ++i) {
        if (ing[i] >= kPlantCount || counts_[ing[i]] == 0) return -1;
        for (size_t j = 0; j < i; ++j)
            if (ing[i] == ing[j]) return -1;
    }
    for (uint32_t i : ing) counts_[i]--;
    uint32_t fx = mixEffects(ing);
    if (!fx) return -1;
    // You learn every effect that showed up in the potion, on each ingredient that has it.
    for (uint32_t i : ing)
        for (int s = 0; s < 4; ++s)
            if (fx >> kPlants[i].effects[s] & 1u) learn(i, s);
    float strength = potionStrength();
    int n = 0;
    for (uint32_t e = 0; e < kEffectCount; ++e) n += fx >> e & 1u;
    gainSkill(4.0f + 2.0f * n);
    for (size_t p = 0; p < potions_.size(); ++p)
        if (potions_[p].effects == fx && std::abs(potions_[p].strength - strength) < 0.05f) {
            potions_[p].count++;
            return (int)p;
        }
    potions_.push_back({fx, strength, 1});
    return (int)potions_.size() - 1;
}

int Satchel::eat(uint32_t ingredient, std::vector<ActiveEffect>& out) {
    if (ingredient >= kPlantCount || counts_[ingredient] == 0) return -1;
    counts_[ingredient]--;
    const PlantDef& p = kPlants[ingredient];
    int learnt = -1;
    for (int s = 0; s < 4 && learnt < 0; ++s)
        if (!known(ingredient, s)) {
            learn(ingredient, s);
            learnt = p.effects[s];
        }
    // Raw ingredients do a little of their first effect only.
    const EffectInfo& e = kEffects[p.effects[0]];
    out.push_back({(Effect)p.effects[0], e.magnitude * 0.25f, std::max(e.duration * 0.25f, 0.0f)});
    if (learnt >= 0) gainSkill(1.0f);
    return learnt;
}

bool Satchel::drink(size_t potion, std::vector<ActiveEffect>& out) {
    if (potion >= potions_.size() || potions_[potion].count == 0) return false;
    Potion& p = potions_[potion];
    for (uint32_t e = 0; e < kEffectCount; ++e)
        if (p.effects >> e & 1u)
            out.push_back({(Effect)e, kEffects[e].magnitude * p.strength, kEffects[e].duration * p.strength});
    if (--p.count == 0) potions_.erase(potions_.begin() + (long)potion);
    return true;
}

std::string Satchel::serialize() const {
    std::ostringstream o;
    o << "skill " << skill_ << " " << xp_ << "\n";
    for (uint32_t i = 0; i < kPlantCount; ++i)
        if (counts_[i] || known_[i]) o << "ing " << i << " " << counts_[i] << " " << (int)known_[i] << "\n";
    for (const Potion& p : potions_) o << "potion " << p.effects << " " << p.strength << " " << p.count << "\n";
    return o.str();
}

void Satchel::deserialize(const std::string& s) {
    *this = Satchel();
    std::istringstream in(s);
    std::string line;
    while (std::getline(in, line)) {
        std::istringstream l(line);
        std::string tag;
        l >> tag;
        if (tag == "skill") {
            l >> skill_ >> xp_;
        } else if (tag == "ing") {
            uint32_t i = 0, n = 0;
            int k = 0;
            if (l >> i >> n >> k && i < kPlantCount) {
                counts_[i] = n;
                known_[i] = (uint8_t)k;
            }
        } else if (tag == "potion") {
            Potion p;
            if (l >> p.effects >> p.strength >> p.count && p.count) potions_.push_back(p);
        }
    }
}

}  // namespace rpg
