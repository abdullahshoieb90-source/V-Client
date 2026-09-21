#include "inventorymanager.hpp"

#include "cheststealer.hpp"
#include "core/GameHooks.hpp"
#include "launcher/KeyInjection.hpp"
#include "modules/hud/huditems.hpp"

#include <android/log.h>

#include <bedrocktools/events/EventBus.hpp>
#include <bedrocktools/sdk/Offsets.hpp>
#include <bedrocktools/sdk/client/ContainerScreenController.hpp>
#include <pl/ModMenu.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cstdarg>
#include <cstddef>
#include <cstdint>
#include <map>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

using Clock = std::chrono::steady_clock;
using TimePoint = Clock::time_point;

namespace off = bedrocktools::sdk::offsets;

using bedrocktools::sdk::ContainerScreenController;
using bedrocktools::sdk::ItemStack;

constexpr const char* kLogTag = "InvHelper";

void logLine(int priority, const char* format, ...) {
    std::va_list args;
    va_start(args, format);
    __android_log_vprint(priority, kLogTag, format, args);
    va_end(args);
}

constexpr int kMinDelayMs = 1;
constexpr int kMaxDelayMs = 1000;
constexpr int kPlayerSlots = 36;
constexpr int kHotbarSlots = 9;

constexpr const char* kInventoryCollection = "inventory_items";
constexpr const char* kHotbarCollection = "hotbar_items";
constexpr const char* kArmorCollection = "armor_items";
constexpr const char* kContainerCollection = ContainerScreenController::ContainerCollection;

constexpr int kOpenSettleMs = 500;
constexpr int kTouchQuietMs = 1000;
constexpr int kIdleIntervalMs = 500;
constexpr int kClosedIdleMs = 3000;
constexpr int kMaxMovesPerScreen = 64;
constexpr int kMaxFailedMoves = 3;
constexpr int kStatusHoldMs = 8000;

// The same Q the launcher's Quick Drop button sends. Letters are ASCII, which
// is the numbering KeyInjection documents and the hotbar buttons already use
// for the digit keys.
constexpr int kDropKey = 'Q';

void* localPlayer() {
    void* client = bedrocktools::core::gamehooks::clientInstance();
    if (!client) return nullptr;
    auto** vtable = *reinterpret_cast<void***>(client);
    if (!vtable) return nullptr;
    const auto getLocalPlayer = vtable[off::VTable::ClientInstanceGetLocalPlayer];
    if (!getLocalPlayer) return nullptr;
    return reinterpret_cast<void* (*)(void*)>(getLocalPlayer)(client);
}

std::uint64_t mix(std::uint64_t hash, std::uint64_t value) {
    hash ^= value + 0x9E3779B97F4A7C15ull + (hash << 6) + (hash >> 2);
    return hash;
}

std::uint64_t hashText(std::uint64_t hash, std::string_view text) {
    for (const char character : text) {
        hash ^= static_cast<unsigned char>(character);
        hash *= 1099511628211ull;
    }
    return hash;
}

bool screenSlotExists(void* controller, const std::string& collection, int index) {
    if (!controller || !ContainerScreenController::stacksReadable()) return false;
    try {
        const ContainerScreenController screen(controller);
        return screen.itemStack(collection, index) != nullptr;
    } catch (...) {
        return false;
    }
}

// --- Lumina InvHelper tables ------------------------------------------------
//
// Copied from InvHelperElement.kt. Identifiers are matched without their
// namespace because that is what ItemStack::rawNameId returns here.

constexpr std::string_view kBlacklist[] = {
    "dirt",
    "cobblestone_wall",
    "diorite",
    "andesite",
    "granite",
    "gravel",
    "sand",
    "rotten_flesh",
    "poisonous_potato",
    "spider_eye",
    "bone",
    "string",
    "leather",
    "feather",
    "egg",
    "snowball",
    "glass_bottle",
    "bowl",
};

constexpr std::string_view kBlockPriority[] = {
    "planks", "cobblestone", "stone", "wood", "log", "obsidian", "netherrack", "end_stone",
};

bool isBlacklisted(std::string_view name) {
    if (name.empty()) return false;
    for (const std::string_view item : kBlacklist) {
        if (name == item) return true;
    }
    return false;
}

// Pickaxe is checked before axe so "diamond_pickaxe" is not also an axe.
int toolTypeOf(std::string_view name) {
    if (name.empty()) return -1;
    if (name.find("sword") != std::string_view::npos) return 0;
    if (name.find("pickaxe") != std::string_view::npos) return 1;
    if (name.find("axe") != std::string_view::npos) return 2;
    if (name.find("shovel") != std::string_view::npos) return 3;
    return -1;
}

