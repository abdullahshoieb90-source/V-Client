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

// Keeps a totem of undying in the chest armor slot, while the player's own
// inventory screen is open - the same screen and the same move AutoArmor uses,
// with the totem rules that make it worth having on its own.
//
// What gets done, in order of what the chest slot holds:
//
//   * a totem in the chest slot: if it has taken damage and the inventory
//     carries a totem with less of it, the worn one comes off and the fresher
//     one goes on - the same two-move swap AutoArmor makes for armor, and the
//     only situation where a worn piece is ever replaced. A pristine totem is
//     left alone, even while the inventory is full of more totems.
//   * an empty chest slot: the freshest totem the inventory holds is put on.
//   * a plain chestplate: a totem goes over it, because in a fight the totem
//     is the stronger of the two - off by default behavior, see
//     "Replace Chestplate". The chestplate comes off first, the way a worn
//     piece always does.
//   * an elytra: never touched. A totem is not worth the wings, and there is
//     no setting to change that.
//
// The move it makes is the one AutoArmor makes: the game's own quick-move,
//
//     ContainerScreenController::_handleAutoPlace(amount, collection, index)
//
// called on a slot of a collection the screen just reported to hold that exact
// totem, and on the chest's armor slot for the take-off. A quick-move never
// replaces an occupied armor slot (the armor container answers "no" to
// _canSet for a filled one), so a swap is two moves, and the piece that comes
// off needs a free inventory stack to land on. Nothing else is ever called -
// the screen's cursor calls are not, because the pair a tap makes does not
// share one argument list with the quick-move and calling them that way
// crashed the game on a device.
//
// When it acts, and when it does not:
//
//   * The module never calls into the game from an event. Opening, closing and
//     tapping a screen only record state.
//   * A move is issued only after the game's inventory has been unchanged for a
//     whole step, so a move never lands on top of another one (AutoArmor's
//     moves included) or on top of something the player just did.
//   * No move is issued for a moment after the screen opens and for a moment
//     after the player taps a slot.
//   * A move that does not land is retried a few times, then the module stops
//     and says so for that screen instead of looping.
//
// Everything is verified from the game's own state: an equip is done when the
// totem left the stack it was in, an unequip when the chest slot is no longer
// occupied by that piece. When a build does not let the module read item
// identifiers, a totem cannot be told from any other item, so the module does
// nothing at all and says so - unlike AutoArmor, it has no class-name
// fallback, because the wearable class covers every armor piece, not just the
// totem.
//
// Only totems in the player's inventory grid and hotbar take part; which
// collection of the screen holds a totem is asked of the screen itself, the
// way AutoArmor does it. The offhand is not reached: it is a container of its
// own and is where the player keeps a totem to use by hand.
//
// What happens is written to logcat under the "AutoTotem" tag and, while
// "Debug Log" is on, drawn as a two-line status under the mod menu's HUD
// overlay - just below AutoArmor's own two lines, so the two can run side by
// side without overwriting each other.
class AutoTotemModule final : public Module {
public:
    AutoTotemModule();
    ~AutoTotemModule() override;

    void onInit() override;
    void onDisable() override;
    void loadConfig(const nlohmann::json& json) override;
    void saveConfig(nlohmann::json& json) override;

private:
    using Clock = std::chrono::steady_clock;
    using TimePoint = Clock::time_point;

    // What the player wears in the chest armor slot - the only slot the module
    // ever looks at.
    struct WornChest {
        bool occupied = false;
        // The totem of undying itself, by its identifier.
        bool totem = false;
        // Elytra: never replaced by a totem.
        bool elytra = false;
        std::string name;
        // Damage the worn piece has taken; 0 for a pristine totem.
        int damage = 0;
    };

    // One move worth making.
    struct Candidate {
        // Equip moves the totem into the chest slot; Unequip takes the worn
        // piece off so the step after it can.
        enum class Action {
            Equip,
            Unequip,
        };

        Action action = Action::Equip;
        // "totem" for an equip, the worn piece's identifier for an unequip.
        std::string name;
        // Index into the player's 36-stack inventory container (0-8 hotbar,
        // 9-35 grid); the same index inside the inventory collection.
        int stackIndex = -1;
        // The totem's damage, so the log can say which one is going on.
        int damage = 0;
    };

    // Why no move is due. What is not a failure says so on the status line,
    // because "the module is on and nothing happens" needs a reason.
    enum class NoMove {
        Done,       // the desired state: a pristine totem worn, or nothing to
                    // do because the module is told not to.
        NoFreeSlot, // a swap needs a free inventory stack for the worn piece.
        NoBetter,   // the worn totem is as fresh as the freshest one carried.
        NoTotem,    // the inventory holds no totem.
        Elytra,     // the chest slot holds an elytra, which is never touched.
        NoNames,    // identifiers unreadable: a totem cannot be recognized.
        // The chest slot holds something the module cannot identify, and a
        // piece it cannot measure is never taken off.
        WornUnmeasurable,
    };

    // A cheap fingerprint of everything a move changes: the player's 36
    // inventory stacks and the four armor slots. Two identical fingerprints in
    // a row mean the game has settled - AutoArmor's moves included, so the two
    // modules never land on top of each other.
    struct Snapshot {
        std::uint64_t inventory = 0;
        std::uint64_t armor = 0;
        bool valid = false;

        bool sameAs(const Snapshot& other) const {
            return valid && other.valid && inventory == other.inventory && armor == other.armor;
        }
    };

    // The move that was issued last, kept until the step after it can tell
    // whether it landed.
    struct IssuedMove {
        enum class Kind {
            None,
            Equip,   // quick-move the totem out of the inventory
            Unequip, // quick-move the worn piece out of the chest slot
        };

        Kind kind = Kind::None;
        std::string name; // identifier the move is about
        int stackIndex = -1;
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

    // Reads the chest armor slot; no game call beyond the read-only ones the
    // HUD modules already make.
    WornChest readWornChest(void* player) const;
    // Fingerprints the player's inventory and armor slots.
    Snapshot takeSnapshot(void* player) const;

    // The move that is due right now, or the reason none is. Reads only.
    bool findCandidate(const WornChest& worn, void* player, Candidate& candidate, NoMove& reason) const;
    // A swap needs a place for the worn piece to land.
    bool hasFreeSlot(void* player) const;

    // Which collection of the screen holds the inventory stack `stackIndex`,
    // and at which index inside it - asked of the screen itself, and only
    // accepted when the screen reports the totem the module is about to move
    // there. The same guard AutoArmor uses for its quick-move calls.
    //
    // `hotbar` is set when the totem had to be looked up in the hotbar's own
    // collection, which the game's quick-move may not support at all.
    bool locateInScreen(void* player, int stackIndex, const std::string& name,
                        std::string& collection, int& index, bool& hotbar) const;

    // Did the move issued last change what it was meant to change?
    void judgeLastMove(const WornChest& worn, void* player, const Snapshot& snapshot);

    void issueEquip(const Candidate& candidate, void* player, const Snapshot& before);
    void issueUnequip(const Candidate& candidate, const Snapshot& before);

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
    // Take a damaged worn totem off to make room for a fresher one.
    bool m_swapWornTotem = true;
    // Put a totem over a plain chestplate, not just into an empty slot.
    bool m_replaceChestplate = true;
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
    // The "identifiers unreadable" explanation was already drawn/logged for
    // this screen.
    bool m_namesNoticed = false;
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
