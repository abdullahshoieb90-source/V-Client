#pragma once

#include "../Module.hpp"
#include "autoarmor_session.hpp"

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
// player's own inventory screen is open - open the inventory and the armor is
// equipped piece by piece. The quick-move routes by screen, so working on any
// other screen would throw the armor into that screen's container instead of
// equipping it. Three layers keep that from happening:
//
//   * The session policy only accepts a screen that opened without a block
//     interaction behind it. A tap matches its screen even across a slow
//     server round trip or a duplicated open report, and a matched screen
//     stays forbidden until it closes.
//   * A session whose container grid shows any item is dropped and forbidden:
//     the player's own inventory never binds an external container.
//   * Every move is judged on the step after it. A move that did not equip
//     its piece means the screen is not the inventory after all, so after two
//     such moves in a row the session is aborted and the screen forbidden
//     instead of moving more armor into it. A single failure can still be lag
//     or the player interfering mid-session, so only the move's slot is
//     skipped then.
//
// Two more deviations from the original, both conservative: scoring uses the
// material protection table plus the remaining durability, while the original
// also scores enchantments - the enchantment levels live in item NBT this SDK
// does not expose. And "Drop replaced armor" is left out entirely: the game
// has no safe path to drop a chosen inventory slot from a module.
class AutoArmorModule final : public Module {
public:
    // What one armor piece is, for judging a move: the equipped piece must
    // both match the moved piece and differ from the piece that was equipped
    // before the move. Comparing names alone is not enough - moving a better
    // piece of the same kind into a chest would otherwise look like a swap.
    struct ArmorIdentity {
        bool empty = true;
        std::string name;
        int damage = 0;
    };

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
    // Drops the session data mirrored from the policy (controller handle,
    // pending move, blocked slots). Called whenever the policy drops the
    // session, and before a fresh session starts.
    void clearSessionData();

    int clampedDelayMs() const;
    std::int64_t nowMs() const;

    // --- Settings ------------------------------------------------------------

    // Pause between two moves. 50 ms is one game tick, the rate the original
    // uses; higher values are gentler on servers that rate-limit.
    int m_delayMs = 50;

    // --- Session state -------------------------------------------------------

    // Which screens may be worked on. Owns the lifecycle (active screen,
    // block-use arm, forbidden screens, consecutive move failures); this
    // module only mirrors it with the controller handle and the move data.
    bedrocktools::autoarmor::SessionPolicy m_policy;
    void* m_controller = nullptr;

    TimePoint m_nextStepAt{};

    // The move that was requested but not yet judged. The game may apply it
    // right away or a moment later, so the step after the request compares the
    // equipped piece against the moved one and against the piece from before
    // the move. A slot whose move did not equip its piece is skipped for the
    // rest of the session.
    bool m_pending = false;
    int m_pendingType = -1;
    int m_pendingSlot = -1;
    ArmorIdentity m_pendingBefore;
    ArmorIdentity m_pendingMoved;

    bool m_blocked[InventorySlotCount]{};
};