bool isAnyTool(std::string_view name) { return toolTypeOf(name) >= 0; }

int toolTier(std::string_view name) {
    if (name.find("netherite") != std::string_view::npos) return 6;
    if (name.find("diamond") != std::string_view::npos) return 5;
    if (name.find("iron") != std::string_view::npos) return 4;
    if (name.find("golden") != std::string_view::npos || name.find("gold") != std::string_view::npos) {
        return 3;
    }
    if (name.find("stone") != std::string_view::npos) return 2;
    if (name.find("wooden") != std::string_view::npos || name.find("wood") != std::string_view::npos) {
        return 1;
    }
    return 0;
}

int blockRank(std::string_view name) {
    if (name.empty()) return -1;
    int rank = 0;
    for (const std::string_view type : kBlockPriority) {
        if (name.find(type) != std::string_view::npos) return rank;
        ++rank;
    }
    return -1;
}

bool isPriorityBlock(std::string_view name, bool block) {
    return block && blockRank(name) >= 0;
}

} // namespace

// --- The module -------------------------------------------------------------

InventoryManagerModule::InventoryManagerModule()
    : Module("InvHelper",
             "Drops junk and puts your best tools and building blocks where you need them.") {}

InventoryManagerModule::~InventoryManagerModule() = default;

void InventoryManagerModule::debug(const char* format, ...) const {
    if (!m_debugLog) return;
    std::va_list args;
    va_start(args, format);
    __android_log_vprint(ANDROID_LOG_INFO, kLogTag, format, args);
    va_end(args);
}

void InventoryManagerModule::onInit() {
    using namespace bedrocktools::events;

    bus().subscribe<ScreenStateEvent>([this](auto& event) { onScreenState(event); });
    bus().subscribe<ContainerSlotSelectedEvent>([this](auto& event) { onSlotSelected(event); });
    bus().subscribe<ClientInstanceUpdateEvent>([this](auto&) { onUpdate(); });

    bedrocktools::huditems::initialize();

    logLine(ANDROID_LOG_WARN, "InvHelper: slot tap=%s, slot read=%s",
            ContainerScreenController::tapAvailable() ? "available" : "missing",
            ContainerScreenController::stacksReadable() ? "available" : "missing");
}

void InventoryManagerModule::onDisable() {
    endSession();
    m_dropUnavailable = false;
    if (m_statusSubmitted) {
        pl::modmenu::submitDrawCommands(moduleId, std::span<const pl::modmenu::DrawCommand>{});
        m_statusSubmitted = false;
    }
}

void InventoryManagerModule::loadConfig(const nlohmann::json& json) {
    Module::loadConfig(json);

    if (json.contains("delay") && json["delay"].is_number_integer()) {
        m_delayMs = std::clamp(json["delay"].get<int>(), kMinDelayMs, kMaxDelayMs);
    }
    if (json.contains("organizeTools") && json["organizeTools"].is_boolean()) {
        m_organizeTools = json["organizeTools"].get<bool>();
    }
    if (json.contains("organizeBlocks") && json["organizeBlocks"].is_boolean()) {
        m_organizeBlocks = json["organizeBlocks"].get<bool>();
    }
    if (json.contains("dropUseless") && json["dropUseless"].is_boolean()) {
        m_dropUseless = json["dropUseless"].get<bool>();
    }
    if (json.contains("debugLog") && json["debugLog"].is_boolean()) {
        m_debugLog = json["debugLog"].get<bool>();
    }
}

void InventoryManagerModule::saveConfig(nlohmann::json& json) {
    Module::saveConfig(json);
    json["delay"] = clampedDelayMs();
    json["organizeTools"] = m_organizeTools;
    json["organizeBlocks"] = m_organizeBlocks;
    json["dropUseless"] = m_dropUseless;
    json["debugLog"] = m_debugLog;
}

int InventoryManagerModule::clampedDelayMs() const {
    return std::clamp(m_delayMs, kMinDelayMs, kMaxDelayMs);
}

void InventoryManagerModule::onScreenState(const bedrocktools::events::ScreenStateEvent& event) {
    using namespace bedrocktools::events;

    if (event.screen == ScreenKind::Chat) {
        m_chatOpen = event.phase == ScreenPhase::Opened;
        return;
    }
    if (event.screen != ScreenKind::Container) return;

    if (event.phase == ScreenPhase::Closed) {
        m_containerOpen = false;
        if (m_active && (event.controller == m_controller || !event.controller)) endSession();
        return;
    }

    m_containerOpen = true;
    if (m_active && event.controller != m_controller) endSession();
    if (!enabled || !event.controller) return;
    beginSession(event.controller, kOpenSettleMs);
}

