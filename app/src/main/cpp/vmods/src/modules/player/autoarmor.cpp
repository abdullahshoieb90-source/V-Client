#include "autoarmor.hpp"

#include "../hud/huditems.hpp"
#include "core/GameHooks.hpp"

#include <bedrocktools/events/EventBus.hpp>
#include <bedrocktools/sdk/Memory.hpp>
#include <bedrocktools/sdk/Offsets.hpp>
#include <bedrocktools/sdk/client/ContainerScreenController.hpp>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>

namespace {

using Clock = std::chrono::steady_clock;
using TimePoint = Clock::time_point;

namespace off = bedrocktools::sdk::offsets;

using bedrocktools::sdk::ContainerScreenController;
using bedrocktools::sdk::ItemStack;

namespace huditems = bedrocktools::huditems;

constexpr int kMinDelayMs = 1;
constexpr int kMaxDelayMs = 1000;

// How often a session with nothing left to improve looks at the inventory
// again while the screen stays open - new armor picked up or crafted is then
// equipped too.
constexpr auto kIdleInterval = std::chrono::milliseconds(250);

// A requested move is judged on the step after it, so the step must wait at
// least this long after moving: judging sooner mistakes a swap that is still
// on its server round trip for a move that went elsewhere.
constexpr int kMoveSettleMs = 250;

// How long a slot whose move did not equip stays skipped before it is tried
// again. A refused slot is retried instead of staying dead, while lag only
// delays the piece by a moment.
constexpr auto kBlockedRetry = std::chrono::milliseconds(5000);

// The score gain a candidate must have over the equipped piece before it is
// moved; keeps float rounding from equipping an equal piece back and forth.
constexpr float kMinGain = 0.01f;

const std::string& inventoryCollection() {
    static const std::string collection("inventory_items");
    return collection;
}

const std::string& hotbarCollection() {
    static const std::string collection("hotbar_items");
    return collection;
}

constexpr int kHotbarSlotCount = 9;
constexpr int kMainInventorySlotCount = 27;

// ContainerScreenController follows the names used by Bedrock's inventory
// screen: hotbar_items is the player's slots 0..8, while inventory_items is
// the main inventory's slots 9..35 and is indexed from zero. Keep the logical
// slot number separate from the collection index; passing the logical number
// directly to inventory_items skips or misreads items in the real game.
struct InventorySource {
    const std::string* collection = nullptr;
    int index = -1;
};

InventorySource inventorySource(const int logicalSlot) {
    if (logicalSlot < 0 || logicalSlot >= kHotbarSlotCount + kMainInventorySlotCount) return {};
    if (logicalSlot < kHotbarSlotCount) return {&hotbarCollection(), logicalSlot};
    return {&inventoryCollection(), logicalSlot - kHotbarSlotCount};
}

const std::string& armorCollection() {
    static const std::string collection("armor_items");
    return collection;
}

const std::string& offhandCollection() {
    static const std::string collection("offhand_items");
    return collection;
}

const std::string& containerCollection() {
    // The external container's own grid (the chest side of the screen). The
    // module never moves into it; a session that shows anything in it is a
    // screen the block-use arm never matched and is dropped.
    static const std::string collection(ContainerScreenController::ContainerCollection);
    return collection;
}

std::uint64_t controllerId(void* controller) {
    return static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(controller));
}

std::string toLower(std::string_view text) {
    std::string result;
    result.reserve(text.size());
    for (const char character : text) {
        result.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(character))));
    }
    return result;
}

// The identifier without its namespace, lowercase. Empty when the name cannot
// be resolved in this game build; every armor check then fails closed.
std::string armorNameOf(const ItemStack& stack) {
    if (stack.empty()) return {};
    // Own the string before taking a view of it: rawNameId returns by value.
    const std::string raw = stack.rawNameId();
    std::string_view name = raw;
    if (name.empty() || name.size() > 64) return {};
    const auto separator = name.rfind(':');
    if (separator != std::string_view::npos) name.remove_prefix(separator + 1);
    return toLower(name);
}

