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

float playerHealth(void* player) {
    if (!player) return 20.0f;
    const auto playerAddr = reinterpret_cast<std::uintptr_t>(player);
    if (playerAddr < 0x1000 || (playerAddr % alignof(void*)) != 0) return 20.0f;

    auto extractHealthFromItem = [](const void* item) -> float {
        if (!item) return -1.0f;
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
    const auto synchedDataPtr = *reinterpret_cast<const std::uintptr_t*>(wrapperAddr);
    if (synchedDataPtr > 0x1000 && (synchedDataPtr % alignof(void*)) == 0) {
        const auto beginPtr = *reinterpret_cast<const std::uintptr_t*>(synchedDataPtr);
        const auto endPtr = *reinterpret_cast<const std::uintptr_t*>(synchedDataPtr + sizeof(void*));
        if (beginPtr > 0x1000 && endPtr >= beginPtr && (beginPtr % alignof(void*)) == 0) {
            const std::size_t count = (endPtr - beginPtr) / sizeof(void*);
            if (count > off::ActorDataIds::Health && count <= 256) {
                const auto itemPtr = reinterpret_cast<const void* const*>(beginPtr)[off::ActorDataIds::Health];
                const float h = extractHealthFromItem(itemPtr);
                if (h >= 0.0f) return h;
            }
        }
    }

    // Check 2: Actor::mEntityData as embedded std::vector
    const auto embedBegin = *reinterpret_cast<const std::uintptr_t*>(wrapperAddr);
    const auto embedEnd = *reinterpret_cast<const std::uintptr_t*>(wrapperAddr + sizeof(void*));
    if (embedBegin > 0x1000 && embedEnd >= embedBegin && (embedBegin % alignof(void*)) == 0) {
        const std::size_t count = (embedEnd - embedBegin) / sizeof(void*);
        if (count > off::ActorDataIds::Health && count <= 256) {
            const auto itemPtr = reinterpret_cast<const void* const*>(embedBegin)[off::ActorDataIds::Health];
            const float h = extractHealthFromItem(itemPtr);
            if (h >= 0.0f) return h;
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

    const float health = playerHealth(player);

    const huditems::EquipmentStacks equipped = huditems::getEquipmentStacks(player);
    static const auto actorGetOffhandSlot = reinterpret_cast<const void* (*)(const void*)>(
        bedrocktools::memory::resolve(bedrocktools::memory::SignatureId::ActorGetOffhandSlot));

    void* offhandStack = equipped.offhand;
    void* actorOffhand = actorGetOffhandSlot ? const_cast<void*>(actorGetOffhandSlot(player)) : nullptr;
    if (!offhandStack && actorOffhand) {
        offhandStack = actorOffhand;
    }

    const huditems::ContainerSlots inventory = huditems::playerInventory(player);
    if (!inventory) return;

    // Scan inventory for totems: locate in hotbar (0..8) and main inventory (9..35)
    int foundHotbarTotem = -1;
    int foundInvTotem = -1;
    void* anyTotemStack = nullptr;

    for (std::size_t i = 0; i < inventory.count; ++i) {
        void* s = inventory.stack(i);
        if (s && !isStackEmpty(s) && isTotem(s)) {
            if (!anyTotemStack) anyTotemStack = s;
            if (i < 9 && foundHotbarTotem < 0) {
                foundHotbarTotem = static_cast<int>(i);
            } else if (i >= 9 && foundInvTotem < 0) {
                foundInvTotem = static_cast<int>(i);
            }
        }
    }

    // 1. Primary Action: Ensure totem is present in offhand slot (visual & local equipment).
    // Copy the totem stack into the offhand slot without erasing the inventory/hotbar copy,
    // so the totem stays available in the hotbar for server-authoritative holding and pop.
    const bool offhandHasTotem = offhandStack && !isStackEmpty(offhandStack) && isTotem(offhandStack);
    if (!offhandHasTotem && anyTotemStack && offhandStack &&
        (m_replaceOffhand || isStackEmpty(offhandStack))) {
        std::memcpy(offhandStack, anyTotemStack, off::Inventory::ItemStackSize);
        if (actorOffhand && actorOffhand != offhandStack) {
            std::memcpy(actorOffhand, anyTotemStack, off::Inventory::ItemStackSize);
        }
    }

    // 2. Hotbar Restock: If hotbar has no totem but main inventory (9..35) does,
    // transfer one totem into an available hotbar slot so it can be held/popped.
    if (foundHotbarTotem < 0 && foundInvTotem >= 9 && inventory.count > 0) {
        int targetSlot = -1;
        for (int i = 0; i < 9 && i < static_cast<int>(inventory.count); ++i) {
            void* s = inventory.stack(i);
            if (!s || isStackEmpty(s)) {
                targetSlot = i;
                break;
            }
        }
        if (targetSlot < 0) targetSlot = 8; // fallback to the last hotbar slot

        void* hotbarTarget = inventory.stack(targetSlot);
        void* invSource = inventory.stack(foundInvTotem);
        if (hotbarTarget && invSource) {
            std::array<std::byte, off::Inventory::ItemStackSize> temp;
            std::memcpy(temp.data(), hotbarTarget, off::Inventory::ItemStackSize);
            std::memcpy(hotbarTarget, invSource, off::Inventory::ItemStackSize);
            std::memcpy(invSource, temp.data(), off::Inventory::ItemStackSize);
            foundHotbarTotem = targetSlot;
        }
    }

    // 3. Server-Authoritative Combat Equip:
    // In Minecraft Bedrock, holding a totem in the main hand triggers MobEquipmentPacket,
    // which the server recognizes 100% authoritatively so that when fatal damage is dealt,
    // the server pops the totem and revives the player.
    // - When "Only When Low Health" is enabled: switches to the totem as soon as health drops
    //   below or equal to the configured threshold (or below 10 HP).
    // - When "Only When Low Health" is disabled: always switches to/holds the totem so the player
    //   is continuously protected.
    const bool shouldEquip = !m_onlyWhenLowHealth ||
        health <= static_cast<float>(clampedHealthThreshold()) || health <= 10.0f;

    if (shouldEquip && foundHotbarTotem >= 0) {
        if (equipped.mainhand && !isStackEmpty(equipped.mainhand) && isTotem(equipped.mainhand)) {
            return;
        }

        bedrocktools::launcher::injectGameKey('1' + foundHotbarTotem);
        m_lastTotemTime = now;
        m_nextStepAt = now + std::chrono::milliseconds(clampedDelayMs());
    }
}

void AutoTotemModule::stepScreen() {
    if (!enabled || !m_active || !m_controller) return;

    void* player = localPlayer();
    if (!player) return;

    const TimePoint now = Clock::now();
    if (now < m_nextStepAt) return;

    const ContainerScreenController controller(m_controller);

    if (m_onlyWhenLowHealth) {
        const float health = playerHealth(player);
        if (health > static_cast<float>(clampedHealthThreshold())) return;
    }

    // 1. First priority: ensure offhand has a totem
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
                    m_nextStepAt = now + std::chrono::milliseconds(clampedDelayMs());
                    return;
                }
            }
        }
    }

    // 2. Second priority: ensure hotbar has at least one totem (if inventory has one)
    bool hotbarHasTotem = false;
    for (int i = 0; i < kHotbarSlotCount; ++i) {
        ItemStack stack = controller.stack(hotbarCollection(), i);
        if (!stack.empty() && isTotem(stack.handle())) {
            hotbarHasTotem = true;
            break;
        }
    }

    if (!hotbarHasTotem) {
        for (int i = 0; i < kMainInventorySlotCount; ++i) {
            ItemStack stack = controller.stack(inventoryCollection(), i);
            if (!stack.empty() && isTotem(stack.handle())) {
                if (controller.autoPlace(inventoryCollection(), i)) {
                    m_lastTotemTime = now;
                    m_nextStepAt = now + std::chrono::milliseconds(clampedDelayMs());
                    return;
                }
            }
        }
    }
}