void InventoryManagerModule::onSlotSelected(const bedrocktools::events::ContainerSlotSelectedEvent& event) {
    if (!enabled || !event.controller || event.afterSelection) return;
    if (m_ownTap) return;
    m_lastTouchAt = Clock::now();

    const bool ownCollection = event.collectionName == kInventoryCollection ||
                               event.collectionName == kHotbarCollection ||
                               event.collectionName == kArmorCollection;
    if (!ownCollection) return;
    if (m_active && m_controller == event.controller) return;

    if (m_active) endSession();
    m_containerOpen = true;
    beginSession(event.controller, kTouchQuietMs);
    setStatus("working", "looking at your inventory");
}

void InventoryManagerModule::onUpdate() {
    if (!enabled) return;
    refreshStatus();
    if (Clock::now() < m_nextStepAt) return;
    if (m_active && m_stopped) return;
    if (m_chatOpen) {
        rescheduleIdle();
        return;
    }
    step();
}

void InventoryManagerModule::beginSession(void* controller, int settleMs) {
    m_controller = controller;
    m_active = controller != nullptr;
    m_layoutKnown = false;
    m_slots.clear();
    m_namesReadable = false;
    m_stopped = false;
    m_moves = 0;
    m_failedMoves = 0;
    m_lastView = InventoryView{};
    m_ownTap = false;
    m_settleWaits = 0;
    m_settleWarned = false;
    m_digestLogged = false;
    m_touchBlockedSince = TimePoint{};
    m_touchWarned = false;
    m_pendingDropSlot = -1;
    m_pendingDropCount = 0;
    m_pendingDropName.clear();
    m_openSettleUntil = Clock::now() + std::chrono::milliseconds(settleMs);
    reschedule();
}

void InventoryManagerModule::endSession() {
    m_active = false;
    m_controller = nullptr;
    m_layoutKnown = false;
    m_slots.clear();
    m_namesReadable = false;
    m_stopped = false;
    m_moves = 0;
    m_failedMoves = 0;
    m_lastView = InventoryView{};
    m_ownTap = false;
    m_statusUntil = Clock::now() + std::chrono::milliseconds(kStatusHoldMs);
}

void InventoryManagerModule::reschedule() {
    m_nextStepAt = Clock::now() + std::chrono::milliseconds(clampedDelayMs());
}

void InventoryManagerModule::rescheduleIdle() {
    const int pause = std::max(clampedDelayMs(), kIdleIntervalMs);
    m_nextStepAt = Clock::now() + std::chrono::milliseconds(pause);
}

InventoryManagerModule::SlotContent InventoryManagerModule::contentOf(void* stack) {
    SlotContent content;
    if (!stack) return content;
    const ItemStack item(stack);
    if (item.empty()) return content;
    content.filled = true;
    content.name = cheststealer::unqualifiedItemName(item.rawNameId());
    content.count = item.count();
    content.maxDamage = item.maxDamage();
    content.damage = item.damage();
    content.block = item.isBlock();
    return content;
}

InventoryManagerModule::SlotContent InventoryManagerModule::readScreenSlot(const SlotRef& slot) const {
    if (!m_controller || slot.index < 0 || slot.collection.empty()) return SlotContent{};
    try {
        const ContainerScreenController screen(m_controller);
        return contentOf(screen.itemStack(slot.collection, slot.index));
    } catch (...) {
        return SlotContent{};
    }
}

std::uint64_t InventoryManagerModule::fingerprintOf(const std::vector<SlotContent>& slots) {
    std::uint64_t hash = 0;
    for (const SlotContent& slot : slots) {
        hash = mix(hash, slot.filled ? 1u : 0u);
        if (!slot.filled) continue;
        hash = hashText(hash, slot.name);
        hash = mix(hash, static_cast<std::uint64_t>(slot.count));
        hash = mix(hash, static_cast<std::uint64_t>(slot.damage));
    }
    return hash;
}

std::string InventoryManagerModule::totalsOf(const std::vector<SlotContent>& slots) {
    std::map<std::pair<std::string, int>, long long> totals;
    for (const SlotContent& slot : slots) {
        if (!slot.filled) continue;
        totals[{slot.name, slot.damage}] += slot.count;
    }
    std::string result;
    for (const auto& [item, count] : totals) {
        result += item.first;
        result += '#';
        result += std::to_string(item.second);
        result += '=';
        result += std::to_string(count);
        result += ';';
    }
    return result;
}

InventoryManagerModule::InventoryView InventoryManagerModule::readView() const {
    InventoryView view;
    view.slots.assign(kPlayerSlots, SlotContent{});
    if (!m_controller || !m_layoutKnown) return view;
    for (int index = 0; index < kPlayerSlots; ++index) {
        view.slots[index] = readScreenSlot(m_slots[index]);
    }
    view.fingerprint = fingerprintOf(view.slots);
    view.totals = totalsOf(view.slots);
    view.valid = true;
    return view;
}