AutoArmorModule::ArmorIdentity identify(const ItemStack& stack) {
    AutoArmorModule::ArmorIdentity identity;
    identity.empty = stack.empty();
    if (identity.empty) return identity;
    identity.name = armorNameOf(stack);
    identity.damage = huditems::stackDamage(stack.handle());
    return identity;
}

// The four slots the module equips, recognized exactly like the original does:
// by the identifier suffix. All vanilla material variants (and future ones
// that follow the same naming) share these suffixes. Wearables outside the
// ordinary armor slots - horse/wolf armor, elytra, pumpkins, mob heads - do
// not match and are never touched.
int armorTypeFromName(std::string_view name) {
    if (name.ends_with("_helmet")) return 0;
    if (name.ends_with("_chestplate")) return 1;
    if (name.ends_with("_leggings")) return 2;
    if (name.ends_with("_boots")) return 3;
    return -1;
}

constexpr int kMaterialCount = 6;

enum Material {
    Leather = 0,
    Chainmail,
    Iron,
    Gold,
    Diamond,
    Netherite,
    MaterialNone = -1,
};

int materialFromName(std::string_view name) {
    if (name.find("leather") != std::string_view::npos) return Leather;
    if (name.find("chainmail") != std::string_view::npos) return Chainmail;
    if (name.find("iron") != std::string_view::npos) return Iron;
    if (name.find("gold") != std::string_view::npos) return Gold;
    if (name.find("diamond") != std::string_view::npos) return Diamond;
    if (name.find("netherite") != std::string_view::npos) return Netherite;
    return MaterialNone;
}

// Base protection points per material and slot - the original's table (its
// armorSlotProtection map), used ×10 in the score like there. The material
// column order matches the Material enum.
constexpr int kArmorTypes = 4;
constexpr int kBaseProtection[kArmorTypes][kMaterialCount] = {
    {1, 2, 2, 2, 3, 3}, // helmet
    {3, 5, 6, 5, 8, 8}, // chestplate
    {2, 4, 5, 3, 6, 6}, // leggings
    {1, 1, 2, 1, 3, 3}, // boots
};

// How good one armor piece is, in the original's units: material protection
// times ten, plus up to five points for the remaining durability (a piece
// with no damage and one whose durability cannot be read both count as full,
// exactly like the original's durabilityPercent). The original's enchantment
// points are left out - see the class comment.
float armorScore(const ItemStack& stack, const int type) {
    if (stack.empty()) return 0.0f;

    const std::string name = armorNameOf(stack);
    if (name.empty()) return 0.0f;

    float score = 0.0f;
    const int material = materialFromName(name);
    if (material != MaterialNone) {
        score += 10.0f * kBaseProtection[type][material];
    }

    const int damage = huditems::stackDamage(stack.handle());
    if (damage > 0) {
        const int maxDamage = stack.maxDamage();
        if (maxDamage > 0) {
            const float remaining = static_cast<float>(maxDamage - damage) / static_cast<float>(maxDamage);
            score += 5.0f * std::clamp(remaining, 0.0f, 1.0f);
        } else {
            score += 5.0f;
        }
    } else {
        score += 5.0f;
    }
    return score;
}

// The stack of one logical player-inventory slot. The source collection and
// its local index must stay paired for the later auto-place call as well.
ItemStack inventoryStack(const ContainerScreenController& controller, const int slot) {
    const InventorySource source = inventorySource(slot);
    if (!source.collection) return ItemStack{};
    return ItemStack(controller.itemStack(*source.collection, source.index));
}

// True when no external container is shown: no slot of the container
// collection holds an item. The player's own inventory never binds one, so a
// session that shows anything here is a screen the block-use arm never
// matched (a very slow round trip, or a container the server opened on its
// own) and is dropped.
bool screenShowsNoItems(const ContainerScreenController& controller) {
    const std::string& collection = containerCollection();
    for (int slot = 0; slot < ContainerScreenController::MaxContainerSlots; ++slot) {
        if (!controller.stack(collection, slot).empty()) return false;
    }
    return true;
}

