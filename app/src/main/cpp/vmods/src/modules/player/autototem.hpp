#pragma once

#include "../Module.hpp"
#include "cheststealer.hpp"

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace bedrocktools::events {
struct ScreenStateEvent;
struct ContainerSlotSelectedEvent;
}

namespace bedrocktools::autototem {

// The player's inventory container holds 36 stacks: the nine hotbar slots
// first, the 27-slot grid behind them. Shared with the module so the slots it
// reads and the slots it talks about are numbered the same way.
inline constexpr std::size_t kInventorySlots = 36;
inline constexpr std::size_t kHotbarSlots = 9;

} // namespace bedrocktools::autototem

// Keeps a totem of undying in the player's offhand while the player's own
// inventory screen is open - the slot a totem works from.
//
// What gets done, in order of what the offhand holds:
//
//   * nothing: the freshest totem the inventory carries goes in. This is the
//     case that matters: a totem is used up when it saves the player, and the
//     offhand is left empty.
//   * a totem that has taken damage: if the inventory carries a totem with
//     less of it, the worn one comes out and the fresher one goes in. A
//     pristine totem is left alone, even while the inventory is full of more
//     totems.
//   * any other item (a shield, arrows, a map): left alone and reported, unless
//     "Clear Offhand" is on, which moves that item into the inventory to make
//     room for the totem.
//
// The move is the tap a player makes, run through the game's own slot handlers:
//
//     ContainerScreenController::_onContainerSlotSelected(collection, index)
//     ContainerScreenController::_onContainerSlotPressed(collection, index)
//
// A tap runs both: the first records which slot the screen is working with (it
// is also the one the launcher hooks to see the player tap a slot), the second
// takes the slot's item up onto the screen's cursor. Only the first has a
// signature in the launcher's table; the second is found from it, because the
// two are declared back to back in the game's class and so sit back to back in
// its vtable - the entry right after the one holding the resolved address. The
// candidate is checked to be aligned code inside the game library before it is
// ever called, and if it does not hold up the module does nothing and says so.
//
// The two halves do not do the same thing once an item is on the cursor: the
// select half puts an item down, the press half takes one up. Running the whole
// pair on the offhand slot therefore put the totem down and picked it straight
// back up, which on a device looks exactly like the module grabbing the totem
// and never wearing it. The pick-up (which ends with the item on the cursor) is
// made with the pair; the put-down is made with the select half alone.
//
// Two more ways to put the item down are tried after it: the handlers the game's
// own class places items with (`_handlePlaceAll` / `_handlePlaceOne` /
// `_handleTakePlace`, which sit in the same vtable a fixed number of entries
// before the tap notification - see kPlaceOffsets in the .cpp), and the whole
// tap as the last thing. The slots are read back after every attempt and the way
// that worked is remembered, so a build whose class is laid out differently
// costs a step instead of a wrong move. Nothing below the entries that are slot
// handlers is ever called.
//
// "The totem is worn" is read from two places - what the player's offhand holds,
// and what the screen shows in the slot the totem was put into - so a build
// whose offhand stack read lags behind the screen does not turn a totem that
// went into the offhand into one that "did not move".
//
// The game's own quick-move (_handleAutoPlace, the call a shift-click makes) is
// *not* used for this: it picks the destination itself, and on this game it
// does not pick the offhand (a totem quick-moved from the inventory is routed
// to an inventory slot, which is what the first version of this module did).
// The screen cursor's own handlers are not called either - they crashed the
// game on a device and that route was removed from AutoArmor.
//
// Every tap is verified, and the sequence stops rather than guessing:
//
//   * A tap is only issued on a slot the screen has just reported: the totem's
//     own slot, holding that exact totem, for a pick-up; a slot the module can
//     see is empty for a put-down.
//   * After each tap the whole visible state - all 36 inventory stacks, the
//     offhand and the armor - is compared with what it was before the tap. A
//     pick-up has to have emptied exactly its own slot and changed nothing
//     else; a put-down has to have put the item exactly where it belongs. Any
//     other outcome stops the sequence with the change written out, so a build
//     whose screens behave differently is read off the log instead of being
//     guessed at.
//   * If a tap does nothing, the next candidate slot is tried; if the item ends
//     up back where it came from, nothing was lost. If it ends up somewhere
//     else, the module says exactly which slot it is in and stops.
//   * The module never taps while the player is tapping, while the game's
//     inventory is still changing, or for a moment after the screen opens.
//   * Nothing calls into the game from an event: opening, closing and tapping a
//     screen only record state.
//
// Which item is a totem is decided by its identifier: the identifier is
// searched for the word "totem", the same test the Totem Counter makes, so an
// item the game spells "totem_of_undying" is recognized just as well. When a
// build does not let the module read identifiers at all, nothing can be told
// apart - there is no class-name fallback, because the wearable class covers
// every armor piece - so the module does nothing and says so, and the status
// line lists what it can see.
//
// The offhand's own screen slot is learned rather than assumed: a successful
// put-down, a slot the player tapped that holds what the offhand holds, or a
// worn offhand item found by name all teach the module where that slot is, and
// it is tried first from then on. Until it is known, the names builds use for
// that collection are tried in turn, each one verified after the tap.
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

    // A slot of the open screen: the collection name the game knows it by, the
    // index inside that collection, and the index of the same slot in the
    // player's own 36-stack inventory (-1 when the slot is not one of them,
    // which is how the offhand is told apart).
    struct Slot {
        std::string collection;
        int index = -1;
        int stackIndex = -1;

        bool valid() const { return !collection.empty() && index >= 0; }
    };

    // What every slot the module can see holds: the player's 36 inventory
    // stacks and the offhand, by identifier and count. Two of these are
    // compared after each tap, so "the tap did exactly what it was meant to do"
    // is checked instead of assumed.
    struct SlotPicture {
        static constexpr std::size_t kOffhand = bedrocktools::autototem::kInventorySlots;

        std::array<std::string, bedrocktools::autototem::kInventorySlots + 1> names{};
        std::array<std::uint8_t, bedrocktools::autototem::kInventorySlots + 1> counts{};
        bool valid = false;

        bool sameAs(const SlotPicture& other) const {
            return valid && other.valid && names == other.names && counts == other.counts;
        }
    };

    // One totem move, carried out as the game's own taps - at most one tap per
    // step, and every tap judged on the step after it.
    struct Move {
        // What the sequence is for.
        enum class Kind {
            None,
            EquipTotem,   // a totem from the inventory into the offhand
            ClearOffhand, // whatever the offhand holds, out into the inventory
        };

        // Which tap of the sequence is waiting to be judged.
        enum class Judging {
            Nothing,
            Pickup,   // the tap on the slot the item is taken from
            Place,    // the tap on the slot the item is put into
            Rollback, // the tap that puts the item back after a failure
        };

        Kind kind = Kind::None;
        Judging judging = Judging::Nothing;
        // The item's identifier as the game spells it.
        std::string itemName;
        // Where the item is taken from.
        Slot source;
        // Where it may be put down, in the order they are tried.
        std::vector<Slot> destinations;
        std::size_t nextDestination = 0;
        // The destination the pending tap was issued on.
        Slot tapped;
        // The state when the sequence began, right before the pending tap, and
        // right after the pick-up landed.
        SlotPicture before;
        SlotPicture expect;
        SlotPicture afterPickup;
        bool pickedUp = false;
        // How often the same tap has not landed.
        int repeats = 0;
        // How many put-down attempts have been made on the pending destination,
        // and how many put-back attempts on the source (see placeStep).
        std::size_t nextAttempt = 0;
        std::size_t rollbackAttempt = 0;
        // The handler the pending put-down went through, as a distance from the
        // tap notification, and the argument it was called with; 0 when the
        // pending attempt was not a handler.
        int handlerOffset = 0;
        bool handlerAll = true;
    };

    // Why no move is due. What is not a failure says so on the status line,
    // because "the module is on and nothing happens" needs a reason.
    enum class NoMove {
        Done,            // the desired state: a fresh totem in the offhand, or
                         // nothing to do because the module is told not to.
        NoFreeSlot,      // taking the offhand item out needs a free stack.
        NoBetter,        // the worn totem is as fresh as the freshest carried.
        NoTotem,         // the inventory holds no totem.
        NoNames,         // identifiers unreadable: a totem cannot be found.
        OffhandOccupied, // the offhand holds something else, left untouched.
        // The screen does not show the slot the item would have to be taken
        // from - the totem's own inventory slot, or the offhand's.
        SourceHidden,
        OffhandHidden,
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

    void onScreenState(const bedrocktools::events::ScreenStateEvent& event);
    void onSlotSelected(const bedrocktools::events::ContainerSlotSelectedEvent& event);
    void onUpdate();
    void step();

    // --- Reading the game ---------------------------------------------------

    // Reads the offhand; no game call beyond the read-only ones the HUD modules
    // already make.
    Offhand readOffhand(void* player) const;
    // Fingerprints the player's inventory and armor slots.
    Snapshot takeSnapshot(void* player) const;
    // Reads every slot the module can see, by name and count.
    SlotPicture takePicture(void* player) const;

    // --- Deciding ----------------------------------------------------------

    // The move that is due right now, or the reason none is. Reads only.
    bool findCandidate(const Offhand& offhand, void* player, Move::Kind& kind, std::string& itemName,
                       Slot& source, std::vector<Slot>& destinations, NoMove& reason) const;
    // A put-down needs a place for the item to land in the inventory.
    bool freeInventorySlot(void* player, Slot& slot) const;

    // Did the pending pick-up change the picture in exactly the one way it was
    // meant to: its own slot emptied and nothing else touched?
    bool sourceBecameEmpty(const SlotPicture& before, const SlotPicture& after, const Slot& source) const;
    // Is the item where the pending put-down was meant to put it?
    bool placedCorrectly(const Offhand& offhand, const SlotPicture& picture) const;
    bool itemInInventory(const SlotPicture& picture, const std::string& name) const;
    // Does the screen now show the item in that slot?
    bool screenHolds(const Slot& slot, const std::string& name) const;

    // Where the screen keeps the inventory stack `stackIndex`, confirmed to
    // hold `name` on the screen itself before it is handed back. The same
    // read-back-before-acting rule AutoArmor uses.
    bool locateInScreen(int stackIndex, const std::string& name, Slot& slot, bool& hotbar) const;
    // Where the screen keeps the offhand slot, found by name among the
    // collections builds use for it. Only a slot that reports the item the
    // player actually holds is accepted.
    bool locateOffhandInScreen(const Offhand& offhand, Slot& slot) const;
    // Where the screen keeps an *empty* inventory slot: the module can only ask
    // which of the two ways builds number that collection the screen answers
    // to, so both are offered.
    void collectFreeDestinations(const Slot& freeSlot, std::vector<Slot>& destinations) const;
    // The offhand destination candidates: the slot the module has learned, then
    // the collection names builds use for it.
    void collectOffhandDestinations(std::vector<Slot>& destinations) const;

    // --- Carrying a move out ------------------------------------------------

    // The ways an item is put down on one slot, in the order they are tried.
    enum class PlaceMethod {
        Select,  // the select half of a tap, on its own
        Handler, // one of the game's take/place handlers, `offset` before the tap notification
        Tap,     // the whole tap: the select half and the press half
    };

    // One attempt of the put-down ladder.
    struct PlaceCall {
        PlaceMethod method = PlaceMethod::Handler;
        // The handler's distance from the tap notification, for Handler.
        int offset = 0;
        // The handler's own last argument: the whole stack (the half of the
        // vanilla slot button called "take all / place all") or one item.
        bool allItems = true;
    };


    // Issues the tap that starts the sequence (the pick-up) and remembers what
    // to check on the next step.
    void startMove(Move::Kind kind, std::string itemName, const Slot& source,
                   std::vector<Slot> destinations, const SlotPicture& picture);
    // Judges the pending tap and either issues the next one, finishes the
    // sequence, or stops it. One tap per call.
    void continueMove(const Offhand& offhand, const SlotPicture& picture);
    // Runs one tap through the game's own slot handlers and logs it: the select
    // half, then the press half. This is how an item is taken up.
    void tapScreen(const Slot& slot, const char* what);
    // Runs the select half of a tap alone. With an item on the cursor this is
    // what puts the item down, and it is the one call in the ladder that needs
    // no lookup: the launcher resolves it by signature.
    void selectSlot(const Slot& slot, const char* what);
    // Runs one attempt through a slot handler of the game's own - the entry
    // `call.offset` vtable slots before the tap notification, with the game's
    // own `allItems` argument.
    void callSlotHandler(const Slot& slot, const PlaceCall& call, const char* what);

    // Which attempt of the ladder attempt number `attempt` is, or false when the
    // slot has had every attempt there is.
    bool placeStep(std::size_t attempt, PlaceCall& call) const;
    // Makes one put-down attempt on a slot and arms the check that judges it.
    // False when there is no attempt left for that slot.
    bool placeAttempt(const Slot& slot, std::size_t attempt, Move::Judging judging,
                      const char* what);
    // The item is where it was meant to go.
    void finishMove(const char* message);
    // The sequence cannot go on. With `rollback` the item is put back where it
    // came from first.
    void stopMove(const std::string& message, bool rollback);
    void forgetMove();
    // Issues the tap that puts the item back where it came from.
    void issueRollback();

    void logInventoryDigest(void* player);
    // A short "what the module can actually read right now" line: the distinct
    // identifiers of the filled inventory slots, so a build whose names differ
    // from the expected ones can be read off the screen instead of guessed at.
    std::string describeInventory(void* player) const;
    // The slots whose contents differ between two pictures.
    std::string describeChanges(const SlotPicture& before, const SlotPicture& after) const;
    std::string slotLabel(std::size_t index) const;

    void learnOffhandSlot(void* player);
    // Remembers a collection name the player's own tap named, to be tried for
    // the offhand slot as well.
    void rememberTappedCollection(const std::string& collection);
    void endSession();

    void reschedule();
    void setStatus(const std::string& state, const std::string& action);
    void refreshStatus();
    bool touchQuietNow(const TimePoint& now);
    int clampedDelayMs() const;
    void debug(const char* format, ...) const __attribute__((format(printf, 2, 3)));

    // --- Settings -----------------------------------------------------------

    // Pause between two taps, in milliseconds.
    int m_delayMs = 250;
    // Take a damaged worn totem out to make room for a fresher one.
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
    // A tap or a check did not go as expected; stay quiet until the screen is
    // closed and opened again.
    bool m_stopped = false;
    // This build does not let the module read item identifiers.
    bool m_namesUnreadable = false;
    bool m_digestLogged = false;
    // The "identifiers unreadable" explanation was already drawn/logged for
    // this screen.
    bool m_namesNoticed = false;
    void* m_controller = nullptr;

    // The offhand slot of the screen, once the module has learned it.
    Slot m_offhandSlot;
    // The game's slot press handler, looked up in the controller's vtable the
    // first time a tap is made on this screen.
    std::uintptr_t m_pressHandler = 0;
    // The put-down handler that put an item down on this build, as a distance
    // from the tap notification and with the argument it worked with; 0 until
    // one has been found. It is a fact about the build, not about the screen, so
    // it is kept across sessions.
    int m_placeOffset = 0;
    bool m_placeAll = true;
    // The collection names the player's own taps named on this screen: the
    // offhand slot of a build that calls it something else is learned from one.
    std::vector<std::string> m_tappedCollections;
    // The slot the player last tapped, checked on the next step: a tap on the
    // slot that holds what the offhand holds teaches where the offhand is.
    Slot m_lastPlayerTap;
    TimePoint m_lastPlayerTapAt{};

    TimePoint m_nextStepAt{};
    // When the module started waiting because the screen kept reporting slot
    // selections, and when the inventory kept changing without settling.
    TimePoint m_touchBlockedSince{};
    int m_settleWaits = 0;
    bool m_settleWarned = false;
    bool m_touchWarned = false;
    // No tap before this: the screen needs a moment to build itself after it
    // opens, and the player needs a moment to stop moving things by hand.
    TimePoint m_openSettleUntil{};
    TimePoint m_lastTouchAt{};

    Snapshot m_snapshot;
    Move m_move;
    int m_taps = 0;

    // --- Status line --------------------------------------------------------

    std::string m_statusState;
    std::string m_statusAction;
    TimePoint m_statusUntil{};
    bool m_statusSubmitted = false;
};
