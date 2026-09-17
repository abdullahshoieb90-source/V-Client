#pragma once

// Pure logic of the Best Armor module: which identifiers count as armor, how
// two pieces of armor compare, which piece of each armor type is "the
// strongest", and the geometry of the frame drawn around an inventory icon.
//
// Like slotdecor_layout.hpp this header stays free of Minecraft types so the
// logic can be exercised by host unit tests without a game build.

#include <algorithm>
#include <array>
#include <cstdint>
#include <string>
#include <string_view>

namespace bedrocktools::bestarmor {

// The player's four ordinary armor types. Elytra and horse/wolf armor are
// deliberately not ranked: elytra is picked for flight rather than protection
// and horse/wolf armor cannot be worn, so "strongest" would be meaningless.
enum class ArmorType : std::uint8_t {
    None = 0,
    Helmet,
    Chestplate,
    Leggings,
    Boots,
};

inline constexpr std::size_t ArmorTypeCount = 4;

// A GUI item icon is 16 game UI units wide and tall at scale 1 (the same
// vanilla item size the HUD icon modules render at).
inline constexpr float VanillaIconSize = 16.0f;

// "minecraft:Diamond_Helmet" -> "diamond_helmet": namespace stripped,
// lower-cased. Identifiers are ASCII, so the plain A-Z fold is enough and,
// unlike tolower(), cannot pick up a locale.
inline std::string unqualifiedLowerName(std::string_view rawName) {
    const auto separator = rawName.rfind(':');
    if (separator != std::string_view::npos) rawName.remove_prefix(separator + 1);
    std::string name;
    name.reserve(rawName.size());
    for (const char character : rawName) {
        if (character >= 'A' && character <= 'Z') name.push_back(static_cast<char>(character - 'A' + 'a'));
        else name.push_back(character);
    }
    return name;
}

// Which of the four armor slots an identifier belongs to. Every vanilla
// material (and future ones that keep the naming scheme) shares these
// suffixes, so no material list is needed here.
inline ArmorType armorTypeFromName(std::string_view name) {
    if (name.ends_with("_helmet")) return ArmorType::Helmet;
    if (name.ends_with("_chestplate")) return ArmorType::Chestplate;
    if (name.ends_with("_leggings")) return ArmorType::Leggings;
    if (name.ends_with("_boots")) return ArmorType::Boots;
    return ArmorType::None;
}

// Material tiers, ordered by the armor points a full set gives:
// leather 7 < copper 10 < gold 11 < chainmail 12 < iron 15 < diamond 20.
// Turtle ranks just above iron (an iron-grade helmet plus water breathing)
// and netherite above diamond (same points plus toughness and knockback
// resistance). An unknown material - a behavior pack's custom armor -
// returns 0 and armorScore() falls back to the item's max damage instead.
inline int armorMaterialTier(std::string_view name) {
    struct Material {
        std::string_view prefix;
        int tier;
    };
    constexpr Material materials[] = {
        {"leather_", 1},
        {"copper_", 2},
        {"golden_", 3},
        {"chainmail_", 4},
        {"iron_", 5},
        {"turtle_", 6},
        {"diamond_", 7},
        {"netherite_", 8},
    };
    for (const Material& material : materials) {
        if (name.starts_with(material.prefix)) return material.tier;
    }
    return 0;
}

struct ArmorStats {
    int tier = 0;       // armorMaterialTier(), 0 when the material is unknown
    int maxDamage = 0;  // Item::getMaxDamage(), 0 when not damageable
    int damage = 0;     // ItemStackBase::getDamageValue() (already used)
};

// Higher is stronger. The material decides; only two pieces of the same
// material are separated by their condition, so a fresh leather helmet never
// outranks a worn diamond one. Armor with an unknown material is ranked by
// max damage, which tracks material quality closely (leather 55/80/75/65 up
// to netherite 407/592/555/481) and keeps addon armor comparable.
inline int armorScore(const ArmorStats& stats) {
    const int tierScore = stats.tier > 0 ? stats.tier * 10000
                                         : std::clamp(stats.maxDamage, 0, 9999);
    int condition = 0;
    if (stats.maxDamage > 0) {
        const int remaining = std::clamp(stats.maxDamage - stats.damage, 0, stats.maxDamage);
        condition = static_cast<int>(100.0f * static_cast<float>(remaining) /
                                     static_cast<float>(stats.maxDamage));
    }
    return tierScore + condition;
}

// One scanned slot. `valid` is false for entries that were never filled, so
// the parallel stack-pointer array can be walked with the same index.
struct Candidate {
    ArmorType type = ArmorType::None;
    int score = 0;
    bool valid = false;
};

struct TypeSummary {
    int best = -1;  // index of the strongest candidate of the type, -1 when none
    int count = 0;  // how many candidates of the type exist
};

struct Selection {
    std::array<TypeSummary, ArmorTypeCount> types{};
};

// The strongest candidate of each armor type. The first of equally strong
// pieces wins, so the choice is stable across rescans while items sit still.
inline Selection selectBest(const Candidate* candidates, std::size_t count) {
    Selection selection;
    if (!candidates) return selection;
    for (std::size_t i = 0; i < count; ++i) {
        const Candidate& candidate = candidates[i];
        if (!candidate.valid || candidate.type == ArmorType::None) continue;
        const auto index = static_cast<std::size_t>(candidate.type) - 1;
        if (index >= ArmorTypeCount) continue;
        TypeSummary& summary = selection.types[index];
        ++summary.count;
        if (summary.best < 0 || candidate.score > candidates[summary.best].score) {
            summary.best = static_cast<int>(i);
        }
    }
    return selection;
}

struct FrameStyle {
    float thickness = 1.0f;  // bar thickness in game UI units
    float padding = 1.0f;    // gap between the icon and the frame
};

struct FrameRect {
    float x = 0.0f;
    float y = 0.0f;
    float w = 0.0f;
    float h = 0.0f;
};

// The four bars of a square frame around the icon rectangle
// (iconX, iconY, iconSize x iconSize): top, bottom, left, right. The bars
// touch at the corners without overlapping, so the frame never doubles its
// own alpha at a corner. Inputs are clamped, so a stray zero/negative size
// cannot produce degenerate rectangles.
inline std::array<FrameRect, 4> frameRects(float iconX, float iconY, float iconSize, const FrameStyle& style) {
    std::array<FrameRect, 4> rects{};
    const float size = std::max(1.0f, iconSize);
    const float thickness = std::max(0.25f, style.thickness);
    const float padding = std::max(0.0f, style.padding);
    const float left = iconX - padding - thickness;
    const float top = iconY - padding - thickness;
    const float right = iconX + size + padding + thickness;
    const float bottom = iconY + size + padding + thickness;
    const float width = right - left;
    const float height = bottom - top;
    const float edgeHeight = std::max(0.0f, height - 2.0f * thickness);
    rects[0] = FrameRect{left, top, width, thickness};                         // top
    rects[1] = FrameRect{left, bottom - thickness, width, thickness};          // bottom
    rects[2] = FrameRect{left, top + thickness, thickness, edgeHeight};        // left
    rects[3] = FrameRect{right - thickness, top + thickness, thickness, edgeHeight}; // right
    return rects;
}

} // namespace bedrocktools::bestarmor
