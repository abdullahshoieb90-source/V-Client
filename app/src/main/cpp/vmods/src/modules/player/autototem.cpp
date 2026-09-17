#include "autototem.hpp"

#include "../hud/huditems.hpp"
#include "core/GameHooks.hpp"
#include "core/InventoryAccess.hpp"
#include "launcher/KeyInjection.hpp"

#include <bedrocktools/events/EventBus.hpp>
#include <bedrocktools/events/ClientInstanceUpdateEvent.hpp>
#include <bedrocktools/events/GameModeActionEvent.hpp>
#include <bedrocktools/events/LocalPlayerTickEvent.hpp>
#include <bedrocktools/events/ScreenStateEvent.hpp>
#include <bedrocktools/memory/Signatures.hpp>
#include <bedrocktools/sdk/Memory.hpp>
#include <bedrocktools/sdk/Offsets.hpp>
#include <bedrocktools/sdk/client/ContainerScreenController.hpp>
#include <bedrocktools/sdk/offsets/World.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>
#include <fcntl.h>
#include <unistd.h>

namespace {

using Clock = std::chrono::steady_clock;
using TimePoint = Clock::time_point;

namespace off = bedrocktools::sdk::offsets;

using bedrocktools::sdk::ContainerScreenController;
using bedrocktools::sdk::ItemStack;

namespace huditems = bedrocktools::huditems;

constexpr int kMinDelayMs = 0;
constexpr int kMaxDelayMs = 1000;
constexpr int kMinHealthThreshold = 1;
constexpr int kMaxHealthThreshold = 20;

constexpr auto kArmWindow = std::chrono::milliseconds(1000);

const std::string& inventoryCollection() {
    static const std::string collection("inventory_items");
    return collection;
}

const std::string& hotbarCollection() {
    static const std::string collection("hotbar_items");
    return collection;
}

const std::string& offhandCollection() {
    static const std::string collection("offhand_items");
    return collection;
}

constexpr int kHotbarSlotCount = 9;
constexpr int kMainInventorySlotCount = 27;

struct InventorySource {
    const std::string* collection = nullptr;
    int index = -1;
};

InventorySource inventorySource(const int logicalSlot) {
    if (logicalSlot < 0 || logicalSlot >= kHotbarSlotCount + kMainInventorySlotCount) return {};
    if (logicalSlot < kHotbarSlotCount) return {&hotbarCollection(), logicalSlot};
    return {&inventoryCollection(), logicalSlot - kHotbarSlotCount};
}

void* localPlayer() {
    void* client = bedrocktools::core::gamehooks::clientInstance();
    if (!client) return nullptr;
    auto** vtable = *reinterpret_cast<void***>(client);
    if (!vtable) return nullptr;
    const auto getLocalPlayer = vtable[off::VTable::ClientInstanceGetLocalPlayer];
    if (!getLocalPlayer) return nullptr;
    return reinterpret_cast<void* (*)(void*)>(getLocalPlayer)(client);
}

// Safely probes whether a memory range is readable without triggering SIGSEGV.
// On Linux/Android, writing to a non-blocking pipe invokes the kernel copy_from_user,
// which returns -1 with EFAULT instead of crashing if the address is unmapped.
bool isSafeToRead(const void* ptr, std::size_t size) {
    if (!ptr || reinterpret_cast<std::uintptr_t>(ptr) < 0x10000) return false;
#if defined(__linux__) || defined(__ANDROID__)
    static int fds[2] = {-1, -1};
    static bool pipeInit = false;
    if (!pipeInit) {
        if (pipe(fds) == 0) {
            fcntl(fds[0], F_SETFL, O_NONBLOCK);
            fcntl(fds[1], F_SETFL, O_NONBLOCK);
            pipeInit = true;
        }
    }
    if (fds[1] < 0) return false;
    ssize_t written = write(fds[1], ptr, size);
    if (written < 0) return false;
    char buf[128];
    while (read(fds[0], buf, sizeof(buf)) > 0);
    return static_cast<std::size_t>(written) == size;
#else
    return true;
#endif
}

float playerHealth(void* player) {
    if (!player || !isSafeToRead(player, 0x400)) return 20.0f;
    const auto playerAddr = reinterpret_cast<std::uintptr_t>(player);
    if (playerAddr < 0x1000 || (playerAddr % alignof(void*)) != 0) return 20.0f;

    auto extractHealthFromItem = [](const void* item) -> float {
        if (!item || !isSafeToRead(item, 0x20)) return -1.0f;
        const auto itemAddr = reinterpret_cast<std::uintptr_t>(item);
        if (itemAddr < 0x1000 || (itemAddr % alignof(void*)) != 0) return -1.0f;

        const auto id = *reinterpret_cast<const std::uint16_t*>(itemAddr + off::DataItem::mId);
        if (id != off::ActorDataIds::Health) return -1.0f;

        const auto type = *reinterpret_cast<const std::uint8_t*>(itemAddr + off::DataItem::mType);
        if (type == off::DataItem::IntType) {
            const int val = *reinterpret_cast<const int*>(itemAddr + off::DataItem::mValue);
            return static_cast<float>(val);
        }
        if (type == off::DataItem::FloatType) {
            const float val = *reinterpret_cast<const float*>(itemAddr + off::DataItem::mValue);
            if (std::isfinite(val) && val >= 0.0f && val <= 1000.0f) {
                return val;
            }
        }
        if (type == off::DataItem::ShortType) {
            const short val = *reinterpret_cast<const short*>(itemAddr + off::DataItem::mValue);
            return static_cast<float>(val);
        }
        return -1.0f;
    };

    // Check 1: Actor::mEntityData as pointer to SynchedActorData
    const auto wrapperAddr = playerAddr + off::Actor::mEntityData;
    if (isSafeToRead(reinterpret_cast<const void*>(wrapperAddr), sizeof(std::uintptr_t) * 2)) {
        const auto synchedDataPtr = *reinterpret_cast<const std::uintptr_t*>(wrapperAddr);
        if (synchedDataPtr > 0x1000 && (synchedDataPtr % alignof(void*)) == 0 &&
            isSafeToRead(reinterpret_cast<const void*>(synchedDataPtr), sizeof(std::uintptr_t) * 2)) {
            const auto beginPtr = *reinterpret_cast<const std::uintptr_t*>(synchedDataPtr);
            const auto endPtr = *reinterpret_cast<const std::uintptr_t*>(synchedDataPtr + sizeof(void*));
            if (beginPtr > 0x1000 && endPtr >= beginPtr && (beginPtr % alignof(void*)) == 0) {
                const std::size_t count = (endPtr - beginPtr) / sizeof(void*);
                if (count > off::ActorDataIds::Health && count <= 256) {
                    if (isSafeToRead(reinterpret_cast<const void*>(beginPtr), (off::ActorDataIds::Health + 1) * sizeof(void*))) {
                        const auto itemPtr = reinterpret_cast<const void* const*>(beginPtr)[off::ActorDataIds::Health];
                        const float h = extractHealthFromItem(itemPtr);
                        if (h >= 0.0f) return h;
                    }
                }
            }
        }

        // Check 2: Actor::mEntityData as embedded std::vector
        const auto embedBegin = *reinterpret_cast<const std::uintptr_t*>(wrapperAddr);
        const auto embedEnd = *reinterpret_cast<const std::uintptr_t*>(wrapperAddr + sizeof(void*));
        if (embedBegin > 0x1000 && embedEnd >= embedBegin && (embedBegin % alignof(void*)) == 0) {
            const std::size_t count = (embedEnd - embedBegin) / sizeof(void*);
            if (count > off::ActorDataIds::Health && count <= 256) {
                if (isSafeToRead(reinterpret_cast<const void*>(embedBegin), (off::ActorDataIds::Health + 1) * sizeof(void*))) {
                    const auto itemPtr = reinterpret_cast<const void* const*>(embedBegin)[off::ActorDataIds::Health];
                    const float h = extractHealthFromItem(itemPtr);
                    if (h >= 0.0f) return h;
                }
            }
        }
    }

    return 20.0f;
}

bool isStackEmpty(const void* stack) {
    if (!stack) return true;
    return huditems::stackItem(const_cast<void*>(stack)) == nullptr ||
           huditems::stackCount(const_cast<void*>(stack)) == 0;
}

bool isTotem(void* stack) {
    if (!stack || isStackEmpty(stack)) return false;

    const ItemStack itemStack(stack);
    const std::string rawName = itemStack.rawNameId();
    if (!rawName.empty()) {
        std::string lowerName = rawName;
        std::transform(lowerName.begin(), lowerName.end(), lowerName.begin(), ::tolower);
        if (lowerName.find("totem") != std::string::npos) return true;
    }

    return bedrocktools::core::InventoryAccess::get().countStack(stack, "totem") > 0;
}

} // namespace