// ClientInstance::getLocalPlayer through the vtable - the same accessor the
// ChestStealer port uses, so the player is read the way the HUD modules read
// it instead of being stored across events.
void* localPlayer() {
    void* client = bedrocktools::core::gamehooks::clientInstance();
    if (!client) return nullptr;
    auto** vtable = *reinterpret_cast<void***>(client);
    if (!vtable) return nullptr;
    const auto getLocalPlayer = vtable[off::VTable::ClientInstanceGetLocalPlayer];
    if (!getLocalPlayer) return nullptr;
    return reinterpret_cast<void* (*)(void*)>(getLocalPlayer)(client);
}

} // namespace

AutoArmorModule::AutoArmorModule()
    : Module("AutoArmor",
             "Equips your best armor. Open your inventory and tap an armor or offhand slot.") {}

AutoArmorModule::~AutoArmorModule() = default;

void AutoArmorModule::onInit() {
    huditems::initialize();

    using namespace bedrocktools::events;

    // A block was used; the screen that follows belongs to it and stays off
    // limits. Also ends a live session: a tap means no modal screen can still
    // be open, so the session's controller would be stale.
    bus().subscribe<GameModeActionEvent>([this](auto& event) { onGameModeAction(event); });

    // The screen itself: which controller is open, and when it goes away.
    bus().subscribe<ScreenStateEvent>([this](auto& event) { onScreenState(event); });

    // Tapping an armor or offhand slot proves the own inventory is open and
    // hands over its controller, so each such tap equips the next best piece.
    bus().subscribe<ContainerSlotSelectedEvent>([this](auto& event) { onContainerSlotSelected(event); });

    // Equipping: paced on the game's own update, which runs every frame on the
    // main thread, the thread the container screen is touched on.
    bus().subscribe<ClientInstanceUpdateEvent>([this](auto&) { step(); });
}

void AutoArmorModule::onDisable() {
    resetSession();
}

void AutoArmorModule::loadConfig(const nlohmann::json& json) {
    Module::loadConfig(json);
    if (json.contains("delay")) m_delayMs = std::clamp(json["delay"].get<int>(), kMinDelayMs, kMaxDelayMs);
}

void AutoArmorModule::saveConfig(nlohmann::json& json) {
    Module::saveConfig(json);
    json["delay"] = clampedDelayMs();
}

int AutoArmorModule::clampedDelayMs() const {
    return std::clamp(m_delayMs, kMinDelayMs, kMaxDelayMs);
}

std::int64_t AutoArmorModule::nowMs() const {
    return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now().time_since_epoch()).count();
}

void AutoArmorModule::onGameModeAction(const bedrocktools::events::GameModeActionEvent& event) {
    // The mode behind every action, tracked even while disabled so the tap
    // path knows it from the first tap after enabling.
    m_lastActionSurvival = (event.modeKind == bedrocktools::events::GameModeType::SurvivalMode);
    if (!enabled) return;
    // Any block use may open a screen that holds an external container (chest,
    // crafting table, anvil, ...). The player's own inventory never opens this
    // way, so a live arm marks the screen that follows as not ours.
    if (event.action != bedrocktools::events::GameModeAction::UseItemOn) return;
    if (m_policy.onUseItemOn(nowMs())) clearSessionData();
}

