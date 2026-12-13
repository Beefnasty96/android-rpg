// Alchemy gameplay and the on-screen UI: picking plants, the satchel screen (eat, brew,
// drink), potion effects, the HUD, and saving it all.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <sstream>

#include "biome.h"
#include "game.h"
#include "noise.h"

namespace rpg {

namespace {

// Morrowind-ish palette: dark leather panels, brass borders, parchment text.
constexpr UiColor kPanel{24, 19, 14, 228};
constexpr UiColor kPanelLight{44, 35, 25, 235};
constexpr UiColor kBorder{186, 152, 96, 255};
constexpr UiColor kText{232, 218, 182, 255};
constexpr UiColor kDim{160, 146, 118, 255};
constexpr UiColor kGood{150, 210, 140, 255};
constexpr UiColor kBad{226, 120, 100, 255};
constexpr UiColor kHighlight{104, 78, 40, 235};
constexpr UiColor kChosen{58, 92, 60, 235};

UiColor alpha(UiColor c, float a) { return {c.r, c.g, c.b, (uint8_t)std::clamp(c.a * a, 0.0f, 255.0f)}; }

enum ButtonId {
    kBtnPick = 1, kBtnSatchel, kBtnClose, kBtnTabIngredients, kBtnTabPotions, kBtnAdd, kBtnEat, kBtnBrew,
    kBtnClear, kBtnDrink, kBtnUp, kBtnDown, kBtnRow0 = 100
};

const char* regionName(uint8_t r) {
    switch (r) {
        case kRegionArctic: return "the frozen north";
        case kRegionForest: return "the Elderwood";
        case kRegionPlains: return "the Sunmeadows";
        case kRegionSwamp: return "the Murkfen";
        case kRegionMushroom: return "Sporehollow";
        case kRegionDesert: return "the Saltwaste";
        case kRegionJungle: return "the Verdant Wilds";
        case kRegionMountains: return "the Greyspine Mountains";
        default: return "every land";
    }
}

std::string clockText(float seconds) {
    int s = (int)std::ceil(seconds);
    char buf[16];
    std::snprintf(buf, sizeof buf, "%d:%02d", s / 60, s % 60);
    return buf;
}

}  // namespace

// ---------------------------------------------------------------------------------------
// Effects
// ---------------------------------------------------------------------------------------
float Game::effectMagnitude(Effect e) const {
    float m = 0;
    for (const ActiveEffect& a : effects_)
        if (a.effect == e) m = std::max(m, a.magnitude);
    return m;
}

float Game::maxHealth() const { return 100.0f + effectMagnitude(kFortifyHealth); }
float Game::maxMagicka() const { return 100.0f + effectMagnitude(kFortifyMagicka); }

void Game::applyEffects(const std::vector<ActiveEffect>& fx) {
    Player& p = player_;
    for (const ActiveEffect& a : fx) {
        switch (a.effect) {
            case kRestoreHealth: p.health = std::min(maxHealth(), p.health + a.magnitude); continue;
            case kRestoreStamina: p.stamina = std::min(100.0f, p.stamina + a.magnitude); continue;
            case kRestoreMagicka: p.magicka = std::min(maxMagicka(), p.magicka + a.magnitude); continue;
            case kDamageHealth: p.health = std::max(1.0f, p.health - a.magnitude); continue;
            case kDamageStamina: p.stamina = std::max(0.0f, p.stamina - a.magnitude); continue;
            case kDamageMagicka: p.magicka = std::max(0.0f, p.magicka - a.magnitude); continue;
            case kCureDisease: continue;  // no diseases yet
            default: break;
        }
        if (a.remaining <= 0) continue;
        // Lasting effects: a new dose replaces a weaker or shorter one.
        bool merged = false;
        for (ActiveEffect& e : effects_)
            if (e.effect == a.effect) {
                e.magnitude = std::max(e.magnitude, a.magnitude);
                e.remaining = std::max(e.remaining, a.remaining);
                merged = true;
            }
        if (!merged) effects_.push_back(a);
    }
}

void Game::updateEffects(float dt) {
    Player& p = player_;
    for (ActiveEffect& e : effects_) {
        if (e.effect == kRegenerate) p.health = std::min(maxHealth(), p.health + e.magnitude * dt);
        if (e.effect == kLingeringPoison) p.health = std::max(1.0f, p.health - e.magnitude * dt);
        e.remaining -= dt;
    }
    effects_.erase(std::remove_if(effects_.begin(), effects_.end(), [](const ActiveEffect& e) { return e.remaining <= 0; }),
                   effects_.end());
    // Stamina and magicka come back on their own; health only very slowly.
    p.stamina = std::min(100.0f, p.stamina + 5.0f * dt);
    p.magicka = std::min(maxMagicka(), p.magicka + 1.0f * dt);
    p.health = std::min(maxHealth(), p.health + 0.1f * dt);
}

void Game::toast(const std::string& text) {
    toasts_.push_back({text, 0.0f});
    if (toasts_.size() > 4) toasts_.erase(toasts_.begin());
}

// ---------------------------------------------------------------------------------------
// Picking
// ---------------------------------------------------------------------------------------
void Game::pickTarget() {
    if (!hasTarget_) return;
    const PlantDef& d = plantDef(target_.plant);
    // Common plants sometimes give two.
    uint32_t n = (d.weight >= 0.6f && hash01((int)(target_.key & 0xFFFFFF), (int)(clock_), 7u) < 0.3f) ? 2 : 1;
    satchel_.add(target_.plant, n);
    vegetation_.pick(target_.key, clock_);
    hasTarget_ = false;
    toast(std::string(n > 1 ? "+2 " : "+1 ") + d.ingredient);
}

// ---------------------------------------------------------------------------------------
// The satchel screen
// ---------------------------------------------------------------------------------------
std::vector<uint32_t> Game::menuItems() const {
    std::vector<uint32_t> items;
    if (tab_ == 0) {
        for (uint32_t i = 0; i < kPlantCount; ++i)
            if (satchel_.count(i) > 0) items.push_back(i);
        std::sort(items.begin(), items.end(),
                  [](uint32_t a, uint32_t b) { return std::string(plantDef(a).ingredient) < plantDef(b).ingredient; });
    } else {
        for (uint32_t i = 0; i < satchel_.potions().size(); ++i) items.push_back(i);
    }
    return items;
}

void Game::pressButton(int id) {
    std::vector<uint32_t> items = menuItems();
    auto current = [&]() -> int { return cursor_ < (int)items.size() ? (int)items[cursor_] : -1; };
    switch (id) {
        case kBtnPick: pickTarget(); break;
        case kBtnSatchel: menuOpen_ = true; mortar_.clear(); break;
        case kBtnClose: menuOpen_ = false; mortar_.clear(); break;
        case kBtnTabIngredients: tab_ = 0; cursor_ = scroll_ = 0; break;
        case kBtnTabPotions: tab_ = 1; cursor_ = scroll_ = 0; break;
        case kBtnUp: cursor_ = std::max(0, cursor_ - 1); break;
        case kBtnDown: cursor_ = std::min((int)items.size() - 1, cursor_ + 1); break;
        case kBtnAdd: {
            int ing = current();
            if (tab_ != 0 || ing < 0) break;
            auto it = std::find(mortar_.begin(), mortar_.end(), (uint32_t)ing);
            if (it != mortar_.end()) mortar_.erase(it);
            else if (mortar_.size() < 3) mortar_.push_back((uint32_t)ing);
            else toast("The mortar holds three ingredients at most.");
            break;
        }
        case kBtnClear: mortar_.clear(); break;
        case kBtnEat: {
            int ing = current();
            if (tab_ != 0 || ing < 0) break;
            std::vector<ActiveEffect> fx;
            int learnt = satchel_.eat((uint32_t)ing, fx);
            applyEffects(fx);
            toast(std::string("You eat the ") + plantDef(ing).ingredient + "." +
                  (learnt >= 0 ? std::string(" Learnt: ") + effectInfo(learnt).name : std::string("")));
            if (satchel_.count(ing) == 0) mortar_.erase(std::remove(mortar_.begin(), mortar_.end(), (uint32_t)ing), mortar_.end());
            break;
        }
        case kBtnBrew: {
            if (mortar_.size() < 2) { toast("Choose two or three ingredients to brew."); break; }
            int made = satchel_.brew(mortar_);
            if (made < 0) toast("The mixture fizzles: these ingredients share no effect.");
            else toast("You brew a " + potionName(satchel_.potions()[made].effects) + ".");
            // Keep the recipe ready to brew again while there are ingredients left.
            mortar_.erase(std::remove_if(mortar_.begin(), mortar_.end(), [&](uint32_t i) { return satchel_.count(i) == 0; }),
                          mortar_.end());
            break;
        }
        case kBtnDrink: {
            int pot = current();
            if (tab_ != 1 || pot < 0) break;
            std::string name = potionName(satchel_.potions()[pot].effects);
            std::vector<ActiveEffect> fx;
            if (satchel_.drink((size_t)pot, fx)) {
                applyEffects(fx);
                toast("You drink the " + name + ".");
            }
            break;
        }
        default:
            if (id >= kBtnRow0) {
                int row = id - kBtnRow0;
                if (row == cursor_ && tab_ == 0) pressButton(kBtnAdd);  // tap again to add / remove
                cursor_ = row;
            }
            break;
    }
    items = menuItems();
    cursor_ = std::clamp(cursor_, 0, std::max(0, (int)items.size() - 1));
}

void Game::updateMenu(const InputState& in) {
    if (in.back) { pressButton(kBtnClose); return; }
    if (in.tap)
        for (const Button& b : buttons_)
            if (in.tapX >= b.x && in.tapX < b.x + b.w && in.tapY >= b.y && in.tapY < b.y + b.h) {
                pressButton(b.id);
                return;
            }
    if (in.navY < 0) pressButton(kBtnUp);
    if (in.navY > 0) pressButton(kBtnDown);
    if (in.navX != 0) pressButton(tab_ == 0 ? kBtnTabPotions : kBtnTabIngredients);
    if (in.confirm) pressButton(tab_ == 0 ? kBtnAdd : kBtnDrink);
    if (in.interact && tab_ == 0) pressButton(kBtnBrew);
    if (in.use && tab_ == 0) pressButton(kBtnEat);
}

bool Game::uiWantsTap(float x, float y) const {
    if (menuOpen_) return true;
    for (const Button& b : buttons_)
        if (x >= b.x && x < b.x + b.w && y >= b.y && y < b.y + b.h) return true;
    return false;
}

// ---------------------------------------------------------------------------------------
// Drawing
// ---------------------------------------------------------------------------------------
void Game::buildUi(UiBatch& ui, float W, float H) {
    ui.begin(W, H);
    buttons_.clear();
    const float k = H / 720.0f;  // layout is designed for 720 pixels tall
    auto button = [&](float x, float y, float w, float h, const std::string& label, int id, bool on = true) {
        ui.rect(x, y, w, h, on ? kPanelLight : alpha(kPanel, 0.7f));
        ui.frame(x, y, w, h, std::max(1.0f, 2 * k), on ? kBorder : alpha(kBorder, 0.4f));
        ui.text(x + w * 0.5f, y + (h - 22 * k) * 0.5f, 22 * k, label, on ? kText : kDim, 1);
        if (on) buttons_.push_back({x, y, w, h, id});
    };
    const Player& p = player_;

    if (!menuOpen_) {
        // Crosshair.
        ui.rect(W * 0.5f - 2 * k, H * 0.5f - 2 * k, 4 * k, 4 * k, {240, 236, 220, 200});
        // What you're looking at.
        if (hasTarget_) {
            const PlantDef& d = plantDef(target_.plant);
            std::string action = touchMode_ ? std::string("Pick ") + d.ingredient
                                            : std::string("(X) Pick ") + d.ingredient;
            float tw = std::max(ui.textWidth(d.name, 26 * k), ui.textWidth(action, 20 * k)) + 30 * k;
            float y = H * 0.5f + 40 * k;
            ui.rect(W * 0.5f - tw * 0.5f, y, tw, 64 * k, kPanel);
            ui.frame(W * 0.5f - tw * 0.5f, y, tw, 64 * k, std::max(1.0f, 1.5f * k), kBorder);
            ui.text(W * 0.5f, y + 6 * k, 26 * k, d.name, kText, 1);
            ui.text(W * 0.5f, y + 36 * k, 20 * k, action, kDim, 1);
            if (touchMode_) button(W - 250 * k, H * 0.5f - 40 * k, 200 * k, 80 * k, "Pick", kBtnPick);
        }
        if (touchMode_) button(W - 190 * k, 24 * k, 160 * k, 56 * k, "Satchel", kBtnSatchel);

        // Health, magicka, stamina bars, bottom left.
        struct Bar { float v, max; UiColor c; };
        const Bar bars[3] = {{p.health, maxHealth(), {196, 52, 40, 255}},
                             {p.magicka, maxMagicka(), {60, 96, 210, 255}},
                             {p.stamina, 100.0f, {70, 170, 70, 255}}};
        for (int i = 0; i < 3; ++i) {
            float x = 24 * k, y = H - 70 * k + i * 16 * k, w = 200 * k, h = 11 * k;
            ui.rect(x - 2 * k, y - 2 * k, w + 4 * k, h + 4 * k, {16, 12, 8, 200});
            ui.rect(x, y, w * std::clamp(bars[i].v / bars[i].max, 0.0f, 1.0f), h, bars[i].c);
        }
        // Lasting potion effects, top left.
        float y = 20 * k;
        for (const ActiveEffect& e : effects_) {
            const EffectInfo& info = effectInfo(e.effect);
            ui.text(24 * k, y, 20 * k, std::string(info.name) + "  " + clockText(e.remaining), info.harmful ? kBad : kGood);
            y += 26 * k;
        }
        // Messages, bottom centre, fading out.
        float ty = H - 120 * k - 30 * k * (toasts_.size() - 1);
        for (const Toast& t : toasts_) {
            float a = std::clamp(4.0f - t.age, 0.0f, 1.0f);
            float tw = ui.textWidth(t.text, 22 * k) + 24 * k;
            ui.rect(W * 0.5f - tw * 0.5f, ty - 4 * k, tw, 30 * k, alpha(kPanel, a * 0.8f));
            ui.text(W * 0.5f, ty, 22 * k, t.text, alpha(kText, a), 1);
            ty += 30 * k;
        }
        return;
    }

    // ---- Satchel screen ----
    ui.rect(0, 0, W, H, {0, 0, 0, 120});
    float px = 30 * k, py = 24 * k, pw = W - 60 * k, ph = H - 48 * k;
    ui.rect(px, py, pw, ph, kPanel);
    ui.frame(px, py, pw, ph, 3 * k, kBorder);
    ui.text(px + 24 * k, py + 16 * k, 34 * k, "Satchel", kText);
    char skill[48];
    std::snprintf(skill, sizeof skill, "Alchemy %d", (int)satchel_.skill());
    ui.text(px + 200 * k, py + 26 * k, 20 * k, skill, kDim);
    button(px + 360 * k, py + 14 * k, 190 * k, 48 * k, "Ingredients", kBtnTabIngredients);
    button(px + 560 * k, py + 14 * k, 150 * k, 48 * k, "Potions", kBtnTabPotions);
    ui.frame(px + (tab_ == 0 ? 360 : 560) * k - 3 * k, py + 11 * k, (tab_ == 0 ? 196 : 156) * k, 54 * k, 3 * k,
             {240, 210, 140, 255});
    button(px + pw - 150 * k, py + 14 * k, 130 * k, 48 * k, "Close", kBtnClose);

    std::vector<uint32_t> items = menuItems();
    cursor_ = std::clamp(cursor_, 0, std::max(0, (int)items.size() - 1));
    // The list, left.
    float lx = px + 20 * k, ly = py + 80 * k, lw = pw * 0.42f, rowH = 40 * k;
    float listH = ph - 80 * k - (touchMode_ ? 70 : 50) * k;
    int rows = std::max(1, (int)(listH / rowH));
    if (cursor_ < scroll_) scroll_ = cursor_;
    if (cursor_ >= scroll_ + rows) scroll_ = cursor_ - rows + 1;
    scroll_ = std::clamp(scroll_, 0, std::max(0, (int)items.size() - rows));
    ui.rect(lx, ly, lw, rows * rowH, {12, 9, 6, 200});
    if (items.empty())
        ui.text(lx + 16 * k, ly + 12 * k, 22 * k,
                tab_ == 0 ? "No ingredients yet. Pick plants in the wild." : "No potions yet. Brew some!", kDim);
    for (int r = 0; r < rows && scroll_ + r < (int)items.size(); ++r) {
        int idx = scroll_ + r;
        float y = ly + r * rowH;
        bool inMortar = tab_ == 0 && std::find(mortar_.begin(), mortar_.end(), items[idx]) != mortar_.end();
        if (idx == cursor_) ui.rect(lx, y, lw, rowH, kHighlight);
        else if (inMortar) ui.rect(lx, y, lw, rowH, kChosen);
        std::string name, count;
        if (tab_ == 0) {
            name = plantDef(items[idx]).ingredient;
            count = std::to_string(satchel_.count(items[idx]));
        } else {
            const Potion& pot = satchel_.potions()[items[idx]];
            name = potionName(pot.effects);
            count = std::to_string(pot.count);
        }
        if (inMortar) name = "* " + name;
        ui.text(lx + 14 * k, y + 8 * k, 22 * k, ui.fit(name, 22 * k, lw - 80 * k), kText);
        ui.text(lx + lw - 14 * k, y + 8 * k, 22 * k, count, kDim, 2);
        buttons_.push_back({lx, y, lw, rowH, kBtnRow0 + idx});
    }
    if (touchMode_) {
        button(lx, ly + rows * rowH + 10 * k, lw * 0.5f - 5 * k, 50 * k, "Up", kBtnUp, scroll_ > 0 || cursor_ > 0);
        button(lx + lw * 0.5f + 5 * k, ly + rows * rowH + 10 * k, lw * 0.5f - 5 * k, 50 * k, "Down", kBtnDown,
               cursor_ + 1 < (int)items.size());
    }

    // Details, right.
    float dx = lx + lw + 30 * k, dy = ly, dw = px + pw - 20 * k - dx;
    if (tab_ == 0 && !items.empty()) {
        uint32_t ing = items[cursor_];
        const PlantDef& d = plantDef(ing);
        ui.text(dx, dy, 30 * k, d.ingredient, kText);
        ui.text(dx, dy + 40 * k, 20 * k, std::string("From the ") + d.name + ", found in " + regionName(d.home) + ".", kDim);
        char line[64];
        std::snprintf(line, sizeof line, "Worth %d gold each", d.value);
        ui.text(dx, dy + 66 * k, 20 * k, line, kDim);
        for (int s = 0; s < 4; ++s) {
            bool known = satchel_.known(ing, s);
            const EffectInfo& e = effectInfo(d.effects[s]);
            ui.text(dx + 10 * k, dy + 104 * k + s * 30 * k, 22 * k, known ? e.name : "?  (unknown)",
                    known ? (e.harmful ? kBad : kGood) : kDim);
        }
        bool inMortar = std::find(mortar_.begin(), mortar_.end(), ing) != mortar_.end();
        float by = dy + 230 * k;
        std::string addLabel = inMortar ? "Take out" : "Add to mortar";
        std::string eatLabel = "Eat";
        if (!touchMode_) { addLabel = "(A) " + addLabel; eatLabel = "(Y) Eat"; }
        button(dx, by, 240 * k, 50 * k, addLabel, kBtnAdd);
        button(dx + 250 * k, by, 140 * k, 50 * k, eatLabel, kBtnEat);
    } else if (tab_ == 1 && !items.empty()) {
        const Potion& pot = satchel_.potions()[items[cursor_]];
        ui.text(dx, dy, 28 * k, ui.fit(potionName(pot.effects), 28 * k, dw), kText);
        float y = dy + 50 * k;
        for (uint32_t e = 0; e < kEffectCount; ++e)
            if (pot.effects >> e & 1u) {
                const EffectInfo& info = effectInfo(e);
                char line[96];
                if (info.duration > 0)
                    std::snprintf(line, sizeof line, "%s  (%s)", info.name, clockText(info.duration * pot.strength).c_str());
                else
                    std::snprintf(line, sizeof line, "%s", info.name);
                ui.text(dx + 10 * k, y, 22 * k, line, info.harmful ? kBad : kGood);
                ui.text(dx + 30 * k, y + 26 * k, 18 * k, info.blurb, kDim);
                y += 58 * k;
            }
        button(dx, y + 10 * k, 200 * k, 50 * k, touchMode_ ? "Drink" : "(A) Drink", kBtnDrink);
    }

    // The mortar, bottom right.
    if (tab_ == 0) {
        float my = py + ph - 200 * k;
        ui.rect(dx - 10 * k, my, dw + 10 * k, 180 * k, kPanelLight);
        ui.frame(dx - 10 * k, my, dw + 10 * k, 180 * k, 2 * k, alpha(kBorder, 0.7f));
        ui.text(dx, my + 10 * k, 24 * k, "Mortar and pestle", kText);
        for (int s = 0; s < 3; ++s) {
            std::string name = s < (int)mortar_.size() ? plantDef(mortar_[s]).ingredient : "(empty)";
            ui.text(dx + 10 * k, my + 44 * k + s * 26 * k, 20 * k, ui.fit(name, 20 * k, dw * 0.5f), s < (int)mortar_.size() ? kText : kDim);
        }
        // What would come out: named only if every resulting effect is already known.
        std::string result = "Add two or three ingredients";
        UiColor rc = kDim;
        if (mortar_.size() >= 2) {
            uint32_t fx = Satchel::mixEffects(mortar_);
            bool allKnown = true, anyKnownShared = false;
            for (uint32_t i : mortar_)
                for (int s = 0; s < 4; ++s) {
                    bool shared = fx >> plantDef(i).effects[s] & 1u;
                    if (shared && !satchel_.known(i, s)) allKnown = false;
                    anyKnownShared |= shared && satchel_.known(i, s);
                }
            bool everythingKnown = true;
            for (uint32_t i : mortar_) everythingKnown &= satchel_.knownCount(i) == 4;
            if (fx && allKnown) { result = potionName(fx); rc = kGood; }
            else if (!fx && everythingKnown) { result = "These share no effect"; rc = kBad; }
            else { result = anyKnownShared ? "Partly known: brew to find out" : "Unknown: brew to find out"; }
        }
        ui.text(dx + dw * 0.5f, my + 44 * k, 20 * k, ui.fit(result, 20 * k, dw * 0.5f - 10 * k), rc);
        button(dx + dw * 0.5f, my + 110 * k, 170 * k, 50 * k, touchMode_ ? "Brew" : "(X) Brew", kBtnBrew, mortar_.size() >= 2);
        button(dx + dw * 0.5f + 180 * k, my + 110 * k, 110 * k, 50 * k, "Clear", kBtnClear, !mortar_.empty());
    }
    if (!touchMode_)
        ui.text(px + pw * 0.5f, py + ph - 34 * k, 18 * k,
                "D-pad: choose    Left/Right: switch tab    B or Start: close", kDim, 1);
    // Messages, in the gap above the mortar.
    float ty = py + ph - (tab_ == 0 ? 300 : 150) * k;
    for (const Toast& t : toasts_) {
        float a = std::clamp(4.0f - t.age, 0.0f, 1.0f);
        ui.text(dx + dw * 0.5f, ty, 20 * k, ui.fit(t.text, 20 * k, dw), alpha(kText, a), 1);
        ty += 26 * k;
    }
}

// ---------------------------------------------------------------------------------------
// Saving
// ---------------------------------------------------------------------------------------
std::string Game::saveState() const {
    std::ostringstream o;
    o.precision(10);
    o << "rpgsave 1\n";
    o << "clock " << clock_ << "\n";
    o << "stats " << player_.health << " " << player_.magicka << " " << player_.stamina << "\n";
    for (const ActiveEffect& e : effects_) o << "effect " << (int)e.effect << " " << e.magnitude << " " << e.remaining << "\n";
    for (const auto& kv : vegetation_.pickedPlants()) o << "picked " << kv.first << " " << kv.second << "\n";
    o << satchel_.serialize();
    return o.str();
}

void Game::loadState(const std::string& s) {
    std::istringstream in(s);
    std::string line, satchelLines;
    std::unordered_map<uint64_t, double> picked;
    effects_.clear();
    while (std::getline(in, line)) {
        std::istringstream l(line);
        std::string tag;
        l >> tag;
        if (tag == "clock") l >> clock_;
        else if (tag == "stats") l >> player_.health >> player_.magicka >> player_.stamina;
        else if (tag == "effect") {
            int e = 0;
            ActiveEffect a{};
            if (l >> e >> a.magnitude >> a.remaining && e >= 0 && e < kEffectCount) {
                a.effect = (Effect)e;
                effects_.push_back(a);
            }
        } else if (tag == "picked") {
            uint64_t key = 0;
            double t = 0;
            if (l >> key >> t) picked[key] = t;
        } else if (tag == "skill" || tag == "ing" || tag == "potion") {
            satchelLines += line + "\n";
        }
    }
    satchel_.deserialize(satchelLines);
    vegetation_.setPickedPlants(picked);
}

}  // namespace rpg
