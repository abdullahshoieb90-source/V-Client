#pragma once

#include "../Module.hpp"

#include <chrono>
#include <cstdint>
#include <string>
#include <vector>

namespace bedrocktools::events {
struct ScreenStateEvent;
struct ContainerSlotSelectedEvent;
}

// The InvHelper module of LuminaClient, running inside the game.
//
// Lumina's InvHelper (InvHelperElement.kt) does three jobs, in this order:
//
//   1. Drop Useless Items - throws a blacklist of junk (dirt, gravel, rotten
//      flesh, ...) out of the inventory.
//   2. Organize Tools     - puts the best sword, pickaxe, axe and shovel into
//      the first hotbar slots.
//   3. Organize Blocks    - puts the biggest stack of each useful building
//      block (planks, cobblestone, obsidian, ...) at the front of the grid.
//
// Lumina drives both the drop and the move through the protocol. This module
// cannot: it runs inside the game, so every move is the game's own slot tap
// (`onContainerSlotSelected`, the member the launcher already hooks) and every
// drop is the same Q the launcher's Quick Drop button sends. The inventory
// screen has to be open for a tap, and has to be closed for a Q - a Q with the
// screen open would drop whatever is in the selected hotbar slot, not the
// stack on the cursor.
//
// So the same three jobs split across the two states:
//
//   * Inventory open: junk in the grid is staged onto an empty hotbar slot
//     (the right-hand ones, so they do not sit on top of the tools), then the
//     best tools and the best blocks are swapped into place. One swap per
//     Delay, judged by the per-item totals of the 36 slots so a stack is never
//     left on the cursor.
//   * Inventory closed: each hotbar slot that still holds junk is selected
//     with the number keys and thrown with Q, one drop per Delay. A Q that
//     does not change the slot is the build saying it will not drop that way,
//     and Drop Useless Items is left alone after that.
//
// A chest, a shulker box or the chat is left alone - Q would not mean "drop"
// there, and a tap on a storage screen would mean "into the container".
class InventoryManagerModule final : public Module {
public:
    InventoryManagerModule();
    ~InventoryManagerModule() override;

    void onInit() override;
    void onDisable() override;
    void loadConfig(const nlohmann::json& json) override;
    void saveConfig(nlohmann::json& json) override;

private:
    using Clock = std::chrono::steady_clock;
    using TimePoint = Clock::time_point;

    struct SlotContent {
        bool filled = false;
        std::string name;
        int count = 0;
        int maxDamage = 0;
        int damage = 0;
        bool block = false;

        bool sameAs(const SlotContent& other) const {
            return filled == other.filled && count == other.count && name == other.name &&
                   damage == other.damage;
        }
    };

    struct SlotRef {
        int playerIndex = -1;
        std::string collection;
        int index = -1;
    };

    struct InventoryView {
        std::vector<SlotContent> slots;
        std::uint64_t fingerprint = 0;
        std::string totals;
        bool valid = false;

        bool sameAs(const InventoryView& other) const {
            return valid && other.valid && fingerprint == other.fingerprint;
        }
    };

    struct Plan {
        enum class Kind {
            None,
            Swap,      // inventory screen: pick up source, put down on target
            DropHotbar // no screen: select the hotbar slot, then Q
        };

        Kind kind = Kind::None;
        int source = -1;
        int target = -1;
        std::string name;
        int count = 0;
    };

    void onScreenState(const bedrocktools::events::ScreenStateEvent& event);
    void onSlotSelected(const bedrocktools::events::ContainerSlotSelectedEvent& event);
    void onUpdate();
    void step();
    void stepOpen(void* player);
    void stepClosed(void* player);

    bool recognizeScreen(void* player);
    bool layoutMatchesPlayer(void* player, const std::vector<SlotRef>& layout);

    InventoryView readView() const;
    InventoryView readPlayerContainer(void* player) const;
    SlotContent readScreenSlot(const SlotRef& slot) const;
    static SlotContent contentOf(void* stack);
    static std::string totalsOf(const std::vector<SlotContent>& slots);
    static std::uint64_t fingerprintOf(const std::vector<SlotContent>& slots);

    Plan planDropStage(const InventoryView& view) const;
    Plan planOrganizeTools(const InventoryView& view) const;
    Plan planOrganizeBlocks(const InventoryView& view) const;
    Plan planDropHotbar(const InventoryView& view) const;

    void performSwap(const Plan& plan, const InventoryView& before);
    void performDrop(const Plan& plan, const InventoryView& before);
    bool tapSlot(const SlotRef& slot);
    bool putBack(int playerIndex, const InventoryView& expected);
    void failMove(const char* reason);

    void beginSession(void* controller, int settleMs);
    void endSession();
    void reschedule();
    void rescheduleIdle();
    int clampedDelayMs() const;

    void debug(const char* format, ...) const;
    void setStatus(const std::string& state, const std::string& action, bool critical = false);
    void refreshStatus();
    void logDigest(const InventoryView& view) const;

    // --- Settings (Lumina InvHelper) ----------------------------------------

    int m_delayMs = 100;
    bool m_organizeTools = true;
    bool m_organizeBlocks = true;
    bool m_dropUseless = true;
    bool m_debugLog = false;

    // --- Session ------------------------------------------------------------

    bool m_active = false;
    void* m_controller = nullptr;
    bool m_layoutKnown = false;
    std::vector<SlotRef> m_slots;
    bool m_ownTap = false;

    // Any container or chat screen is open, so Q does not mean "drop the
    // selected hotbar stack" and is not sent.
    bool m_containerOpen = false;
    bool m_chatOpen = false;

    bool m_namesReadable = false;
    bool m_stopped = false;
    // Q did not change the hotbar slot: this build will not drop that way.
    bool m_dropUnavailable = false;
    int m_moves = 0;
    int m_failedMoves = 0;

    InventoryView m_lastView;
    int m_settleWaits = 0;
    bool m_settleWarned = false;
    bool m_digestLogged = false;

    TimePoint m_nextStepAt{};
    TimePoint m_openSettleUntil{};
    TimePoint m_lastTouchAt{};
    TimePoint m_touchBlockedSince{};
    bool m_touchWarned = false;

    // A Q that has been sent and not yet judged.
    int m_pendingDropSlot = -1;
    int m_pendingDropCount = 0;
    std::string m_pendingDropName;

    std::string m_statusState;
    std::string m_statusAction;
    TimePoint m_statusUntil{};
    bool m_statusSubmitted = false;
    bool m_statusCritical = false;
};