void AutoArmorModule::onContainerSlotSelected(const bedrocktools::events::ContainerSlotSelectedEvent& event) {
    if (!enabled) return;
    // React once the tap itself applied, so the scan sees the screen the tap
    // left behind. The tap is never cancelled or otherwise disturbed.
    if (!event.afterSelection) return;
    if (!event.controller) return;
    // Only the collections the player's own inventory screen binds. The
    // shared inventory/hotbar grids also exist on chest screens (where a move
    // would go into the chest), and the crafting grids also exist on the
    // crafting table screen, so none of those may trigger a move.
    if (event.collectionName != armorCollection() && event.collectionName != offhandCollection()) return;
    // A move already in flight is judged by the update step; never stack two
    // moves, and keep the shared pacing so session and tap moves never race.
    if (m_pending) return;
    const TimePoint now = Clock::now();
    if (now < m_nextStepAt) return;
    if (!m_lastActionSurvival) return;
    if (!ContainerScreenController::available()) return;

    void* player = localPlayer();
    if (!player) return;

    // The controller just ran the tap on this thread, so it is valid for the
    // synchronous scan and move below. It is never stored: without an open
    // report of its own there is no matching close to tell staleness by.
    const ContainerScreenController controller(event.controller);
    const huditems::EquipmentStacks equipped = huditems::getEquipmentStacks(player);

    float equippedScore[ArmorTypeCount] = {};
    for (int type = 0; type < ArmorTypeCount; ++type) {
        equippedScore[type] = armorScore(ItemStack(equipped.armor[type]), type);
    }

    const BestMove move = findBestImprovement(controller, equippedScore, now);
    if (move.slot < 0) return;

    // Re-read the source slot: only move the piece that is still there, so a
    // stack the tap itself grabbed turns into a skipped tap instead of a
    // failed move.
    const ItemStack bestStack = inventoryStack(controller, move.slot);
    if (bestStack.empty() || armorNameOf(bestStack) != move.name) return;

    const InventorySource source = inventorySource(move.slot);
    if (!source.collection) return;
    if (!controller.autoPlace(*source.collection, source.index)) {
        // The quick-move is not resolvable in this build: stop instead of
        // spinning on the same slot, and leave the screen as it is.
        resetSession();
        return;
    }

    m_pending = true;
    m_pendingFromTap = true;
    m_pendingType = move.type;
    m_pendingSlot = move.slot;
    m_pendingBefore = identify(ItemStack(equipped.armor[move.type]));
    m_pendingMoved = identify(bestStack);
    m_nextStepAt = now + std::chrono::milliseconds(std::max(clampedDelayMs(), kMoveSettleMs));
}

void AutoArmorModule::onScreenState(const bedrocktools::events::ScreenStateEvent& event) {
    using namespace bedrocktools::events;
    if (event.screen != ScreenKind::Container) return;

    if (event.phase == ScreenPhase::Closed) {
        if (m_policy.onClosed(controllerId(event.controller))) clearSessionData();
        return;
    }

    // Spurious reports and a disabled module must not disturb the policy: in
    // particular a live arm has to survive until the real open matches it.
    if (!enabled || !event.controller || !ContainerScreenController::available()) return;

    const auto result = m_policy.onOpened(controllerId(event.controller), nowMs());
    if (result.sessionReset) clearSessionData();
    if (result.action != bedrocktools::autoarmor::SessionPolicy::OpenAction::Accept) return;

    clearSessionData();
    m_controller = event.controller;
    m_nextStepAt = Clock::now();
}

void AutoArmorModule::resetSession() {
    m_policy.resetSession();
    clearSessionData();
}

void AutoArmorModule::clearSessionData() {
    m_controller = nullptr;
    m_pending = false;
    m_pendingFromTap = false;
    m_pendingType = -1;
    m_pendingSlot = -1;
    m_pendingBefore = ArmorIdentity{};
    m_pendingMoved = ArmorIdentity{};
    for (TimePoint& blockedUntil : m_blockedUntil) blockedUntil = TimePoint{};
    m_nextStepAt = TimePoint{};
}

AutoArmorModule::BestMove AutoArmorModule::findBestImprovement(
    const ContainerScreenController& controller, const float (&equippedScore)[ArmorTypeCount],
    const TimePoint& now) const {
    // The best inventory piece that beats its slot. Only the first improving
    // move is made per step or tap; the delay paces the rest, like the
    // original's one-move-per-pass loop.
    BestMove best;
    float bestGain = kMinGain;
    for (int slot = 0; slot < InventorySlotCount; ++slot) {
        if (now < m_blockedUntil[slot]) continue;

        const ItemStack stack = inventoryStack(controller, slot);
        if (stack.empty()) continue;

        std::string name = armorNameOf(stack);
        const int type = armorTypeFromName(name);
        if (type < 0) continue;

        const float gain = armorScore(stack, type) - equippedScore[type];
        if (gain <= bestGain) continue;

        bestGain = gain;
        best.slot = slot;
        best.type = type;
        best.name = std::move(name);
    }
    return best;
}