AutoTotemModule::AutoTotemModule()
    : Module("AutoTotem", "Automatically equips a totem of undying to your offhand.") {}

AutoTotemModule::~AutoTotemModule() = default;

void AutoTotemModule::onInit() {
    huditems::initialize();
    bedrocktools::core::InventoryAccess::get().initialize();

    using namespace bedrocktools::events;

    bus().subscribe<GameModeActionEvent>([this](auto& event) { onGameModeAction(event); });
    bus().subscribe<ScreenStateEvent>([this](auto& event) { onScreenState(event); });
    bus().subscribe<LocalPlayerTickEvent>([this](auto& event) { onPlayerTick(event.player); });
    bus().subscribe<ClientInstanceUpdateEvent>([this](auto&) { onUpdate(); });
}

void AutoTotemModule::onDisable() {
    resetSession();
}

void AutoTotemModule::loadConfig(const nlohmann::json& json) {
    Module::loadConfig(json);
    if (json.contains("delay")) m_delayMs = std::clamp(json["delay"].get<int>(), kMinDelayMs, kMaxDelayMs);
    if (json.contains("onlyWhenLowHealth")) m_onlyWhenLowHealth = json["onlyWhenLowHealth"].get<bool>();
    if (json.contains("healthThreshold")) {
        m_healthThreshold = std::clamp(json["healthThreshold"].get<int>(), kMinHealthThreshold, kMaxHealthThreshold);
    }
    if (json.contains("replaceOffhand")) m_replaceOffhand = json["replaceOffhand"].get<bool>();
}

