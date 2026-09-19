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

// Equips a Totem of Undying to the offhand slot automatically.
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

    struct Snapshot {
        std::uint64_t inventory = 0;
        bool offhandHasTotem = false;
        bool valid = false;

        bool sameAs(const Snapshot& other) const {
            return valid && other.valid && inventory == other.inventory && offhandHasTotem == other.offhandHasTotem;
        }
    };

    struct IssuedMove {
        int stackIndex = -1;
        Snapshot before;
    };

    void onScreenState(const bedrocktools::events::ScreenStateEvent& event);
    void onSlotSelected(const bedrocktools::events::ContainerSlotSelectedEvent& event);
    void onUpdate();
    void step();

    Snapshot takeSnapshot(void* player) const;
    int findTotemSlot(void* player) const;
    bool isOffhandTotem(void* player) const;

    void judgeLastMove(void* player, const Snapshot& snapshot);
    void issueMoveToOffhand(int slotIndex, void* player, const Snapshot& before);

    void endSession();
    void reschedule();
    void setStatus(const std::string& state, const std::string& action);
    void refreshStatus();
    int clampedDelayMs() const;
    void debug(const char* format, ...) const __attribute__((format(printf, 2, 3)));

    // Settings
    int m_delayMs = 150;
    bool m_debugLog = true;

    // Session state
    bool m_active = false;
    bool m_stopped = false;
    void* m_controller = nullptr;

    TimePoint m_nextStepAt{};
    TimePoint m_lastTouchAt{};
    TimePoint m_openSettleUntil{};

    Snapshot m_snapshot;
    IssuedMove m_issued;
    int m_repeats = 0;
    int m_moves = 0;

    // Status display
    std::string m_statusState;
    std::string m_statusAction;
    TimePoint m_statusUntil{};
    bool m_statusSubmitted = false;
};
