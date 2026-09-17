#pragma once

#include "../Module.hpp"
#include "cheststealer.hpp"

#include <chrono>
#include <cstdint>
#include <string>

namespace bedrocktools::events {
struct ScreenStateEvent;
}

// Equips the best armor pieces that are lying in the player's own inventory.
//
// Armor is the one inventory action that needs a screen to be legitimate: while
// the player's own inventory screen is open, the game binds the four armor slots
// and the inventory in one screen, so a piece can move from a backpack slot into
// the slot it belongs in through the game's own quick-move - the same call a
// shift-click (or the Move button) makes:
//
//     ContainerScreenController::_handleAutoPlace(amount, collection, slot)
//
// The game merges the stack, picks the destination, animates the flying icon and
// sends the matching inventory transaction to the server. Nothing is built by
// hand, so nothing can desync the inventory and no packet is invented.
//
// The player's own inventory screen is the only screen the module acts on. A
// chest, barrel or furnace screen binds the player's inventory as well, but a
// quick-move there means "put it into the container" - depositing armor is never
// what an auto-equipping module may do - and those screens do not bind the armor
// slots at all. ChestStealer is the module for them, and the two are meant to be
// used together: it takes what a container holds, this one puts the best of it
// on.
//
// While the screen is open, the module looks at the inventory every few hundred
// milliseconds (the Delay setting) and equips at most one piece per step, always
// the strongest piece of the four slots that beats the piece worn in the same
// slot. Armor is compared exactly like ChestStealer compares it - material rank
// first (leather ... netherite, an addon's own set ranking above them), then the
// total durability, then the durability that is left - so both modules agree on
// what a better piece is. Enchantments are not part of the comparison, so a
// plain diamond piece beats an enchanted leather one.
//
// A piece gets onto the player in one of two ways:
//
//   * the armor slot is empty: the piece itself is quick-moved out of the
//     inventory, and the game puts it into the free slot it belongs to;
//   * the armor slot holds a piece this module can measure and that the new
//     piece beats: the worn piece is quick-moved off first (ArmorSlot and the
//     armor collection index are the same 0-3), and the step after that puts the
//     new piece into the now free slot. That is the same two-part swap a player
//     performs by hand, and it is what makes upgrading possible at all - a
//     quick-move never replaces an occupied armor slot.
//
// A worn elytra is left alone while "Keep Elytra" is on (the default): the
// module has no armor strength for an elytra and does not throw one away for a
// chestplate the player may not want. Turn the setting off and a chestplate
// replaces it like any worn piece. Armor the module cannot measure (a carved
// pumpkin on the head, an addon item that does not end in one of the four armor
// names) is never taken off.
//
// If a move does not land - a build whose quick-move does not reach the armor
// slots, a server that rejects the transaction - the module stops for that
// screen after a few attempts instead of moving the same stack over and over,
// and picks the work up again the next time the inventory screen is opened.
class AutoArmorModule final : public Module {
public:
    AutoArmorModule();
    ~AutoArmorModule() override;

    void onInit() override;
    void onDisable() override;
    void loadConfig(const nlohmann::json& json) override;
    void saveConfig(nlohmann::json& json) override;

private:
    using Clock = std::chrono::steady_clock;
    using TimePoint = Clock::time_point;

    // One armor piece in the player's inventory that beats the piece worn in its
    // slot, together with the move that puts it on.
    struct Candidate {
        // Equip moves the piece out of the inventory into an empty armor slot;
        // Unequip moves the worn, weaker piece back into the inventory so the
        // step after it can equip.
        enum class Kind {
            Equip,
            Unequip,
        };

        Kind kind = Kind::Equip;
        cheststealer::ArmorSlot slot = cheststealer::ArmorSlot::None;
        cheststealer::ArmorScore score;
        std::string collection; // "hotbar_items", "inventory_items" or "armor_items"
        int index = -1;         // slot inside that collection
    };

    // What the player wears: the pieces that can be measured, and which of the
    // four slots hold anything at all.
    struct WornArmor {
        cheststealer::ArmorSet scored;
        bool occupied[cheststealer::kArmorSlotCount]{};
        bool elytra = false;
    };

    void onScreenState(const bedrocktools::events::ScreenStateEvent& event);
    void onUpdate();
    void step();

    WornArmor readWornArmor(void* player) const;

    // The strongest piece the inventory holds that is worth putting on, with the
    // move that does it. A pure read; nothing moves until step() asks for it.
    bool findCandidate(void* player, const WornArmor& worn, Candidate& candidate) const;

    void resetProgressGuard();
    void endSession();

    int clampedDelayMs() const;

    // --- Settings -----------------------------------------------------------

    // Pause between two moves, in milliseconds. A swap takes two moves, so this
    // is also how fast a full set goes on; 250 ms keeps a move per server round
    // trip at the default and is gentle on rate-limited servers.
    int m_delayMs = 250;
    // Look at the hotbar as well as the inventory grid. On a phone the hotbar is
    // part of the inventory screen, and a piece the player just picked up often
    // sits there.
    bool m_includeHotbar = true;
    // Take a weaker worn piece off to make room for a better one. Turn it off to
    // only ever fill empty armor slots and never touch what the player wears.
    bool m_swapWorn = true;
    // Never replace a worn elytra with a chestplate.
    bool m_keepElytra = true;

    // --- Session state ------------------------------------------------------

    // The player's inventory screen is open and its controller is known.
    bool m_active = false;
    // ... and that screen really is the inventory one, which is what makes the
    // quick-move equip instead of deposit.
    bool m_inventoryScreen = false;
    // The quick-move did not land too often for this screen; stay quiet until it
    // is closed and opened again.
    bool m_stopped = false;
    void* m_controller = nullptr;
    TimePoint m_nextStepAt{};

    // The move that was issued last, and how often it was the same move again
    // with the armor slot it was meant to change unchanged. That is the one
    // failure this module has to notice: the stack moved somewhere else, or did
    // not move at all.
    bool m_hasIssued = false;
    Candidate::Kind m_issuedKind = Candidate::Kind::Equip;
    cheststealer::ArmorSlot m_issuedSlot = cheststealer::ArmorSlot::None;
    std::string m_issuedCollection;
    int m_issuedIndex = -1;
    bool m_issuedWornPresent = false;
    bool m_issuedWornKnown = false;
    cheststealer::ArmorScore m_issuedWornScore;
    int m_issuedRepeats = 0;
    int m_swaps = 0;
};