InventoryManagerModule::InventoryView InventoryManagerModule::readPlayerContainer(void* player) const {
    InventoryView view;
    view.slots.assign(kPlayerSlots, SlotContent{});
    const bedrocktools::huditems::ContainerSlots inventory = bedrocktools::huditems::playerInventory(player);
    if (!inventory || static_cast<int>(inventory.count) < kPlayerSlots) return view;
    for (int index = 0; index < kPlayerSlots; ++index) {
        view.slots[index] = contentOf(inventory.stack(static_cast<std::size_t>(index)));
    }
    view.fingerprint = fingerprintOf(view.slots);
    view.totals = totalsOf(view.slots);
    view.valid = true;
    return view;
}

bool InventoryManagerModule::layoutMatchesPlayer(void* player, const std::vector<SlotRef>& layout) {
    const InventoryView container = readPlayerContainer(player);
    if (!container.valid) return false;

    bool sawFilled = false;
    bool sawName = false;
    for (int index = 0; index < kPlayerSlots; ++index) {
        const SlotContent onScreen = readScreenSlot(layout[index]);
        const SlotContent& held = container.slots[index];
        if (onScreen.filled != held.filled) return false;
        if (!held.filled) continue;
        sawFilled = true;
        if (onScreen.count != held.count) return false;
        if (!onScreen.name.empty() && !held.name.empty() && onScreen.name != held.name) return false;
        if (!held.name.empty()) sawName = true;
    }
    m_namesReadable = sawFilled ? sawName : m_namesReadable;
    return true;
}

bool InventoryManagerModule::recognizeScreen(void* player) {
    if (!ContainerScreenController::stacksReadable()) {
        m_stopped = true;
        setStatus("stopped", "this build cannot read a slot");
        logLine(ANDROID_LOG_WARN, "InvHelper: this build does not expose the slot read");
        return false;
    }

    bool armorBound = false;
    for (int slot = 0; slot < 4; ++slot) {
        if (screenSlotExists(m_controller, kArmorCollection, slot)) {
            armorBound = true;
            break;
        }
    }
    const bool containerBound = screenSlotExists(m_controller, kContainerCollection, 0);
    if (!armorBound || containerBound) {
        debug("InvHelper: screen ignored (armor_items=%s, container_items=%s)",
              armorBound ? "bound" : "not-bound", containerBound ? "bound" : "not-bound");
        endSession();
        return false;
    }

    if (!ContainerScreenController::tapAvailable()) {
        m_stopped = true;
        setStatus("stopped", "this build has no slot tap");
        logLine(ANDROID_LOG_WARN, "InvHelper: this build does not expose the slot tap");
        return false;
    }

    const InventoryView container = readPlayerContainer(player);
    if (!container.valid) {
        reschedule();
        return false;
    }
    int filled = 0;
    for (const SlotContent& slot : container.slots) {
        if (slot.filled) ++filled;
    }
    if (filled == 0) {
        setStatus("working", "waiting for something in the inventory");
        rescheduleIdle();
        return false;
    }

    std::vector<SlotRef> candidates[2];
    for (std::vector<SlotRef>& layout : candidates) layout.resize(kPlayerSlots);
    for (int index = 0; index < kPlayerSlots; ++index) {
        SlotRef& slot = candidates[0][index];
        slot.playerIndex = index;
        slot.collection = kInventoryCollection;
        slot.index = index;
    }
    for (int index = 0; index < kPlayerSlots; ++index) {
        SlotRef& slot = candidates[1][index];
        slot.playerIndex = index;
        if (index < kHotbarSlots) {
            slot.collection = kHotbarCollection;
            slot.index = index;
        } else {
            slot.collection = kInventoryCollection;
            slot.index = index - kHotbarSlots;
        }
    }

    for (std::vector<SlotRef>& layout : candidates) {
        if (!layoutMatchesPlayer(player, layout)) continue;
        m_slots = std::move(layout);
        m_layoutKnown = true;
        logLine(ANDROID_LOG_WARN, "InvHelper: inventory screen taken over (%s, identifiers=%s)",
                m_slots[0].collection == kHotbarCollection ? "hotbar_items + inventory_items"
                                                            : "inventory_items x36",
                m_namesReadable ? "readable" : "unreadable");
        if (!m_namesReadable) {
            m_stopped = true;
            setStatus("stopped", "this build does not let the module read item identifiers");
            logLine(ANDROID_LOG_WARN,
                    "InvHelper: this build does not let the module read item identifiers");
            return false;
        }
        return true;
    }

    endSession();
    return false;
}

