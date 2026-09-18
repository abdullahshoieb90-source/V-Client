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

// Keeps a totem of undying in the player's offhand while the player's own
// inventory screen is open - the slot a totem works from, filled with the same
// move AutoArmor equips armor with.
//
// What gets done, in order of what the offhand holds:
//
//   * nothing: the freshest totem the inventory carries goes in. This is the
//     case that matters: a totem is used up when it saves the player, and the
//     offhand is left empty.
//   * a totem that has taken damage: if the inventory carries a totem with
//     less of it, the worn one comes off and the fresher one goes in - the
//     same two-move swap AutoArmor makes for armor. A pristine totem is left
//     alone, even while the inventory is full of more totems.
//   * any other item (a shield, arrows, a map): left alone and reported, unless
//     "Clear Offhand" is on, which moves that item into the inventory to make
//     room for the totem.
//
// The move it makes is the one AutoArmor makes: the game's own quick-move,
//
//     ContainerScreenController::_handleAutoPlace(amount, collection, index)
//
// called on an inventory slot the screen just reported to hold that exact
// totem, and on the offhand's own slot for a take-off. The game decides where
// a quick-moved item lands: for the totem that is the offhand on a build that
// routes offhand-usable items there, and the module checks that it did. When
// the totem moves but the offhand does not take it, the module says so plainly
// and stops for that screen instead of shuffling the inventory - nothing else
// is ever called. The screen's cursor calls are not used: they crashed the
// game on a device and that route was removed from AutoArmor.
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
// Which item is a totem is decided by its identifier: the identifier is
// searched for the word "totem", the same test the Totem Counter makes, so an
// item the game spells "totem_of_undying" is recognized just as well. When a
// build does not let the module read identifiers at all, nothing can be told
// apart - unlike AutoArmor there is no class-name fallback, because the
// wearable class covers every armor piece - so the module does nothing and
// says so, and the status line lists what it can see.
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

    // What the player holds in the offhand - the only worn slot the module
    // looks at.
    struct Offhand {
        bool occupied = false;
        // The totem of undying itself, by its identifier.
        bool totem = false;
        std::string name;
        // Damage the worn totem has taken; 0 for a pristine one.
        int damage = 0;
    };

    // One move worth making.
    struct Candidate {
        // Equip moves a totem from the inventory into the offhand; Clear takes
        // what the offhand holds off, so the step after it can put a totem
        // there.
        enum class Action {
            Equip,
            Clear,
        };

        Action action = Action::Equip;
        // The item's identifier as the game spells it.
        std::string name;
        // Index into the player's 36-stack inventory container (0-8 hotbar,
        // 9-35 grid); the same index inside the inventory collection.
        int stackIndex = -1;
        // The totem's damage, so the log can say which one is going in.
        int damage = 0;
    };

    // Why no move is due. What is not a failure says so on the status line,
    // because "the module is on and nothing happens" needs a reason.
    enum class NoMove {
        Done,            // the desired state: a fresh totem in the offhand, or
                         // nothing to do because the module is told not to.
        NoFreeSlot,      // taking the offhand item off needs a free stack to
                         // land in.
        NoBetter,        // the worn totem is as fresh as the freshest carried.
        NoTotem,         // the inventory holds no totem.
        NoNames,         // identifiers unreadable: a totem cannot be found.
        OffhandOccupied, // the offhand holds something else, left untouched.
    };

    // A cheap fingerprint of everything a move changes: the player's 36
    // inventory stacks and the four armor slots. Two identical fingerprints in
    // a row mean the game has settled - AutoArmor's moves included, so the two
    // modules never land on top of each other. (The offhand is not part of it:
    // it is read straight from the player and is what a move is judged by.)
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
            Equip, // quick-move a totem out of the inventory
            Clear, // quick-move whatever the offhand holds into the inventory
        };

        Kind kind = Kind::None;
        std::string name; // identifier the move is about
        int stackIndex = -1;
        // What the state was when the move was issued, so the step after it can
        // tell whether it changed anything.
        Snapshot before;
        // The armor fingerprint before the move (used by the settle check).
        std::uint64_t armorBefore = 0;
    };

    void onScreenState(const bedrocktools::events::ScreenStateEvent& event);
    void onSlotSelected(const bedrocktools::events::ContainerSlotSelectedEvent& event);
    void onUpdate();
    void step();

    // Reads the offhand; no game call beyond the read-only ones the HUD modules
    // already make.
    Offhand readOffhand(void* player) const;
    // Fingerprints the player's inventory and armor slots.
    Snapshot takeSnapshot(void* player) const;

    // The move that is due right now, or the reason none is. Reads only.
    bool findCandidate(const Offhand& offhand, void* player, Candidate& candidate, NoMove& reason) const;
    // A swap needs a place for the taken-off item to land.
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

    // The offhand's own slot of the screen, for a take-off. The name the game
    // gives that collection is not fixed, so the candidates are asked of the
    // screen and only the one that reports the offhand's item is used.
    bool locateOffhandInScreen(const Offhand& offhand, std::string& collection, int& index) const;

    // Did the move issued last change what it was meant to change?
    void judgeLastMove(const Offhand& offhand, void* player, const Snapshot& snapshot);

    void issueEquip(const Candidate& candidate, void* player, const Snapshot& before);
    void issueClear(const Offhand& offhand, const Candidate& candidate, const Snapshot& before);

    void logInventoryDigest(void* player);
    // A short "what the module can actually read right now" line: the distinct
    // identifiers of the filled inventory slots, so a build whose names differ
    // from the expected ones can be read off the screen instead of guessed at.
    std::string describeInventory(void* player) const;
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
    // Move whatever else the offhand holds into the inventory to make room for
    // a totem (off by default: the item there is the player's).
    bool m_clearOffhand = false;
    // Write the module's decisions to logcat and to the on-screen status line.
    bool m_debugLog = true;

    // --- Session state ------------------------------------------------------

    bool m_active = false;
    // The screen is the player's own inventory screen (the only one acted on).
    bool m_inventoryScreen = false;
    // The armor collection of the screen was found - the module's proof that
    // this screen is the player's own and not a chest.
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
