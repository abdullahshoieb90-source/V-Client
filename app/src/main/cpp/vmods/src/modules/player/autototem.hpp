#pragma once

#include "../Module.hpp"

#include <chrono>
#include <cstdint>
#include <string>

namespace bedrocktools::sdk {
class Player;
}

namespace bedrocktools::events {
struct ClientInstanceUpdateEvent;
struct GameModeActionEvent;
struct LocalPlayerTickEvent;
struct ScreenStateEvent;
}

// Automatically equips a totem of undying to your offhand.
//
// Ported from the AutoTotem module of the LuminaClient project (AutoTotemElement.kt).
// While enabled, it continuously monitors your offhand slot and inventory.
// If your offhand does not contain a totem of undying (or after a totem pops),
// it automatically finds a totem in your inventory or hotbar and equips it
// to your offhand.
//
// The module provides the same configurable settings as LuminaClient:
//   - Delay: pause between equip attempts in ms (default 100 ms, range 0-1000 ms).
//   - Only When Low Health: when enabled, only equips a totem if the player's
//     health drops below or equal to the Health Threshold (default false).
//   - Health Threshold: health value below which totem is equipped (default 10, range 1-20).
//   - Replace Offhand: whether to replace existing non-totem items in the offhand (default true).
//
// Equipping works seamlessly both in-game during combat (monitoring player ticks
// and updating offhand equipment) and while the player's inventory screen is open
// (using the game's ContainerScreenController to quick-move/place the totem).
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

    static constexpr int InventorySlotCount = 36;

    void onGameModeAction(const bedrocktools::events::GameModeActionEvent& event);
    void onScreenState(const bedrocktools::events::ScreenStateEvent& event);
    void onPlayerTick(bedrocktools::sdk::Player* player);
    void onUpdate();

    void stepScreen();
    void stepInGame(void* player);
    void resetSession();

    int clampedDelayMs() const;
    int clampedHealthThreshold() const;

    // --- Settings ------------------------------------------------------------

    int m_delayMs = 100;
    bool m_onlyWhenLowHealth = false;
    int m_healthThreshold = 10;
    bool m_replaceOffhand = true;

    // --- State ---------------------------------------------------------------

    TimePoint m_lastTotemTime{};
    TimePoint m_nextStepAt{};

    // Screen-controller session state
    bool m_active = false;
    void* m_controller = nullptr;
    bool m_armed = false;
    TimePoint m_armedAt{};
    bool m_openedByAutoTotem = false;
    bool m_pendingClose = false;
};