// --- Planning (Lumina InvHelper) --------------------------------------------

InventoryManagerModule::Plan InventoryManagerModule::planDropStage(const InventoryView& view) const {
    Plan plan;
    if (!m_dropUseless || m_dropUnavailable || !view.valid) return plan;

    // Stage junk in the grid onto an empty hotbar slot so the closed-inventory
    // path can throw it with Q. Tools keep the first four slots when they are
    // being organized; staging uses the right-hand ones.
    const int firstHotbar = m_organizeTools ? 4 : 0;
    int emptyHotbar = -1;
    for (int slot = kHotbarSlots - 1; slot >= firstHotbar; --slot) {
        if (!view.slots[slot].filled) {
            emptyHotbar = slot;
            break;
        }
    }
    if (emptyHotbar < 0) return plan;

    for (int slot = kHotbarSlots; slot < kPlayerSlots; ++slot) {
        const SlotContent& item = view.slots[slot];
        if (!item.filled || !isBlacklisted(item.name)) continue;
        plan.kind = Plan::Kind::Swap;
        plan.source = slot;
        plan.target = emptyHotbar;
        plan.name = item.name;
        plan.count = item.count;
        return plan;
    }
    return plan;
}

InventoryManagerModule::Plan InventoryManagerModule::planOrganizeTools(const InventoryView& view) const {
    Plan plan;
    if (!m_organizeTools || !view.valid) return plan;

    bool placed[4] = {};
    for (int hotbar = 0; hotbar < kHotbarSlots; ++hotbar) {
        const SlotContent& there = view.slots[hotbar];
        if (!there.filled) continue;
        const int already = toolTypeOf(there.name);
        if (already >= 0) placed[already] = true;
    }

    for (int type = 0; type < 4; ++type) {
        if (placed[type]) continue;

        int bestSlot = -1;
        int bestTier = -1;
        for (int slot = kHotbarSlots; slot < kPlayerSlots; ++slot) {
            const SlotContent& item = view.slots[slot];
            if (!item.filled || toolTypeOf(item.name) != type) continue;
            const int tier = toolTier(item.name);
            if (tier > bestTier) {
                bestTier = tier;
                bestSlot = slot;
            }
        }
        if (bestSlot < 0) continue;

        int target = -1;
        for (int hotbar = 0; hotbar < kHotbarSlots; ++hotbar) {
            const SlotContent& there = view.slots[hotbar];
            if (!there.filled || !isAnyTool(there.name)) {
                target = hotbar;
                break;
            }
        }
        if (target < 0 || target == bestSlot) continue;

        plan.kind = Plan::Kind::Swap;
        plan.source = bestSlot;
        plan.target = target;
        plan.name = view.slots[bestSlot].name;
        plan.count = view.slots[bestSlot].count;
        return plan;
    }
    return plan;
}

InventoryManagerModule::Plan InventoryManagerModule::planOrganizeBlocks(const InventoryView& view) const {
    Plan plan;
    if (!m_organizeBlocks || !view.valid) return plan;

    // Walk the grid from the front, the way Lumina's targetSlot does: a slot
    // that already holds a priority block is left alone, the next type lands
    // in the first slot that does not.
    int target = kHotbarSlots;
    for (const std::string_view type : kBlockPriority) {
        int bestSlot = -1;
        int bestCount = -1;
        for (int slot = kHotbarSlots; slot < kPlayerSlots; ++slot) {
            const SlotContent& item = view.slots[slot];
            if (!item.filled || !item.block) continue;
            if (item.name.find(type) == std::string_view::npos) continue;
            if (item.count > bestCount) {
                bestCount = item.count;
                bestSlot = slot;
            }
        }
        if (bestSlot < 0) continue;

        while (target < kPlayerSlots && target != bestSlot &&
               isPriorityBlock(view.slots[target].name, view.slots[target].block)) {
            ++target;
        }
        if (target >= kPlayerSlots) break;
        if (target == bestSlot) {
            ++target;
            continue;
        }

        plan.kind = Plan::Kind::Swap;
        plan.source = bestSlot;
        plan.target = target;
        plan.name = view.slots[bestSlot].name;
        plan.count = view.slots[bestSlot].count;
        return plan;
    }
    return plan;
}

InventoryManagerModule::Plan InventoryManagerModule::planDropHotbar(const InventoryView& view) const {
    Plan plan;
    if (!m_dropUseless || m_dropUnavailable || !view.valid) return plan;
    for (int slot = 0; slot < kHotbarSlots; ++slot) {
        const SlotContent& item = view.slots[slot];
        if (!item.filled || !isBlacklisted(item.name)) continue;
        plan.kind = Plan::Kind::DropHotbar;
        plan.source = slot;
        plan.name = item.name;
        plan.count = item.count;
        return plan;
    }
    return plan;
}

