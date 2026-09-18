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
// the slot it belongs in through the calls the screen's own buttons are bound to
// - the same ones a player uses by hand:
//
//     _handleTakeHalf(collection, index)             picks a stack up onto the
//                                                    player's cursor (half of an
//                                                    armor piece is the whole
//                                                    piece - armor never stacks)
//     _handlePlaceAll(collection, index)             puts the cursor stack into
//                                                    that slot
//     _handleAutoPlace(amount, collection, index)    quick-moves a stack, the
//                                                    call a shift-click makes
//
// The game then merges, validates and animates the move and sends the matching
// inventory transaction to the server. Nothing is built by hand, so nothing can
// desync the inventory and no packet is invented.
//
// A piece gets onto the player in one of two ways:
//
//   * the armor slot is empty: the piece is picked up from the inventory
//     (hotbar_items / inventory_items) and placed into the armor slot
//     (armor_items), one move each;
//   * the armor slot holds a piece this module can measure and that the new
//     piece beats: the worn piece is quick-moved off first (ArmorSlot and the
//     armor collection index are the same 0-3), and the two moves above follow.
//
// That is the same three-part swap a player performs by hand, and it is the
// route the shipped implementations of this module use: a quick-move on its own
// does not reliably reach an armor slot, while placing the cursor stack into the
// armor collection always goes through the armor container's own validation
// (only the piece that belongs into that slot is accepted, and only into a free
// one).
//
// All three calls above are made with the argument shape the game's own UI uses
// for them, and through call sites that stay valid across game versions: the two
// cursor calls are the plain (collection, index) pair every version of the class
// has, and the quick-move is resolved from the launcher's signature table, which
// is checked before it is used (an unresolved function is never called, it only
// ends the session).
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
// milliseconds (the Delay setting) and equips one piece at a time, always the
// strongest piece of the four slots that beats the piece worn in the same slot.
// Armor is compared exactly like ChestStealer compares it - material rank first
// (leather ... netherite, an addon's own set ranking above them), then the total
// durability, then the durability that is left - so both modules agree on what a
// better piece is. Enchantments are not part of the comparison, so a plain
// diamond piece beats an enchanted leather one.
//
// A worn elytra is left alone while "Keep Elytra" is on (the default): the
// module has no armor strength for an elytra and does not throw one away for a
// chestplate the player may not want. Turn the setting off and a chestplate
// replaces it like any worn piece. Armor the module cannot measure (a carved
// pumpkin on the head, an addon item that does not end in one of the four armor
// names) is never taken off. "Swap Worn Armor" (on by default) turns the
// take-off step off entirely, so only empty armor slots are ever filled, and
// "Include Hotbar" decides whether hotbar pieces take part.
//
// If a move does not land - the same move is chosen again with what it was meant
// to change unchanged - the module stops for that screen after a few attempts
// instead of moving the same stack over and over, and picks the work up again
// the next time the inventory screen is opened. Every decision is written to
// logcat under the "AutoArmor" tag (visible in the launcher's log overlay) while
// "Debug Log" is on, so a game build whose collections or slots moved can be
// diagnosed from the log.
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

    // One piece in the player's inventory that is worth a move.
    struct Candidate {
        // Equip picks the piece up and puts it into an empty armor slot;
        // Unequip takes the weaker worn piece off so the step after it can.
        enum class Action {
            Equip,
            Unequip,
        };

        Action action = Action::Equip;
        cheststealer::ArmorSlot slot = cheststealer::ArmorSlot::None;
        cheststealer::ArmorScore score;
        // The base identifier of the piece (for the log and for telling a piece
        // apart from another one of the same kind).
        std::string name;
        // Where the piece is: a collection of the inventory screen and an index
        // inside it, plus the same slot as an index into the player's 36-stack
        // inventory container (0-8 hotbar, 9-35 grid).
        std::string collection;
        int index = -1;
        int stackIndex = -1;
    };

    // What the player wears: the pieces that can be measured, and which of the
    // four slots hold anything at all.
    struct WornArmor {
        cheststealer::ArmorSet scored;
        bool occupied[cheststealer::kArmorSlotCount]{};
        bool elytra = false;
    };

    // The move that was issued last, kept until the step after it can tell
    // whether it landed.
    struct IssuedMove {
        enum class Kind {
            None,
            TakeToCursor,     // a stack picked up onto the cursor
            PlaceFromCursor,  // ... and put into the slot it was chosen for
            Unequip,          // worn piece quick-moved off
            AutoEquip,        // fallback: piece quick-moved out of the inventory
        };

        Kind kind = Kind::None;
        cheststealer::ArmorSlot slot = cheststealer::ArmorSlot::None;
        std::string collection;
        int index = -1;
        // The identifier of the piece the move is about, when it is known.
        std::string name;
        // Set when a stack was taken out of the player's inventory container.
        int stackIndex = -1;
        // Set when the move took the stack out of the armor slots instead.
        bool fromArmorSlot = false;
        // Set for a place: where the cursor stack was meant to go.
        bool armorDestination = true;
        int destinationStackIndex = -1;
        // The armor slot's state before the move, so "did it land?" is a
        // comparison and not a guess.
        bool wornOccupied = false;
        bool wornKnown = false;
        cheststealer::ArmorScore wornScore;
        // The strength of the piece the move is about (the cursor moves).
        cheststealer::ArmorScore expected;
    };

    // The piece that was picked up on the step before: it is on the player's
    // cursor and has to be put into the slot it was chosen for.
    struct CursorPlan {
        bool active = false;
        // Armor slot destination (the chestplate, helmet, ...) or an inventory
        // stack the piece is carried over to.
        bool toArmorSlot = true;
        cheststealer::ArmorSlot slot = cheststealer::ArmorSlot::None;
        std::string destinationCollection;
        int destinationIndex = -1;
        int destinationStackIndex = -1;
        // The strength of the piece on the cursor, so a placed piece can be
        // checked against it.
        cheststealer::ArmorScore expected;
        std::string name;
    };

    void onScreenState(const bedrocktools::events::ScreenStateEvent& event);
    void onUpdate();
    void step();

    WornArmor readWornArmor(void* player) const;

    // The strongest piece the inventory holds that is worth a move. Reads only;
    // nothing moves until step() asks for it.
    bool findCandidate(const WornArmor& worn, void* player, Candidate& candidate) const;

    // Did the move issued last change what it was meant to change? Remembers a
    // move that did not land, so issuing it again can be counted.
    void judgeLastMove(const WornArmor& worn, void* player);

    // Counts a move that is issued again after not landing; false when the same
    // move failed too often and the screen is given up.
    bool noteMoveAttempt(IssuedMove::Kind kind, const Candidate& candidate,
                         const std::string& collection, int index);

    void issueTake(const Candidate& candidate, bool fromArmorSlot, const CursorPlan& destination);
    void issuePlaceFromCursor();
    void issueUnequip(const Candidate& candidate, const WornArmor& worn);
    void issueAutoEquip(const Candidate& candidate, const WornArmor& worn);

    int freeInventorySlot(void* player) const;
    void endSession();

    void resetMove();
    void reschedule();

    int clampedDelayMs() const;

    // --- Settings -----------------------------------------------------------

    // Pause between two moves, in milliseconds. Up to three moves put one piece
    // on, so this is also how fast a full set goes on; 250 ms keeps a move per
    // server round trip at the default and is gentle on rate-limited servers.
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
    // Write the module's decisions to logcat (visible in the launcher's log
    // overlay under the "AutoArmor" tag). On by default: it is the only way to
    // tell where a game build differs.
    bool m_debugLog = true;

    // --- Session state ------------------------------------------------------

    // The player's inventory screen is open and its controller is known.
    bool m_active = false;
    // ... and that screen really is the inventory one, which is what makes a
    // move equip instead of deposit.
    bool m_inventoryScreen = false;
    // Moves did not land too often for this screen; stay quiet until it is
    // closed and opened again.
    bool m_stopped = false;
    void* m_controller = nullptr;
    TimePoint m_nextStepAt{};

    IssuedMove m_issued;
    // The move that did not land last, so a repeat of it can be counted.
    IssuedMove m_lastFailed;
    CursorPlan m_cursor;
    int m_repeats = 0;
    int m_moves = 0;
    // The piece the last log line was about, so a repeated look at an unchanged
    // inventory does not fill the log.
    std::string m_loggedCandidate;
};