void AutoTotemModule::saveConfig(nlohmann::json& json) {
    Module::saveConfig(json);
    json["delay"] = clampedDelayMs();
    json["onlyWhenLowHealth"] = m_onlyWhenLowHealth;
    json["healthThreshold"] = clampedHealthThreshold();
    json["replaceOffhand"] = m_replaceOffhand;
}

int AutoTotemModule::clampedDelayMs() const {
    return std::clamp(m_delayMs, kMinDelayMs, kMaxDelayMs);
}

int AutoTotemModule::clampedHealthThreshold() const {
    return std::clamp(m_healthThreshold, kMinHealthThreshold, kMaxHealthThreshold);
}

void AutoTotemModule::onGameModeAction(const bedrocktools::events::GameModeActionEvent& event) {
    if (event.action != bedrocktools::events::GameModeAction::UseItemOn) return;
    m_armed = true;
    m_armedAt = Clock::now();
}

void AutoTotemModule::onScreenState(const bedrocktools::events::ScreenStateEvent& event) {
    using namespace bedrocktools::events;
    if (event.screen != ScreenKind::Container) return;

    if (event.phase == ScreenPhase::Closed) {
        if (m_active && (event.controller == m_controller || !event.controller)) resetSession();
        return;
    }

    if (m_active || !enabled || !event.controller) {
        m_armed = false;
        return;
    }

    const bool armed = m_armed && (Clock::now() - m_armedAt <= kArmWindow);
    m_armed = false;
    if (armed) return;
    if (!ContainerScreenController::available()) return;

    m_controller = event.controller;
    m_active = true;
    m_nextStepAt = Clock::now();
}

void AutoTotemModule::resetSession() {
    m_active = false;
    m_controller = nullptr;
    m_armed = false;
    m_openedByAutoTotem = false;
    m_pendingClose = false;
    m_nextStepAt = TimePoint{};
}

void AutoTotemModule::onPlayerTick(bedrocktools::sdk::Player* player) {
    if (!enabled || m_active) return;
    stepInGame(player);
}

void AutoTotemModule::onUpdate() {
    if (!enabled) return;
    if (m_active) {
        stepScreen();
    } else {
        void* player = localPlayer();
        if (player) stepInGame(player);
    }
}