void AutoArmorModule::step() {
    if (!enabled) return;
    // Tap moves need no session, but their pending move is still judged here;
    // only sessions scan and move from the step itself.
    const bool canMove = m_policy.active() && m_controller;
    if (!canMove && !m_pending) return;

    void* player = localPlayer();
    if (!player) return;

    const TimePoint now = Clock::now();
    if (now < m_nextStepAt) return;

    const huditems::EquipmentStacks equipped = huditems::getEquipmentStacks(player);

    if (canMove) {
        const ContainerScreenController controller(m_controller);
        // The screen may have changed after it opened (a container the server
        // bound late, ...). An occupied container grid means this is not the
        // player's own inventory: drop the session and never accept this
        // screen.
        if (!screenShowsNoItems(controller)) {
            m_policy.abortAsWrongScreen(nowMs());
            clearSessionData();
            return;
        }
    }

    // Judge the previous move first: the game may apply it right away or a
    // moment later, so its result is only read now, after the settle delay.
    // The equipped piece must both match the moved piece and differ from the
    // piece from before the move. A session move that did not equip means its
    // screen is not the inventory after all; one such move can still be lag,
    // but two in a row abort the session instead of moving more armor into
    // it. A tap move only blocks its slot for a while, since tapping an armor
    // slot already proved the screen.
    if (m_pending) {
        m_pending = false;
        const bool fromTap = m_pendingFromTap;
        m_pendingFromTap = false;
        const ArmorIdentity after = identify(ItemStack(equipped.armor[m_pendingType]));
        const bool matched =
            !after.empty && after.name == m_pendingMoved.name && after.damage == m_pendingMoved.damage;
        const bool changed = after.empty != m_pendingBefore.empty || after.name != m_pendingBefore.name ||
                             after.damage != m_pendingBefore.damage;
        const int failedSlot = m_pendingSlot;
        m_pendingType = -1;
        m_pendingSlot = -1;
        m_pendingBefore = ArmorIdentity{};
        m_pendingMoved = ArmorIdentity{};
        if (matched && changed) {
            m_policy.onMovePassed();
        } else {
            if (failedSlot >= 0 && failedSlot < InventorySlotCount) m_blockedUntil[failedSlot] = now + kBlockedRetry;
            if (!fromTap && m_policy.onMoveFailed(nowMs())) {
                clearSessionData();
                return;
            }
        }
    }

    if (!canMove) return;

    const ContainerScreenController controller(m_controller);

    // The four equipped pieces, scored once.
    float equippedScore[ArmorTypeCount] = {};
    for (int type = 0; type < ArmorTypeCount; ++type) {
        equippedScore[type] = armorScore(ItemStack(equipped.armor[type]), type);
    }

    const BestMove move = findBestImprovement(controller, equippedScore, now);
    if (move.slot < 0) {
        // Nothing to improve; look again in a moment.
        m_nextStepAt = now + kIdleInterval;
        return;
    }

    // Re-read the source slot: only move the piece that is still there, so a
    // stack the player grabbed mid-session turns into a skipped step instead
    // of a failed move.
    const ItemStack bestStack = inventoryStack(controller, move.slot);
    if (bestStack.empty() || armorNameOf(bestStack) != move.name) {
        m_nextStepAt = now + kIdleInterval;
        return;
    }

    const InventorySource source = inventorySource(move.slot);
    if (!source.collection) {
        m_nextStepAt = now + kIdleInterval;
        return;
    }
    if (!controller.autoPlace(*source.collection, source.index)) {
        // The quick-move is not resolvable in this build: stop instead of
        // spinning on the same slot, and leave the screen as it is.
        resetSession();
        return;
    }

    m_pending = true;
    m_pendingFromTap = false;
    m_pendingType = move.type;
    m_pendingSlot = move.slot;
    m_pendingBefore = identify(ItemStack(equipped.armor[move.type]));
    m_pendingMoved = identify(bestStack);
    m_nextStepAt = now + std::chrono::milliseconds(std::max(clampedDelayMs(), kMoveSettleMs));
}
