#pragma once

#include "../Module.hpp"

#include <chrono>
#include <cstdint>
#include <string>

namespace bedrocktools::events {
struct ClientInstanceUpdateEvent;
struct GameModeActionEvent;
struct ScreenStateEvent;
}

// Automatically equips the best armor piece you carry for each armor slot.
//
// The port of the AutoArmor module of the LuminaClient project. While enabled
// it keeps comparing the four equipped armor pieces against every armor piece
// in the inventory and moves the better one into its slot: helmet,
// chestplate, leggings and boots, in the order they improve. The delay
// setting is the pause between two moves (50 ms is one game tick, the rate
// the original uses).
//
// Where the original drives the move through the protocol (it owns the
// packets the mod sits on), this module runs inside the game and uses the
// game's own quick-move: the same "auto place" a shift-click on your armor
// runs, which equips the piece, swaps it with the equipped one and sends the
// matching inventory transaction to the server. Nothing is built by hand, so
// nothing can desync the inventory.
//
// The quick-move belongs to an open screen, so the module works while the
// player's own inventory screen (or any screen showing the inventory without
// an external container, such as the crafting screen) is open. A screen that
// was opened by using a block - chest, barrel, crafting table, anvil and so
// on - is never touched: on those screens a quick-move puts the armor into
// the container, and AutoArmor must never throw your armor into the chest
// you are looting. There the module stays passive and equips as soon as a
// screen of its own opens. A screen a dedicated server opened on its own is
// treated the same way unless it visibly holds items.
//
// Two more deviations from the original, both conservative: scoring uses the
// material protection table plus the remaining durability, while the original
// also scores enchantments - the enchantment levels live in item NBT this SDK
// does not expose. And "Drop replaced armor" is left out entirely: the game
// has no safe path to drop a chosen inventory slot from a module.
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

    // Helmet, chestplate, leggings, boots - the order of the equipped stacks
    // and of the scoring tables.
    static constexpr int ArmorTypeCount = 4;
    // The logical player inventory order used by the module: hotbar slots
    // 0..8 followed by the main-inventory slots 9..35. The screen controller
    // exposes these as two different collections (hotbar_items and
    // inventory_items), so the source collection/index is resolved separately
    // before a read or an auto-place.
    static constexpr int InventorySlotCount = 36;

    void onGameModeAction(const bedrocktools::events::GameModeActionEvent& event);
    void onScreenState(const bedrocktools::events::ScreenStateEvent& event);

    // One paced step, called from the game's own update (main thread).
    void step();

    void resetSession();

    int clampedDelayMs() const;

    // --- Settings ------------------------------------------------------------

    // Pause between two moves. 50 ms is one game tick, the rate the original
    // uses; higher values are gentler on servers that rate-limit.
    int m_delayMs = 50;

    // --- Session state -------------------------------------------------------

    // The screen the module may work on, from the screen state events. A
    // screen opened by using a block (m_armed) never becomes usable.
    bool m_active = false;
    void* m_controller = nullptr;

    // A block was used shortly before a screen opened, so that screen belongs
    // to an external container and stays off limits. The flag expires, the
    // same way ChestStealer arms its storage interaction.
    bool m_armed = false;
    TimePoint m_armedAt{};

    TimePoint m_nextStepAt{};

    // The move that was requested but not yet judged. The game may apply it
    // right away or a moment later, so the step after the request compares the
    // equipped piece against the name that was moved. A slot whose move did
    // not equip its piece is blocked for the rest of the session instead of
    // being retried forever.
    bool m_pending = false;
    int m_pendingType = -1;
    int m_pendingSlot = -1;
    std::string m_pendingName;

    bool m_blocked[InventorySlotCount]{};
};