void AutoTotemModule::stepInGame(void* player) {
    if (!enabled || m_active || !player) return;

    const TimePoint now = Clock::now();
    if (now < m_nextStepAt) return;

    // Check health threshold if "Only When Low Health" is enabled
    if (m_onlyWhenLowHealth) {
        const float health = playerHealth(player);
        if (health > static_cast<float>(clampedHealthThreshold())) return;
    }

    // Check if offhand already contains a totem
    const huditems::EquipmentStacks equipped = huditems::getEquipmentStacks(player);
    static const auto actorGetOffhandSlot = reinterpret_cast<const void* (*)(const void*)>(
        bedrocktools::memory::resolve(bedrocktools::memory::SignatureId::ActorGetOffhandSlot));

    void* offhandStack = equipped.offhand;
    void* actorOffhand = actorGetOffhandSlot ? const_cast<void*>(actorGetOffhandSlot(player)) : nullptr;
    if (!offhandStack && actorOffhand) {
        offhandStack = actorOffhand;
    }

    const bool offhandHasTotem = offhandStack && !isStackEmpty(offhandStack) && isTotem(offhandStack);
    if (offhandHasTotem) {
        // Player is already protected by the totem in the offhand slot
        return;
    }

    // Offhand needs a totem. Check if the player possesses a totem anywhere in inventory.
    const huditems::ContainerSlots inventory = huditems::playerInventory(player);
    if (!inventory) return;

    bool hasTotemInInventory = false;
    for (std::size_t i = 0; i < inventory.count; ++i) {
        void* s = inventory.stack(i);
        if (s && !isStackEmpty(s) && isTotem(s)) {
            hasTotemInInventory = true;
            break;
        }
    }

    if (!hasTotemInInventory) return;

    // In Minecraft Bedrock, the offhand slot can only be authoritatively modified on the server
    // via an ItemStackRequestPacket generated by the ContainerScreenController.
    // We trigger the inventory screen, which opens ContainerScreenController, executes the
    // slot selection to equip the totem to offhand, and immediately closes the screen.
    m_openedByAutoTotem = true;
    m_pendingClose = false;
    bedrocktools::launcher::openGameInventory();

    m_lastTotemTime = now;
    m_nextStepAt = now + std::chrono::milliseconds(std::max(clampedDelayMs(), 200));
}

void AutoTotemModule::stepScreen() {
    if (!enabled || !m_active || !m_controller) return;

    void* player = localPlayer();
    if (!player) return;

    const TimePoint now = Clock::now();
    if (now < m_nextStepAt) return;

    // If an equip transaction was issued and we're waiting for the brief delay to close the screen
    if (m_pendingClose) {
        m_pendingClose = false;
        if (m_openedByAutoTotem) {
            m_openedByAutoTotem = false;
            bedrocktools::launcher::closeGameScreen();
        }
        return;
    }

    const ContainerScreenController controller(m_controller);

    if (m_onlyWhenLowHealth) {
        const float health = playerHealth(player);
        if (health > static_cast<float>(clampedHealthThreshold())) {
            if (m_openedByAutoTotem) {
                m_openedByAutoTotem = false;
                bedrocktools::launcher::closeGameScreen();
            }
            return;
        }
    }

    // 1. Authoritative Offhand Equipping:
    // Check if the offhand slot already has a totem. If not, find a totem in hotbar/inventory
    // and transfer it to the offhand slot via controller.selectSlot().
    ItemStack offhandStack = controller.stack(offhandCollection(), 0);
    const bool offhandHasTotem = !offhandStack.empty() && isTotem(offhandStack.handle());

    if (!offhandHasTotem && (m_replaceOffhand || offhandStack.empty())) {
        int foundSlot = -1;
        InventorySource foundSource;
        for (int slot = 0; slot < InventorySlotCount; ++slot) {
            const InventorySource source = inventorySource(slot);
            if (!source.collection) continue;

            ItemStack stack = controller.stack(*source.collection, source.index);
            if (!stack.empty() && isTotem(stack.handle())) {
                foundSlot = slot;
                foundSource = source;
                break;
            }
        }

        if (foundSlot >= 0 && foundSource.collection) {
            const bool hadOffhand = !offhandStack.empty();
            if (controller.selectSlot(*foundSource.collection, foundSource.index)) {
                if (controller.selectSlot(offhandCollection(), 0)) {
                    if (hadOffhand) {
                        controller.selectSlot(*foundSource.collection, foundSource.index);
                    }
                    m_lastTotemTime = now;
                    m_nextStepAt = now + std::chrono::milliseconds(std::max(50, clampedDelayMs()));
                    if (m_openedByAutoTotem) {
                        m_pendingClose = true;
                    }
                    return;
                }
            }
        }
    }

    // If the screen was automatically opened by AutoTotem but nothing to equip (or already equipped),
    // close the screen cleanly so the player is not interrupted.
    if (m_openedByAutoTotem) {
        m_openedByAutoTotem = false;
        m_pendingClose = false;
        bedrocktools::launcher::closeGameScreen();
    }
}
