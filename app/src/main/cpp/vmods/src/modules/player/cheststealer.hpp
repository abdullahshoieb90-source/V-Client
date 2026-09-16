#pragma once

#include "../Module.hpp"

#include <bedrocktools/sdk/Types.hpp>

#include <chrono>
#include <cstdint>

namespace bedrocktools::events {
struct ClientInstanceUpdateEvent;
struct GameModeActionEvent;
struct ScreenStateEvent;
}

// Empties the storage container you open into your inventory.
//
// The port of the ChestStealer module of the LuminaClient project. In addition
// to Auto Close and Delay, Steal Mode can target all items, blocks, armor,
// tools/weapons, or only other items. While a container's screen is open, one
// matching stack after another moves into the player's inventory until no
// matching stack remains or the inventory cannot take more.
//
// Where the original drives the move through the protocol (it owns the packets
// the mod sits on), this module runs inside the game and uses the game's own
// quick-move: the same "auto place" a shift-click runs, which merges the stack
// onto matching inventory stacks, picks the destination slot itself and sends
// the matching inventory transaction to the server. Nothing is built by hand,
// so nothing can desync the container.
//
// A session starts only when the player uses a storage block - chest, trapped
// chest, copper chest, ender chest, barrel, shulker box, hopper, dispenser or
// dropper - and the container screen that follows belongs to it. The player's
// own inventory screen, a crafting table, an anvil or a villager trade screen
// is never probed. Entity containers (chest boats, minecart chests) do not go
// through a block interaction and are left alone.
class ChestStealerModule final : public Module {
public:
    // Stored by index in the launcher radio value. Keep existing entries in
    // this order and append new modes before Count for config compatibility.
    enum class StealMode : int {
        AllItems = 0,
        BlocksOnly,
        ArmorOnly,
        ToolsOnly,
        OtherItems,
        Count
    };

    ChestStealerModule();
    ~ChestStealerModule() override;

    void onInit() override;
    void onDisable() override;
    void loadConfig(const nlohmann::json& json) override;
    void saveConfig(nlohmann::json& json) override;

private:
    using Clock = std::chrono::steady_clock;
    using TimePoint = Clock::time_point;

    void onGameModeAction(const bedrocktools::events::GameModeActionEvent& event);
    void onScreenState(const bedrocktools::events::ScreenStateEvent& event);

    // One stealing step, called from the game's own update (main thread).
    void onUpdate();
    void step();

    // Asks the game to leave the container screen; the close event it sends
    // ends the session.
    void requestClose();
    void endSession();

    int clampedDelayMs() const;

    // --- Settings -----------------------------------------------------------

    // Close the container once no item matching Steal Mode remains.
    bool m_autoClose = true;
    // Which item category is quick-moved. All Items preserves the original
    // ChestStealer behavior and remains the default for old configurations.
    StealMode m_stealMode = StealMode::AllItems;
    // Pause between two moves. 50 ms is one game tick, the rate the original
    // uses; higher values are gentler on servers that rate-limit.
    int m_delayMs = 50;

    // --- Session state ------------------------------------------------------

    // The player used a storage block; the container screen that follows
    // belongs to it. The position is kept so the screen is only accepted while
    // that block still is a storage block, and the slots the game binds for it
    // are the only ones ever looked at (a chest merges with its neighbour, so
    // both halves are covered). The whole thing expires after a moment, so an
    // interaction that never opens a screen cannot leak into a later one.
    bool m_armed = false;
    TimePoint m_armedAt{};
    bedrocktools::sdk::BlockPos m_armedPosition{};

    // The container screen we are emptying.
    bool m_active = false;
    void* m_controller = nullptr;
    int m_slots = 0;

    // The screen is being closed; the module waits for the game's own close
    // event instead of injecting the key twice.
    bool m_closing = false;
    TimePoint m_closingAt{};

    TimePoint m_nextStepAt{};

    // The move that was requested but not yet judged. The game may apply it
    // right away or a moment later, so the step after the request compares the
    // container against these numbers.
    bool m_pending = false;
    int m_pendingSlot = -1;
    int m_pendingStacks = 0;
    int m_pendingItems = 0;

    // Where the next attempt starts, and how many slots refused in a row.
    int m_preferredSlot = 0;
    int m_refusedSlots = 0;

    // The container held an item matching Steal Mode at least once during this
    // session, so the module worked on it and may close it once those matching
    // items are gone.
    bool m_sawItems = false;
};
