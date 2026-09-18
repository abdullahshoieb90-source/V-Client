#pragma once

#include "../Module.hpp"
#include "cheststealer.hpp"

#include <chrono>
#include <cstdint>
#include <string>
#include <vector>

namespace bedrocktools::events {
struct ScreenStateEvent;
struct ContainerSlotSelectedEvent;
}

// Equips the best armor the player carries, while the player's own inventory
// screen is open.
//
// Why the inventory screen: it is the one screen that binds the four armor slots
// next to the player's inventory, so a piece can move from a backpack slot into
// the slot it belongs to through the screen's own machinery - the game merges,
// validates and animates the move and sends the matching inventory transaction.
// A chest, barrel or furnace screen binds the player's inventory too, but a move
// there means "put it into the container", which is ChestStealer's job; those
// screens do not bind the armor slots at all.
//
// How the piece moves, in the order the module tries:
//
//  1. The game's own quick-move - `ContainerScreenController::_handleAutoPlace`,
//     the call a shift-click makes, resolved from the launcher's signature table
//     and used with the collection names the screen binds. It needs no screen
//     internals at all: the game itself routes a wearable item into the armor
//     slot it belongs to. This is the module's primary route, and ChestStealer
//     already proves the call works on this build.
//  2. The screen's cursor calls, for what a quick-move cannot do (a piece whose
//     armor slot is already taken - a quick-move never replaces an occupied
//     slot): `_handleTakeHalf(collection, index)` picks the piece up onto the
//     player's cursor and `_handlePlaceAll("armor_items", slot)` sets it down in
//     the armor slot, which is the pair the shipped implementations of this
//     module use. Those two are vtable members, so their slots are *found in the
//     running game* instead of being hard-coded: the launcher's signature table
//     gives the address of the quick-move, the module walks the live screen
//     controller's vtable for the one function that calls it (`_handleTakePlace`,
//     the entry point the touch UI uses for "move the whole stack"), and the two
//     cursor calls sit three and two slots before it in every game version this
//     was checked against. When that search does not find a single, unambiguous
//     entry, the module simply stays on route 1 instead of calling into a slot it
//     cannot identify.
//
// A piece gets on in one of two ways, and both are what a player does by hand:
// an empty armor slot is filled directly, while a worn piece this module can
// measure and that the new piece beats is taken off first (the game's own
// quick-move out of the armor slot) and the better piece put on after.
//
// What gets picked: the strongest piece of the four slots that beats what the
// player wears in the same slot, compared exactly like ChestStealer compares
// armor (material rank, then total durability, then the durability left). A worn
// elytra is kept unless "Keep Elytra" is off; armor the module cannot measure (a
// carved pumpkin on the head, an addon item whose name does not end in one of the
// four armor names) is never taken off; "Swap Worn Armor" off means only empty
// slots are ever filled.
//
// If the game build does not let the module read item identifiers at all, the
// module says so and switches to filling empty armor slots only: it can still see
// which pieces are wearable (their item class) and the game itself chooses the
// slot, so nothing is ever taken off and nothing has to be compared.
//
// Whatever happens is written to logcat under the "AutoArmor" tag (visible in
// the launcher's log overlay) and, while "Debug Log" is on, on the screen as a
// two-line status under the mod menu's HUD overlay, so a build that differs can
// be diagnosed from what it says instead of from guesswork.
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

    // How a piece is moved. The quick-move route is the game's own shift-click
    // and needs nothing but the signature-resolved call; the cursor route is the
    // screen's take/place pair, for the cases a quick-move cannot handle.
    enum class Route {
        QuickMove,
        Cursor,
    };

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
        // The identifier of the piece worn in that slot, when the candidate is
        // an unequip: the screen has to show it there before it is taken off.
        std::string wornName;
        // Where the piece is: an index into the player's 36-stack inventory
        // container (0-8 hotbar, 9-35 grid). Which collection of the screen
        // that is, and at which index inside it, is asked of the screen itself
        // when the move is made.
        int stackIndex = -1;
        // For the identifier-less mode: the piece is wearable, and the armor
        // slot it belongs in could not be read - the game picks it.
        bool slotUnknown = false;
    };

    // What the player wears: the pieces that can be measured, and which of the
    // four slots hold anything at all.
    struct WornArmor {
        cheststealer::ArmorSet scored;
        // The identifier of the piece in each slot, so a take-off can be checked
        // against what the screen shows.
        std::string names[cheststealer::kArmorSlotCount];
        bool occupied[cheststealer::kArmorSlotCount]{};
        bool elytra = false;
        // How many of the four slots hold a piece this module can measure; the
        // identifier-less mode answers "did a piece land?" with it.
        int measuredCount = 0;
    };

    // The move that was issued last, kept until the step after it can tell
    // whether it landed.
    struct IssuedMove {
        enum class Kind {
            None,
            QuickMoveEquip,   // quick-move a piece out of the inventory
            QuickMoveUnequip, // quick-move the worn piece out of its slot
            TakeToCursor,     // cursor route: piece onto the cursor
            PlaceFromCursor,  // cursor route: cursor stack into a slot
        };

        Kind kind = Kind::None;
        cheststealer::ArmorSlot slot = cheststealer::ArmorSlot::None;
        std::string collection;
        int index = -1;
        std::string name;      // identifier of the piece the move is about
        int stackIndex = -1;   // the inventory slot it came from, when it did
        bool fromArmorSlot = false;  // ... or out of an armor slot
        // Set on a place: where the cursor stack was meant to go.
        bool armorDestination = true;
        int destinationStackIndex = -1;
        // The armor slot as it was before the move, so "did it land?" is a
        // comparison instead of a guess.
        bool wornOccupied = false;
        bool wornKnown = false;
        int wornMeasuredCount = 0;
        cheststealer::ArmorScore wornScore;
        cheststealer::ArmorScore expected;
    };

    // The piece the last take picked up: it is on the player's cursor and has to
    // be set down next.
    struct CursorPlan {
        bool active = false;
        cheststealer::ArmorSlot slot = cheststealer::ArmorSlot::None;
        cheststealer::ArmorScore expected;
        std::string name;
        // Where the piece came from, so a place that does not work can put it
        // back instead of leaving it on the cursor.
        std::string sourceCollection;
        int sourceIndex = -1;
        int sourceStackIndex = -1;
        // The slot the cursor stack is meant to go into now.
        bool toArmorSlot = true;
        std::string destinationCollection;
        int destinationIndex = -1;
        int destinationStackIndex = -1;
        bool returning = false;
    };

    void onScreenState(const bedrocktools::events::ScreenStateEvent& event);
    void onSlotSelected(const bedrocktools::events::ContainerSlotSelectedEvent& event);
    void onUpdate();
    void step();

    // Opens (or adopts) a session for one screen controller.
    void beginSession(void* controller, const char* how);

    WornArmor readWornArmor(void* player) const;

    // The strongest piece the inventory holds that is worth a move. Reads only.
    bool findCandidate(const WornArmor& worn, void* player, Candidate& candidate) const;

    // Which collection of the screen holds the player's inventory stack
    // `stackIndex`, and at which index inside it - asked of the screen itself, so
    // a build whose collections are laid out differently is caught instead of
    // being assumed. False when no collection of the screen shows that stack.
    bool locateStackInScreen(void* player, int stackIndex, const std::string& name,
                             std::string& collection, int& index) const;

    // Did the move issued last change what it was meant to change?
    void judgeLastMove(const WornArmor& worn, void* player);
    // Steps the route ladder down when a route cannot do the move at all.
    void advanceRoute(const char* why);
    // Counts a quick-move that moved a piece without putting it on: the game
    // sent it somewhere else, which means this build does not route wearables
    // into their armor slot and the other route has to be tried.
    void noteMoveWithoutWearing(const std::string& name, cheststealer::ArmorSlot slot);
    // Counts a move that is issued again after not landing; false when it failed
    // too often and the screen is given up.
    bool noteMoveAttempt(IssuedMove::Kind kind, const Candidate& candidate,
                         const std::string& collection, int index);

    void issueQuickEquip(const Candidate& candidate, const std::string& collection, int index);
    void issueQuickUnequip(const Candidate& candidate);
    void issueTake(const Candidate& candidate, const CursorPlan& destination);
    void issuePlaceFromCursor();

    int freeInventorySlot(void* player) const;
    void logInventoryDigest(void* player);
    void endSession();

    void resetMove();
    void reschedule();

    void setStatus(const std::string& state, const std::string& action);
    void refreshStatus();

    int clampedDelayMs() const;
    void debug(const char* format, ...) const __attribute__((format(printf, 2, 3)));

    // --- Settings -----------------------------------------------------------

    // Pause between two moves, in milliseconds. Up to three moves put one piece
    // on, so this is also how fast a full set goes on.
    int m_delayMs = 250;
    // Look at the hotbar as well as the inventory grid.
    bool m_includeHotbar = true;
    // Take a weaker worn piece off to make room for a better one.
    bool m_swapWorn = true;
    // Never replace a worn elytra with a chestplate.
    bool m_keepElytra = true;
    // Write the module's decisions to logcat and to the on-screen status line.
    bool m_debugLog = true;

    // --- Session state ------------------------------------------------------

    bool m_active = false;
    // The screen is the player's own inventory screen (the only one acted on).
    bool m_inventoryScreen = false;
    // Moves did not land; stay quiet until the screen is closed and opened again.
    bool m_stopped = false;
    // This build does not let the module read item identifiers.
    bool m_namesUnreadable = false;
    bool m_digestLogged = false;
    void* m_controller = nullptr;
    void* m_adoptedFrom = nullptr;
    TimePoint m_nextStepAt{};

    Route m_route = Route::QuickMove;
    IssuedMove m_issued;
    IssuedMove m_lastFailed;
    // The piece whose quick-move did not put it on, and how often.
    std::string m_softKey;
    int m_softRepeats = 0;
    // Set by noteMoveWithoutWearing when the route has to change.
    bool m_softFailure = false;
    CursorPlan m_cursor;
    int m_repeats = 0;
    int m_moves = 0;

    // The route that last worked in this process, so a build that only supports
    // one of the two is not re-probed on every screen.
    static int s_lastGoodRoute;
    // How often the route was switched for this screen. A build where neither
    // route works would otherwise keep switching between them.
    int m_routeSwitches = 0;

    // --- Status line --------------------------------------------------------

    std::string m_statusState;
    std::string m_statusAction;
    TimePoint m_statusUntil{};
    bool m_statusSubmitted = false;
};