// --- Moving -----------------------------------------------------------------

bool InventoryManagerModule::tapSlot(const SlotRef& slot) {
    if (!m_controller || slot.index < 0 || slot.collection.empty()) return false;
    try {
        const ContainerScreenController screen(m_controller);
        return screen.selectSlot(slot.collection, slot.index);
    } catch (...) {
        return false;
    }
}

bool InventoryManagerModule::putBack(int playerIndex, const InventoryView& expected) {
    for (int attempt = 0; attempt < 2; ++attempt) {
        const InventoryView now = readView();
        if (!now.valid || now.totals == expected.totals) return now.valid;

        int destination = playerIndex;
        if (destination < 0 || destination >= kPlayerSlots || now.slots[destination].filled) {
            destination = -1;
            for (int index = 0; index < kPlayerSlots; ++index) {
                if (!now.slots[index].filled) {
                    destination = index;
                    break;
                }
            }
            if (destination < 0) destination = playerIndex;
        }
        if (destination < 0 || destination >= kPlayerSlots) return false;
        debug("InvHelper: putting the cursor stack back into slot %d", destination);
        if (!tapSlot(m_slots[destination])) return false;
    }
    const InventoryView after = readView();
    return after.valid && after.totals == expected.totals;
}

void InventoryManagerModule::failMove(const char* reason) {
    ++m_failedMoves;
    logLine(ANDROID_LOG_WARN, "InvHelper: %s (move %d of %d)", reason, m_failedMoves, kMaxFailedMoves);
    if (m_failedMoves >= kMaxFailedMoves) {
        m_stopped = true;
        setStatus("stopped", reason);
    } else {
        setStatus("working", reason);
    }
}

void InventoryManagerModule::performSwap(const Plan& plan, const InventoryView& before) {
    if (!ContainerScreenController::tapAvailable()) {
        m_stopped = true;
        setStatus("stopped", "this build has no slot tap");
        return;
    }
    if (plan.source < 0 || plan.target < 0 || plan.source == plan.target) return;
    if (plan.source >= kPlayerSlots || plan.target >= kPlayerSlots) return;

    const SlotRef& source = m_slots[plan.source];
    const SlotRef& target = m_slots[plan.target];
    const SlotContent sourceBefore = before.slots[plan.source];
    const SlotContent targetBefore = before.slots[plan.target];
    if (!sourceBefore.filled) return;

    struct OwnTapScope {
        InventoryManagerModule* self;
        explicit OwnTapScope(InventoryManagerModule* module) : self(module) { self->m_ownTap = true; }
        ~OwnTapScope() { self->m_ownTap = false; }
    } ownTap(this);

    debug("InvHelper: move %s x%d from slot %d to slot %d", plan.name.c_str(), plan.count,
          plan.source, plan.target);

    if (!tapSlot(source)) {
        m_stopped = true;
        setStatus("stopped", "the slot tap could not be made");
        return;
    }

    const InventoryView afterPick = readView();
    if (!afterPick.valid) {
        m_stopped = true;
        setStatus("stopped", "the inventory could not be read back");
        return;
    }
    if (afterPick.sameAs(before)) {
        m_stopped = true;
        setStatus("stopped", "this build does not pick items up on a tap");
        logLine(ANDROID_LOG_WARN, "InvHelper: tapping %s[%d] changed nothing",
                source.collection.c_str(), source.index);
        return;
    }
    if (afterPick.totals == before.totals) {
        m_stopped = true;
        setStatus("stopped", "this build moves items on a tap of its own");
        return;
    }
    if (!afterPick.slots[plan.target].sameAs(targetBefore)) {
        if (!putBack(plan.source, before)) {
            m_stopped = true;
            setStatus("stopped", "an item is on your cursor - tap a slot to put it down", true);
            return;
        }
        failMove("the destination slot changed while it was being moved to");
        return;
    }

    if (!tapSlot(target)) {
        if (!putBack(plan.source, before)) {
            m_stopped = true;
            setStatus("stopped", "an item is on your cursor - tap a slot to put it down", true);
        }
        m_stopped = true;
        setStatus("stopped", "the second tap could not be made");
        return;
    }

    InventoryView afterPut = readView();
    if (!afterPut.valid) {
        m_stopped = true;
        setStatus("stopped", "the inventory could not be read back");
        return;
    }

    bool landed = false;
    if (!targetBefore.filled) {
        landed = afterPut.totals == before.totals &&
                 afterPut.slots[plan.target].sameAs(sourceBefore) &&
                 !afterPut.slots[plan.source].filled;
    } else if (afterPut.slots[plan.source].filled) {
        if (!putBack(plan.source, before)) {
            m_stopped = true;
            setStatus("stopped", "an item is on your cursor - tap a slot to put it down", true);
            return;
        }
    } else {
        if (!tapSlot(source)) {
            m_stopped = true;
            setStatus("stopped", "an item is on your cursor - tap a slot to put it down", true);
            return;
        }
        afterPut = readView();
        landed = afterPut.valid && afterPut.totals == before.totals &&
                 afterPut.slots[plan.target].sameAs(sourceBefore) &&
                 afterPut.slots[plan.source].sameAs(targetBefore);
        if (!landed && !putBack(plan.source, before)) {
            m_stopped = true;
            setStatus("stopped", "an item is on your cursor - tap a slot to put it down", true);
            return;
        }
    }

    if (!landed) {
        const InventoryView now = readView();
        if (now.valid && now.totals != before.totals && !putBack(plan.source, before)) {
            m_stopped = true;
            setStatus("stopped", "an item is on your cursor - tap a slot to put it down", true);
            return;
        }
        failMove("the swap did not land");
        return;
    }

    ++m_moves;
    m_failedMoves = 0;
    debug("InvHelper: moved %s", plan.name.c_str());
    setStatus("working", "moved " + plan.name);
    m_lastView = readView();
    reschedule();
}

