#include "autototem.hpp"

#include "core/GameHooks.hpp"
#include "modules/hud/huditems.hpp"

#include <android/log.h>
#include <bedrocktools/events/EventBus.hpp>
#include <bedrocktools/sdk/Memory.hpp>
#include <bedrocktools/sdk/Offsets.hpp>
#include <bedrocktools/sdk/client/ContainerScreenController.hpp>
#include <pl/ModMenu.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdarg>
#include <cstdint>
#include <span>
#include <string>

namespace {

using Clock = std::chrono::steady_clock;
namespace off = bedrocktools::sdk::offsets;

using bedrocktools::sdk::ContainerScreenController;
using bedrocktools::sdk::ItemStack;

constexpr const char* kLogTag = "AutoTotem";
constexpr const char* kOffhandCollection = "offhand_items";
constexpr const char* kInventoryCollection = "inventory_items";

constexpr int kMinDelayMs = 1;
constexpr int kMaxDelayMs = 1000;
constexpr std::size_t kInventorySlots = 36;
constexpr int kMaxRepeats = 3;

void* localPlayer() {
    void* client = bedrocktools::core::gamehooks::clientInstance();
    if (!client) return nullptr;
    auto** vtable = *reinterpret_cast<void***>(client);
    if (!vtable) return nullptr;
    const auto getLocalPlayer = vtable[off::VTable::ClientInstanceGetLocalPlayer];
    if (!getLocalPlayer) return nullptr;
    return reinterpret_cast<void* (*)(void*)>(getLocalPlayer)(client);
}

bool quickMove(void* controller, const std::string& collection, int index) {
    if (!controller || !ContainerScreenController::available()) return false;
    try {
        const ContainerScreenController screen(controller);
        return screen.autoPlace(collection, index);
    } catch (...) {
        return false;
    }
}

} // namespace

AutoTotemModule::AutoTotemModule()
    : Module("AutoTotem", "Automatically equips a Totem of Undying to your offhand.") {}

AutoTotemModule::~AutoTotemModule() = default;

void AutoTotemModule::debug(const char* format, ...) const {
    if (!m_debugLog) return;
    std::va_list args;
    va_start(args, format);
    __android_log_vprint(ANDROID_LOG_INFO, kLogTag, format, args);
    va_end(args);
}

void AutoTotemModule::onInit() {
    using namespace bedrocktools::events;

    bus().subscribe<ScreenStateEvent>([this](auto& event) { onScreenState(event); });
    bus().subscribe<ContainerSlotSelectedEvent>([this](auto& event) { onSlotSelected(event); });
    bus().subscribe<ClientInstanceUpdateEvent>([this](auto&) { onUpdate(); });
}

void AutoTotemModule::onDisable() {
    endSession();
    if (m_statusSubmitted) {
        pl::modmenu::submitDrawCommands(moduleId, std::span<const pl::modmenu::DrawCommand>{});
        m_statusSubmitted = false;
    }
}

void AutoTotemModule::loadConfig(const nlohmann::json& json) {
    Module::loadConfig(json);
    if (json.contains("delay")) m_delayMs = std::clamp(json["delay"].get<int>(), kMinDelayMs, kMaxDelayMs);
    if (json.contains("debugLog")) m_debugLog = json["debugLog"].get<bool>();
}

void AutoTotemModule::saveConfig(nlohmann::json& json) {
    Module::saveConfig(json);
    json["delay"] = clampedDelayMs();
    json["debugLog"] = m_debugLog;
}

int AutoTotemModule::clampedDelayMs() const {
    return std::clamp(m_delayMs, kMinDelayMs, kMaxDelayMs);
}

void AutoTotemModule::onScreenState(const bedrocktools::events::ScreenStateEvent& event) {
    using namespace bedrocktools::events;
    if (event.screen != ScreenKind::Container) return;

    if (event.phase == ScreenPhase::Closed) {
        if (m_active && (event.controller == m_controller || !event.controller)) endSession();
        return;
    }

    if (m_active && event.controller != m_controller) endSession();
    if (!enabled || !event.controller) return;

    m_controller = event.controller;
    m_active = true;
    m_stopped = false;
    m_snapshot = Snapshot{};
    m_issued = IssuedMove{};
    m_repeats = 0;
    m_openSettleUntil = Clock::now() + std::chrono::milliseconds(200);
    reschedule();
}

void AutoTotemModule::onSlotSelected(const bedrocktools::events::ContainerSlotSelectedEvent& event) {
    if (!enabled || !event.controller || event.afterSelection) return;
    m_lastTouchAt = Clock::now();
}

void AutoTotemModule::onUpdate() {
    if (!enabled) return;
    refreshStatus();
    if (!m_active || !m_controller || m_stopped) return;
    if (Clock::now() < m_nextStepAt) return;
    step();
}

