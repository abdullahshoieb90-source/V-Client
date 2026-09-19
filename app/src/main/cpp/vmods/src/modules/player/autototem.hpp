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

// Keeps a Totem of Undying in the player's offhand while the inventory screen
// is open. The offhand cannot be reached with the game's quick-move (it never
// picks the offhand), so the totem is picked up with the game's own slot tap -
// the select half and the press half beside it - and put down with the game's
// own take/place handler, both reached through the screen controller's vtable
// around the tap notification the launcher already hooks. Every tap is judged
// against the whole visible inventory state, and anything unexpected stops the
// sequence with the change written out instead of guessing.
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

    static constexpr std::size_t kInventorySlots = 36;
    static constexpr std::size_t kHotbarSlots = 9;
    static constexpr std::size_t kArmorSlots = 4;

    // One slot of the player's visible state.
    struct SlotRead {
        bool filled = false;
        std::string name;
        int damage = 0;
        int count = 0;
    };

    // Everything the module can see: the 36 inventory stacks, the offhand and
    // the four armor slots. Every tap is judged against this.
    struct VisibleState {
        bool valid = false;
        SlotRead inventory[kInventorySlots];
        SlotRead offhand;
        SlotRead armor[kArmorSlots];
    };

    // One (collection, index) of a screen collection.
    struct ScreenSlotAddress {
        std::string collection;
        int index = -1;

        bool valid() const { return index >= 0 && !collection.empty(); }
        bool sameAs(const ScreenSlotAddress& other) const {
            return index == other.index && collection == other.collection;
        }
    };

    // One put-down handler candidate: a vtable entry a fixed number of slots
    // before the tap notification, called with the shape the game's own class
    // declares for it.
    struct PutDownHandler {
        int vtableOffset = 0;
        bool allItems = true;      // _handleTakePlace's own argument
        bool placeShaped = false;  // false: (collection, index, allItems); true: (collection, index)
    };

    // The offhand-slot candidates a build may name, tried in turn and only
    // believed after the attempt on one did what it was meant to do.
    struct OffhandCandidate {
        const char* collection;
        int index;
    };
    static constexpr OffhandCandidate kOffhandCandidates[2] = {
            {"offhand_items", 0},
            {"armor_items", 4},
    };

    // The take/place family around the tap notification: _handleTakePlace with
    // its all-items argument, then the place-only shapes beside it.
    static constexpr PutDownHandler kPutDownCandidates[4] = {
            {-9, true, false},
            {-9, false, false},
            {-11, true, true},
            {-10, true, true},
    };

    // The freshest totem the player's inventory holds.
    struct TotemPick {
        bool found = false;
        int slot = -1;
        int damage = 0;
    };

    // Why a sequence moves an item.
    enum class Intent {
        Equip,   // put a carried totem into the offhand
        SwapOut, // move the offhand's item out first (a worn totem, or Clear Offhand)
    };

    // The primitive that is in flight, and what is expected of it.
    enum class Phase {
        None,
        AwaitPickup,  // the tap pair was issued on the source slot
        AwaitPlace,   // a put-down was issued on the destination
        AwaitPutBack, // the put-back was issued on the source slot
    };

    struct InFlight {
        Phase phase = Phase::None;
        Intent intent = Intent::Equip;
        ScreenSlotAddress source;       // where the item was picked up
        ScreenSlotAddress dest;         // where the last put-down was issued
        ScreenSlotAddress swapDest;     // the free inventory slot of a swap-out
        int sourceInventorySlot = -1;   // player-container slot, -1 when the source is the offhand
        int swapDestInventorySlot = -1; // player-container slot of the swap destination
        bool sourceIsOffhand = false;
        std::string itemName;
        PutDownHandler currentHandler;
        int destCandidate = 0;    // next offhand-slot candidate to try
        int handlerCandidate = 0; // next put-down handler candidate to try
        int repeats = 0;
        bool waited = false; // one grace step before a "nothing changed" verdict is acted on
        VisibleState before;
    };

    void onScreenState(const bedrocktools::events::ScreenStateEvent& event);
    void onSlotSelected(const bedrocktools::events::ContainerSlotSelectedEvent& event);
    void onUpdate();

    void step();
    bool verifyInventoryScreen(void* player);
    bool resolveSlotHandlers();
    void processPendingTap(void* player);
    void learnOffhandSlot(const char* how, const ScreenSlotAddress& slot);

    static bool sameSlot(const SlotRead& a, const SlotRead& b);
    static bool sameState(const VisibleState& a, const VisibleState& b);
    static std::string describeChange(const VisibleState& a, const VisibleState& b);
    static bool isTotemName(const std::string& name);

    VisibleState readVisibleState(void* player) const;
    static TotemPick freshestTotem(const VisibleState& state);
    static int firstEmptySlot(const VisibleState& state);
    bool locateTotemInScreen(int stackIndex, const std::string& name, ScreenSlotAddress& address) const;
    bool locateEmptyInScreen(int stackIndex, ScreenSlotAddress& address) const;
    bool screenOffhandHoldsTotem() const;

    int offhandCandidateCount() const;
    ScreenSlotAddress offhandCandidate(int candidate) const;
    int putDownCandidateCount() const;
    PutDownHandler putDownCandidate(int candidate) const;
    void* handlerAddress(int vtableOffset) const;

    void issuePickup(const ScreenSlotAddress& source, bool sourceIsOffhand, int sourceInventorySlot,
                     const std::string& itemName, Intent intent, const ScreenSlotAddress& swapDest,
                     int swapDestInventorySlot, const VisibleState& before);
    void startSwapOut(const VisibleState& state, const char* action);
    void noTotemReport(const VisibleState& state);
    bool issuePutDown(const ScreenSlotAddress& dest, const PutDownHandler& handler, const VisibleState& before);
    void advancePutDown(const VisibleState& state);
    void advanceSwapPutDown(const VisibleState& state);
    void issuePutBack(const VisibleState& state);

    void judgeLastPrimitive(const VisibleState& state);
    void judgePickup(const VisibleState& state);
    void judgePlace(const VisibleState& state);
    void judgePutBack(const VisibleState& state);

    bool issueTapPair(const ScreenSlotAddress& slot);
    void beginSession(void* controller, int settleMs);
    void endSession();
    void reschedule();
    void setStatus(const std::string& state, const std::string& action);
    void refreshStatus();
    int clampedDelayMs() const;
    void debug(const char* format, ...) const __attribute__((format(printf, 2, 3)));

    // Settings
    int m_delayMs = 250;
    bool m_swapWornTotem = true;
    bool m_clearOffhand = false;
    bool m_debugLog = true;

    // Session state
    bool m_active = false;
    bool m_stopped = false;
    bool m_screenVerified = false;
    bool m_namesUnreadable = false;
    bool m_digestLogged = false;
    void* m_controller = nullptr;

    // The slot handlers, resolved once per screen from the controller's vtable
    // around the tap notification the launcher already hooks.
    void** m_controllerVtable = nullptr;
    int m_selectVtableIndex = -1;
    void* m_selectAddress = nullptr;
    void* m_pressAddress = nullptr;

    // Re-entrancy guard: the module's own tap must not be taken for the player's.
    bool m_issuing = false;

    // The offhand slot of this screen (learned, never assumed) and the put-down
    // call that worked on it.
    ScreenSlotAddress m_offhandSlot;
    bool m_offhandSlotKnown = false;
    PutDownHandler m_workingPutDown;
    bool m_workingPutDownKnown = false;

    // A tap the player made, learned from on the next step (a tap reports a
    // collection the screen really binds).
    ScreenSlotAddress m_pendingTap;

    TimePoint m_nextStepAt{};
    TimePoint m_lastTouchAt{};
    TimePoint m_openSettleUntil{};
    TimePoint m_touchBlockedSince{};
    bool m_touchWarned = false;

    VisibleState m_lastState;
    InFlight m_flight;

    // Status display
    std::string m_statusState;
    std::string m_statusAction;
    TimePoint m_statusUntil{};
    bool m_statusSubmitted = false;
};