void InventoryManagerModule::performDrop(const Plan& plan, const InventoryView& before) {
    if (plan.source < 0 || plan.source >= kHotbarSlots) return;

    const int hotbarKey = '1' + plan.source;
    debug("InvHelper: dropping %s x%d from hotbar %d (key %c, then Q)", plan.name.c_str(),
          plan.count, plan.source, static_cast<char>(hotbarKey));

    if (!bedrocktools::launcher::injectGameKey(hotbarKey)) {
        logLine(ANDROID_LOG_WARN, "InvHelper: could not select hotbar slot %d", plan.source);
        failMove("could not select the hotbar slot");
        return;
    }
    if (!bedrocktools::launcher::injectGameKey(kDropKey)) {
        m_dropUnavailable = true;
        setStatus("stopped", "this build does not drop on Q");
        logLine(ANDROID_LOG_WARN, "InvHelper: Q could not be injected; Drop Useless Items is left alone");
        return;
    }

    // Judge on the next step: the drop is an input the game applies itself.
    m_lastView = before;
    m_lastView.slots[plan.source].count = before.slots[plan.source].count; // unchanged until judged
    setStatus("working", "dropping " + plan.name);
    ++m_moves;
    reschedule();
}

void InventoryManagerModule::step() {
    void* player = localPlayer();
    if (!player) {
        reschedule();
        return;
    }

    if (m_containerOpen && m_active && !m_layoutKnown) {
        if (Clock::now() < m_openSettleUntil) {
            reschedule();
            return;
        }
        if (!recognizeScreen(player)) {
            // A chest or an unrecognized screen: do not Q-drop through it.
            rescheduleIdle();
            return;
        }
        setStatus("working", "looking at your inventory");
        reschedule();
        return;
    }

    if (m_layoutKnown && m_active) {
        stepOpen(player);
        return;
    }

    if (!m_containerOpen && !m_chatOpen) {
        stepClosed(player);
        return;
    }
    rescheduleIdle();
}

void InventoryManagerModule::stepOpen(void* player) {
    const TimePoint now = Clock::now();

    const InventoryView container = readPlayerContainer(player);
    if (!container.valid) {
        reschedule();
        return;
    }
    if (!layoutMatchesPlayer(player, m_slots)) {
        m_layoutKnown = false;
        m_slots.clear();
        m_lastView = InventoryView{};
        if (!recognizeScreen(player)) return;
        setStatus("working", "looking at your inventory");
        reschedule();
        return;
    }
    if (!m_namesReadable) {
        m_stopped = true;
        setStatus("stopped", "this build does not let the module read item identifiers");
        return;
    }

    const InventoryView view = readView();
    if (!view.valid) {
        endSession();
        return;
    }

    if (!view.sameAs(m_lastView)) {
        m_lastView = view;
        debug("InvHelper: the inventory changed; waiting for it to settle");
        if (++m_settleWaits >= 8 && !m_settleWarned) {
            m_settleWarned = true;
            logLine(ANDROID_LOG_WARN, "InvHelper: the inventory keeps changing");
            setStatus("waiting", "the inventory keeps changing");
        }
        reschedule();
        return;
    }
    m_settleWaits = 0;
    m_settleWarned = false;

    if (now < m_openSettleUntil) {
        reschedule();
        return;
    }
    if (now - m_lastTouchAt < std::chrono::milliseconds(kTouchQuietMs)) {
        if (m_touchBlockedSince == TimePoint{}) m_touchBlockedSince = now;
        if (now - m_touchBlockedSince > std::chrono::seconds(3)) {
            if (!m_touchWarned) {
                m_touchWarned = true;
                logLine(ANDROID_LOG_WARN, "InvHelper: the screen keeps reporting slot selections; carrying on");
            }
        } else {
            setStatus(m_statusState.empty() ? "working" : m_statusState,
                      "waiting for you to stop tapping");
            reschedule();
            return;
        }
    } else {
        m_touchBlockedSince = TimePoint{};
        m_touchWarned = false;
    }

    Plan plan = planDropStage(view);
    if (plan.kind == Plan::Kind::None) plan = planOrganizeTools(view);
    if (plan.kind == Plan::Kind::None) plan = planOrganizeBlocks(view);

    if (plan.kind == Plan::Kind::None) {
        if (!m_digestLogged) {
            m_digestLogged = true;
            logDigest(view);
        }
        setStatus("tidy", "nothing left to organize");
        rescheduleIdle();
        return;
    }

    if (m_moves >= kMaxMovesPerScreen) {
        m_stopped = true;
        setStatus("stopped", "too many moves for one screen");
        return;
    }
    performSwap(plan, view);
}

