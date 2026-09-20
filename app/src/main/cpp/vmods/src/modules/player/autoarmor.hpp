#pragma once

#include "../Module.hpp"
#include "cheststealer.hpp"

#include <chrono>
#include <cstdint>
#include <string>

namespace bedrocktools::events {
struct ScreenStateEvent;
struct ContainerSlotSelectedEvent;
}

// Equips the best armor the player carries, while the player's own inventory
// screen is open.
//
// The move it makes is the one a shift-click makes: the game's own quick-move,
//
//     ContainerScreenController::_handleAutoPlace(amount, collection, index)
//
// resolved from the launcher's signature table and called on a slot of the
// player's inventory collection. The game itself decides where a wearable item
// goes, merges the stack, runs the container's validation and sends the matching
// inventory transaction. This is the same call ChestStealer ships with, so it is
// the one mechanism in this module that is known to work on a device.
//
// Nothing else is ever called. An earlier build tried the screen's cursor calls
// (_handleTakeHalf/_handlePlaceAll, the pair a tap makes) as a second route and
// located them in the running game by scanning for the entry that calls the
// quick-move; those two do not share one argument list, so calling them that way
// crashed the game the moment the route was used. The cursor route is gone.
//
// What gets picked: the strongest piece of the four armor slots that beats what
// the player wears in the same slot, compared the way ChestStealer compares
// armor (material rank, then total durability, then the durability left). A worn
// piece that a candidate beats is taken off first with the same quick-move - a
// quick-move never replaces an occupied armor slot, since the armor container
// answers "no" to _canSet for a filled one - so a swap is two moves, and the
// piece that comes off needs a free inventory stack to land on. A worn elytra is
// kept unless "Keep Elytra" is off; a piece the module cannot measure is never
// taken off; "Swap Worn Armor" off means only empty slots are ever filled.
//
// Once no piece beats what is worn anymore, the "Drop Leftover Armor" rule
// takes over, if it is on: every piece in the inventory - hotbar included -
// that is not one of the four worn slots, or that does not beat the piece worn
// in its slot, is dropped, one piece per move, through the game's own drop
// handler (the one the inventory screen's drop button runs), which takes the
// stack out of the slot for the ground and sends the matching inventory
// request to the server. What never gets dropped: the elytra and everything
// the module cannot measure (an unreadable identifier, a worn piece it cannot
// score, a slot the equip rule would still fill), so a piece the module cannot
// compare is never lost. A build that does not expose the drop handler at all
// is told so once per screen on the HUD and in the log, and keeps equipping
// exactly as before.
//
// When it acts, and when it does not:
//
//   * The module never calls into the game from an event. Opening, closing and
//     tapping a screen only record state - the game's own click and teardown
//     paths are never re-entered.
//   * A screen is acted on only once the screen itself says it is the player's
//     own inventory: the armor collection bound or the screen's class recognized,
//     and no container of its own. A storage screen binds the player's side too,
//     and there the same quick-move means "put it into the container", so the
//     armor would go into the chest; the check runs before every move, not just
//     at the start of a session, so a tap inside a chest screen cannot turn that
//     screen into one the module acts on.
//   * A move is issued only after the game's inventory has been unchanged for a
//     whole step (twice the delay), so a move never lands on top of another one
//     or on top of something the player just did.
//   * No move is issued for a moment after the screen opens (it is still
//     building itself) and for a moment after the player taps a slot (they are
//     moving something by hand).
//   * A move that does not land is retried a few times, then the module stops
//     and says so for that screen instead of looping.
//
// Everything is verified from the game's own state: an equip is done when the
// piece left the stack it was in, an unequip when the armor slot is no longer
// occupied by that piece. If a build does not let the module read item
// identifiers at all, it fills empty armor slots only and says so.
//
// Only pieces in the player's inventory grid are moved. The hotbar is a
// collection of its own and the game's quick-move does not take it here - a call
// on it took the game down on a device - so a piece in the hotbar is reported to
// the player (one line on the HUD, one in the log) instead of being moved, and
// the module goes on equipping what the inventory itself holds.
//
// What happens is written to logcat under the "AutoArmor" tag and, while "Debug
// Log" is on, drawn as a two-line status under the mod menu's HUD overlay, so a
// build that behaves differently can be diagnosed from what it says.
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
        // Equip moves the piece into its armor slot; Unequip takes the weaker
        // worn piece off so the step after it can.
        enum class Action {
            Equip,
            Unequip,
        };

        Action action = Action::Equip;
        cheststealer::ArmorSlot slot = cheststealer::ArmorSlot::None;
        cheststealer::ArmorScore score;
        // The base identifier of the piece (empty when this build does not let
        // the module read identifiers).
        std::string name;
        // The identifier of the piece worn in that slot when the candidate is an
        // unequip, so the screen can be asked whether it still shows it there.
        std::string wornName;
        // Index into the player's 36-stack inventory container (0-8 hotbar,
        // 9-35 grid); the same index inside the inventory collection.
        int stackIndex = -1;
        // For the identifier-less mode: the piece is wearable but the armor slot
        // it belongs in could not be read, so the game chooses the slot.
        bool slotUnknown = false;
    };

    // What the player wears, and what the inventory holds.
    struct WornArmor {
        cheststealer::ArmorSet scored;
        std::string names[cheststealer::kArmorSlotCount];
        bool occupied[cheststealer::kArmorSlotCount]{};
        bool elytra = false;
        // How many of the four slots hold a piece the module can measure.
        int measuredCount = 0;
    };

    // A cheap fingerprint of everything a move changes: the player's 36
    // inventory stacks and the four armor slots. Two identical fingerprints in a
    // row mean the game has settled.
    struct Snapshot {
        std::uint64_t inventory = 0;
        std::uint64_t armor = 0;
        bool valid = false;

        bool sameAs(const Snapshot& other) const {
            return valid && other.valid && inventory == other.inventory && armor == other.armor;
        }
    };

    // One piece that did not win its slot and is worth dropping.
    struct DropTarget {
        // Index into the player's 36-stack inventory container (0-8 hotbar,
        // 9-35 grid).
        int stackIndex = -1;
        // The armor slot the piece belongs to.
        cheststealer::ArmorSlot slot = cheststealer::ArmorSlot::None;
        // The base identifier of the piece, so the screen can be asked to show
        // it where the module thinks it is, and the landing can be judged.
        std::string name;
    };

    // The move that was issued last, kept until the step after it can tell
    // whether it landed.
    struct IssuedMove {
        enum class Kind {
            None,
            Equip,   // quick-move a piece out of the inventory
            Unequip, // quick-move the worn piece out of its armor slot
            Drop,    // the game's own drop: the piece leaves the slot for good
        };

        Kind kind = Kind::None;
        cheststealer::ArmorSlot slot = cheststealer::ArmorSlot::None;
        std::string name; // identifier of the piece the move is about
        int stackIndex = -1;
        // The collection and index the move was made on, so the verdict can tell
        // which one it was (the hotbar's own collection is reported to the player
        // instead of being retried).
        std::string collection;
        int index = -1;
        // What the state was when the move was issued, so the step after it can
        // tell whether it changed anything.
        Snapshot before;
        // The armor fingerprint before the move, to tell "worn" from "the game
        // sent the piece somewhere else".
        std::uint64_t armorBefore = 0;
    };

    void onScreenState(const bedrocktools::events::ScreenStateEvent& event);
    void onSlotSelected(const bedrocktools::events::ContainerSlotSelectedEvent& event);
    void onUpdate();
    void step();

    // Reads the worn armor; no game call beyond the read-only ones the HUD
    // modules already make.
    WornArmor readWornArmor(void* player) const;
    // Fingerprints the player's inventory and armor slots.
    Snapshot takeSnapshot(void* player) const;
    // The strongest piece the inventory holds that is worth a move. Reads only.
    bool findCandidate(const WornArmor& worn, void* player, Candidate& candidate) const;

    // A piece the equip rule finished with: not one of the four worn slots, or
    // no stronger than the piece worn in its slot - the first one of those the
    // inventory holds, reads only. Never answers with a piece the module
    // cannot measure or compare (see the class comment).
    bool findDropTarget(const WornArmor& worn, void* player, DropTarget& target) const;

    // Does the player's hotbar hold a wearable piece? What is in the hotbar
    // cannot be moved by the module (see the class comment), so this is what
    // turns "nothing to equip" into an instruction the player can act on.
    bool hotbarHoldsArmor(void* player) const;

    // Which index of the screen's own inventory collection holds the inventory
    // stack `stackIndex` - asked of the screen itself, and only accepted when
    // the screen reports the piece the module is about to move there. This is
    // what keeps the quick-move call safe: the game's auto-place dereferences
    // its slot lookup without a null check and resolves the collection through a
    // map of the collections the screen registered, so it is only ever called on
    // a collection and index that were just read back successfully.
    //
    // The collection is always `inventory_items`, the one the screen registers
    // for the quick-move; the hotbar's own collection is never offered (a call on
    // it took the game down on a device), so a stack of the hotbar has no
    // location here at all and is reported to the player instead of moved.
    bool locateInScreen(int stackIndex, const std::string& name, std::string& collection, int& index) const;

    // Is the screen still the player's own inventory screen - recognized by the
    // same two signals the session was accepted on, and holding no container of
    // its own? Asked again right before a move: the move is the only step here
    // the game cannot undo, and on any other screen the same quick-move means
    // "put it into the container".
    bool screenTakesMoves() const;

    // Did the move issued last change what it was meant to change? False when it
    // did not and the module has to try again or give up on the screen.
    void judgeLastMove(const WornArmor& worn, void* player, const Snapshot& snapshot);

    void issueEquip(const Candidate& candidate, const Snapshot& before);
    void issueUnequip(const Candidate& candidate, const Snapshot& before);
    void issueDrop(const DropTarget& target, const Snapshot& before);

    void logInventoryDigest(void* player);
    void endSession();

    void reschedule();
    void setStatus(const std::string& state, const std::string& action);
    void refreshStatus();
    int clampedDelayMs() const;
    void debug(const char* format, ...) const __attribute__((format(printf, 2, 3)));

    // --- Settings -----------------------------------------------------------

    // Pause between two moves, in milliseconds. A swap is two moves.
    int m_delayMs = 250;
    // Take a weaker worn piece off to make room for a better one.
    bool m_swapWorn = true;
    // Never replace a worn elytra with a chestplate.
    bool m_keepElytra = true;
    // Drop the leftover armor the equip rule finished with, through the
    // game's own drop handler. Off keeps the old behavior: everything stays
    // where the equipping left it.
    bool m_dropLeftoverArmor = true;
    // Write the module's decisions to logcat and to the on-screen status line.
    bool m_debugLog = true;

    // --- Session state ------------------------------------------------------

    bool m_active = false;
    // The screen is the player's own inventory screen (the only one acted on).
    bool m_inventoryScreen = false;
    // The armor collection of the screen was found.
    bool m_armorBound = false;
    // Moves did not land; stay quiet until the screen is closed and opened
    // again.
    bool m_stopped = false;
    // This build does not let the module read item identifiers.
    bool m_namesUnreadable = false;
    bool m_digestLogged = false;
    // The "move it out of the hotbar" instruction was logged for this screen.
    bool m_hotbarNoticed = false;
    // The "no drop in this build" notice was logged for this screen.
    bool m_dropNoticed = false;
    void* m_controller = nullptr;

    TimePoint m_nextStepAt{};
    // When the module started waiting because the screen kept reporting slot
    // selections, and when the inventory kept changing without settling.
    TimePoint m_touchBlockedSince{};
    int m_settleWaits = 0;
    bool m_settleWarned = false;
    bool m_touchWarned = false;
    // No move before this: the screen needs a moment to build itself after it
    // opens, and the player needs a moment to stop moving things by hand.
    TimePoint m_openSettleUntil{};
    TimePoint m_lastTouchAt{};

    Snapshot m_snapshot;
    IssuedMove m_issued;
    // The same move failing again and again, and how often.
    std::string m_failedKey;
    int m_repeats = 0;
    int m_moves = 0;

    // --- Status line --------------------------------------------------------

    std::string m_statusState;
    std::string m_statusAction;
    TimePoint m_statusUntil{};
    bool m_statusSubmitted = false;
};