void AutoTotemModule::step() {
    void* player = localPlayer();
    if (!player) {
        reschedule();
        return;
    }

    if (Clock::now() < m_openSettleUntil) {
        reschedule();
        return;
    }

    // اليد اليسرى بها توتم بالفعل
    if (isOffhandTotem(player)) {
        setStatus("ready", "totem equipped");
        reschedule();
        return;
    }

    const Snapshot snapshot = takeSnapshot(player);

    if (m_issued.stackIndex != -1) {
        judgeLastMove(player, snapshot);
        m_snapshot = snapshot;
        if (m_stopped) return;
        reschedule();
        return;
    }

    // البحث عن التوتم في الحقيبة
    const int totemSlot = findTotemSlot(player);
    if (totemSlot == -1) {
        setStatus("no totem", "no totem found in inventory");
        reschedule();
        return;
    }

    issueMoveToOffhand(totemSlot, player, snapshot);
}

bool AutoTotemModule::isOffhandTotem(void* player) const {
    const bedrocktools::huditems::EquipmentStacks equipment =
        bedrocktools::huditems::getEquipmentStacks(player);
    const ItemStack offhand(equipment.offhand);
    if (offhand.empty()) return false;

    const std::string name = cheststealer::unqualifiedItemName(offhand.rawNameId());
    return name.find("totem") != std::string::npos;
}

int AutoTotemModule::findTotemSlot(void* player) const {
    const bedrocktools::huditems::ContainerSlots inventory =
        bedrocktools::huditems::playerInventory(player);
    if (!inventory) return -1;

    for (std::size_t i = 0; i < inventory.count && i < kInventorySlots; ++i) {
        const ItemStack stack(inventory.stack(i));
        if (stack.empty()) continue;

        const std::string name = cheststealer::unqualifiedItemName(stack.rawNameId());
        if (name.find("totem") != std::string::npos) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

AutoTotemModule::Snapshot AutoTotemModule::takeSnapshot(void* player) const {
    Snapshot snapshot;
    snapshot.valid = true;
    snapshot.offhandHasTotem = isOffhandTotem(player);
    return snapshot;
}

void AutoTotemModule::judgeLastMove(void* player, const Snapshot& snapshot) {
    m_issued.stackIndex = -1;

    if (snapshot.offhandHasTotem) {
        m_repeats = 0;
        debug("AutoTotem: Totem successfully placed in offhand");
        return;
    }

    if (++m_repeats >= kMaxRepeats) {
        m_stopped = true;
        setStatus("stopped", "failed to move totem to offhand");
    }
}

void AutoTotemModule::issueMoveToOffhand(int slotIndex, void* player, const Snapshot& before) {
    if (!ContainerScreenController::available()) {
        m_stopped = true;
        setStatus("stopped", "quick-move unavailable");
        return;
    }

    // استدعاء autoPlace لنقل التوتم تلقائياً لليد اليسرى
    if (!quickMove(m_controller, kInventoryCollection, slotIndex)) {
        m_stopped = true;
        setStatus("stopped", "quick-move call failed");
        return;
    }

    m_issued.stackIndex = slotIndex;
    m_issued.before = before;
    ++m_moves;
    setStatus("working", "equipping totem");
    reschedule();
}

void AutoTotemModule::endSession() {
    m_active = false;
    m_stopped = false;
    m_controller = nullptr;
    m_moves = 0;
    m_repeats = 0;
    m_issued = IssuedMove{};
    m_statusUntil = Clock::now() + std::chrono::milliseconds(3000);
}

void AutoTotemModule::reschedule() {
    m_nextStepAt = Clock::now() + std::chrono::milliseconds(clampedDelayMs());
}

void AutoTotemModule::setStatus(const std::string& state, const std::string& action) {
    m_statusState = state;
    m_statusAction = action;
    m_statusUntil = Clock::now() + std::chrono::milliseconds(3000);
    m_statusSubmitted = false;
}

void AutoTotemModule::refreshStatus() {
    const bool wanted = m_debugLog && !m_statusState.empty() && Clock::now() < m_statusUntil;
    if (!wanted) {
        if (m_statusSubmitted) {
            pl::modmenu::submitDrawCommands(moduleId, std::span<const pl::modmenu::DrawCommand>{});
            m_statusSubmitted = false;
        }
        return;
    }

    const pl::modmenu::HudSurfaceSize surface = pl::modmenu::getHudSurfaceSize();
    std::array<pl::modmenu::DrawCommand, 2> commands{};
    std::size_t count = 0;

    auto add = [&](const std::string& text, std::uint32_t color, float lineY) {
        pl::modmenu::DrawCommand command;
        command.type = pl::modmenu::DrawCommandType::Text;
        command.x = surface.width - 6.0f;
        command.y = lineY;
        command.w = -1.0f;
        command.h = 12.0f;
        command.color = color;
        command.size = 12.0f;
        command.text = text;
        commands[count++] = std::move(command);
    };

    add("AutoTotem: " + m_statusState, 0xFFFFD24Du, 6.0f);
    if (!m_statusAction.empty()) add(m_statusAction, 0xFFFFFFFFu, 21.0f);

    pl::modmenu::submitDrawCommands(moduleId, std::span<const pl::modmenu::DrawCommand>(commands.data(), count));
    m_statusSubmitted = true;
}