void InventoryManagerModule::stepClosed(void* player) {
    if (!m_dropUseless || m_dropUnavailable) {
        m_nextStepAt = Clock::now() + std::chrono::milliseconds(kClosedIdleMs);
        return;
    }

    const InventoryView view = readPlayerContainer(player);
    if (!view.valid) {
        reschedule();
        return;
    }

    // A drop issued last step is judged here: the slot should hold less (or
    // nothing) of the same junk. Anything else means Q did not drop.
    if (m_pendingDropSlot >= 0 && m_pendingDropSlot < kHotbarSlots) {
        const int slot = m_pendingDropSlot;
        const SlotContent& after = view.slots[slot];
        const bool gone = !after.filled || after.name != m_pendingDropName ||
                          after.count < m_pendingDropCount;
        m_pendingDropSlot = -1;
        if (gone) {
            debug("InvHelper: dropped %s from hotbar %d", m_pendingDropName.c_str(), slot);
            setStatus("working", "dropped " + m_pendingDropName);
            m_failedMoves = 0;
        } else {
            m_dropUnavailable = true;
            setStatus("stopped", "this build does not drop on Q");
            logLine(ANDROID_LOG_WARN,
                    "InvHelper: Q did not drop hotbar slot %d; Drop Useless Items is left alone",
                    slot);
            return;
        }
    }

    const Plan plan = planDropHotbar(view);
    if (plan.kind == Plan::Kind::None) {
        m_nextStepAt = Clock::now() + std::chrono::milliseconds(kClosedIdleMs);
        return;
    }

    m_pendingDropSlot = plan.source;
    m_pendingDropCount = plan.count;
    m_pendingDropName = plan.name;
    performDrop(plan, view);
}

void InventoryManagerModule::logDigest(const InventoryView& view) const {
    int filled = 0;
    int junk = 0;
    int tools = 0;
    std::string sample;
    for (int index = 0; index < kPlayerSlots; ++index) {
        const SlotContent& slot = view.slots[index];
        if (!slot.filled) continue;
        ++filled;
        if (isBlacklisted(slot.name)) ++junk;
        if (isAnyTool(slot.name)) ++tools;
        if (sample.size() < 200) {
            if (!sample.empty()) sample += ", ";
            sample += slot.name.empty() ? std::string("(no identifier)") : slot.name;
        }
    }
    logLine(ANDROID_LOG_WARN, "InvHelper: %d filled, %d junk, %d tools [%s]", filled, junk, tools,
            sample.c_str());
}

void InventoryManagerModule::setStatus(const std::string& state, const std::string& action, bool critical) {
    m_statusState = state;
    m_statusAction = action;
    m_statusCritical = critical;
    m_statusUntil = Clock::now() + std::chrono::milliseconds(kStatusHoldMs);
    m_statusSubmitted = false;
}

void InventoryManagerModule::refreshStatus() {
    const bool wanted = (m_debugLog || m_statusCritical) && !m_statusState.empty() &&
                        Clock::now() < m_statusUntil;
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

    add("InvHelper: " + m_statusState, m_statusCritical ? 0xFFFF6B57u : 0xFFFFD24Du, 36.0f);
    if (!m_statusAction.empty()) add(m_statusAction, 0xFFFFFFFFu, 51.0f);

    pl::modmenu::submitDrawCommands(moduleId, std::span<const pl::modmenu::DrawCommand>(commands.data(), count));
    m_statusSubmitted = true;
}
