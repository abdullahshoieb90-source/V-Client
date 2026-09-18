#include "autoarmor.hpp"

#include "core/GameHooks.hpp"
#include "modules/hud/huditems.hpp"

#include <android/log.h>

#include <bedrocktools/events/EventBus.hpp>
#include <bedrocktools/sdk/Offsets.hpp>
#include <bedrocktools/sdk/client/ContainerScreenController.hpp>
#include <pl/memory/Vtable.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdarg>
#include <cstddef>
#include <cstdint>
#include <string>

namespace {

using Clock = std::chrono::steady_clock;

namespace off = bedrocktools::sdk::offsets;

using bedrocktools::sdk::ContainerScreenController;
using bedrocktools::sdk::ItemStack;

// The tag the launcher's log overlay can be filtered by.
constexpr const char* kLogTag = "AutoArmor";

void logToLogcat(int priority, const char* format, std::va_list args) {
    __android_log_vprint(priority, kLogTag, format, args);
}

// A line that is written whether or not the Debug Log setting is on: the few
// warnings that explain why the module cannot do its job.
void logWarning(const char* format, ...) {
    std::va_list args;
    va_start(args, format);
    logToLogcat(ANDROID_LOG_WARN, format, args);
    va_end(args);
}

constexpr int kMinDelayMs = 1;
constexpr int kMaxDelayMs = 1000;

// The player's inventory container holds 36 stacks: the nine hotbar slots first,
// the 27-slot grid behind them.
constexpr std::size_t kInventorySlots = 36;
constexpr std::size_t kHotbarSlots = 9;

// The collections of the inventory screen. The index inside a collection is a
// slot of that collection and not of the 36-stack container: the grid follows
// the hotbar. ArmorSlot and the armor collection index are the same 0-3.
constexpr const char* kHotbarCollection = "hotbar_items";
constexpr const char* kInventoryCollection = "inventory_items";
constexpr const char* kArmorCollection = "armor_items";

// The screen that shows the armor slots next to the inventory. The player's own
// inventory screen is built from CraftingScreenController (the crafting table
// screen is the same class and the same container model), and no storage screen
// binds the armor container or may be acted on.
constexpr const char* kInventoryScreenType = "24CraftingScreenController";
constexpr const char* kMinecraftLibrary = "libminecraftpe.so";

// The ContainerScreenController vtable slots (counted from the address point:
// 0/1 are the two destructor entries, 2 tick, 3 onOpen, ...), reached through
// pl::memory::resolveVtableFunction, which walks the class' typeinfo instead of
// a byte signature and therefore survives game updates better than a pattern.
//
//   10  _handleTakeHalf(collectionName, index)   pick half a slot's stack up onto the cursor
//   11  _handlePlaceAll(collectionName, index)   put the cursor stack into a slot
//
// Those two are the calls the screen's own "Take Half" and "Place All" buttons
// are bound to. An armor slot always holds a single piece - armor does not
// stack - so taking half of it takes the whole piece, and both calls have the
// same three-argument shape in every game version this code has been checked
// against (the newer combined "take or place" entry point does not, which is
// why it is not used). Between them a piece is picked up and set down exactly
// the way the UI does it: the armor container accepts the cursor stack only for
// the slot the piece belongs to, so the destination cannot be missed.
constexpr std::size_t kTickSlot = 2;
constexpr std::size_t kOnOpenSlot = 3;
constexpr std::size_t kTakeHalfSlot = 10;
constexpr std::size_t kPlaceAllSlot = 11;

// How often the same move may not land before the module stops for this screen.
constexpr int kMaxRepeats = 4;

// How many moves one visit to the inventory screen may take.
constexpr int kMaxMovesPerScreen = 24;

// ClientInstance::getLocalPlayer through the vtable. The launcher modules run
// inside the mod library itself, where the BedrockToolsPlus API lookup
// (sdk::ClientInstance::current) resolves nothing, so the same direct call the
// HUD modules make is used here.
void* localPlayer() {
    void* client = bedrocktools::core::gamehooks::clientInstance();
    if (!client) return nullptr;
    auto** vtable = *reinterpret_cast<void***>(client);
    if (!vtable) return nullptr;
    const auto getLocalPlayer = vtable[off::VTable::ClientInstanceGetLocalPlayer];
    if (!getLocalPlayer) return nullptr;
    return reinterpret_cast<void* (*)(void*)>(getLocalPlayer)(client);
}

// What the screen-controller functions resolved to. The lookup walks the
// library's read-only data, so it runs once for the whole process.
struct ScreenCalls {
    std::uintptr_t tick = 0;
    std::uintptr_t onOpen = 0;
    std::uintptr_t takeHalf = 0;
    std::uintptr_t placeAll = 0;

    // Both cursor calls are needed to put a piece on; without them an equip can
    // still be attempted through the quick-move, which is only a fallback
    // because a quick-move does not reliably reach an armor slot.
    bool cursorRoute() const { return takeHalf != 0 && placeAll != 0; }
};

const ScreenCalls& screenCalls() {
    static const ScreenCalls calls = [] {
        ScreenCalls resolved;
        resolved.tick = pl::memory::resolveVtableFunction(kInventoryScreenType, kTickSlot, kMinecraftLibrary);
        resolved.onOpen = pl::memory::resolveVtableFunction(kInventoryScreenType, kOnOpenSlot, kMinecraftLibrary);
        resolved.takeHalf = pl::memory::resolveVtableFunction(kInventoryScreenType, kTakeHalfSlot, kMinecraftLibrary);
        resolved.placeAll = pl::memory::resolveVtableFunction(kInventoryScreenType, kPlaceAllSlot, kMinecraftLibrary);
        return resolved;
    }();
    return calls;
}

// Whether the controller in hand is the player's inventory screen:
//
//   * 1  - its vtable is the one the class' typeinfo points at. This is an
//          identity test against the very table the live object uses, so it
//          cannot be fooled by another screen that happens to share a function.
//   * 0  - it is a different screen (a chest, a barrel, a furnace, ...).
//   * -1 - the class could not be resolved in this build, so nothing is known.
int screenIdentity(void* controller) {
    if (!controller) return -1;
    auto** vtable = *reinterpret_cast<void***>(controller);
    if (!vtable) return -1;

    const ScreenCalls& calls = screenCalls();
    bool known = false;
    if (calls.tick != 0) {
        if (reinterpret_cast<std::uintptr_t>(vtable[kTickSlot]) != calls.tick) return 0;
        known = true;
    }
    if (calls.onOpen != 0) {
        if (reinterpret_cast<std::uintptr_t>(vtable[kOnOpenSlot]) != calls.onOpen) return 0;
        known = true;
    }
    return known ? 1 : -1;
}

const char* describeIdentity(int identity) {
    if (identity == 1) return "inventory-class";
    if (identity == 0) return "other-class";
    return "class-unresolved";
}

// The one quick-move, wrapped: the game looks a collection up with a throwing
// map access, so a name the screen does not bind would take the game down.
bool quickMove(void* controller, const std::string& collection, int index) {
    if (!controller || !ContainerScreenController::available()) return false;
    try {
        const ContainerScreenController screen(controller);
        return screen.autoPlace(collection, index);
    } catch (...) {
        return false;
    }
}

// Is the armor collection part of this screen? Only the inventory screen (and
// the crafting table, which is the same class) binds it, which answers the
// question the module asks without depending on the class being resolvable. A
// screen that does not bind the name throws inside the game's map lookup; that
// is caught here and means "no".
bool armorCollectionBound(void* controller) {
    if (!controller || !ContainerScreenController::available()) return false;
    try {
        const ContainerScreenController screen(controller);
        return screen.itemStack(kArmorCollection, 0) != nullptr;
    } catch (...) {
        return false;
    }
}

// The base identifier of the stack in one slot of the player's inventory
// container, empty for an empty slot. A take that landed leaves the piece's
// identifier no longer in that slot, whatever else the game put there.
std::string inventoryStackItemName(void* player, int stackIndex) {
    if (stackIndex < 0) return {};
    const bedrocktools::huditems::ContainerSlots slots = bedrocktools::huditems::playerInventory(player);
    if (!slots || static_cast<std::size_t>(stackIndex) >= slots.count) return {};
    const ItemStack stack(slots.stack(static_cast<std::size_t>(stackIndex)));
    if (stack.empty()) return {};
    return cheststealer::unqualifiedItemName(stack.rawNameId());
}

// The stack of one slot of the player's 36-stack inventory container, for the
// verdict of a move that touched it.
bool inventoryStackEmpty(void* player, int stackIndex) {
    if (stackIndex < 0) return false;
    const bedrocktools::huditems::ContainerSlots slots = bedrocktools::huditems::playerInventory(player);
    if (!slots || static_cast<std::size_t>(stackIndex) >= slots.count) return false;
    return ItemStack(slots.stack(static_cast<std::size_t>(stackIndex))).empty();
}

} // namespace

AutoArmorModule::AutoArmorModule()
    : Module("AutoArmor",
             "Equips the strongest armor piece of every slot from your inventory while the "
             "inventory screen is open.") {}

AutoArmorModule::~AutoArmorModule() = default;

void AutoArmorModule::onInit() {
    using namespace bedrocktools::events;

    // The screen tells us when the inventory is open, and hands over the screen
    // controller that owns it.
    bus().subscribe<ScreenStateEvent>([this](auto& event) { onScreenState(event); });

    // Equipping is paced on the game's own update, which runs every frame on the
    // main thread - the thread a screen controller may be touched on.
    bus().subscribe<ClientInstanceUpdateEvent>([this](auto&) { onUpdate(); });

    const ScreenCalls& calls = screenCalls();
    logWarning("AutoArmor: quick-move=%s cursor-route=%s screen-class=%s",
               ContainerScreenController::available() ? "available" : "missing",
               calls.cursorRoute() ? "resolved" : "unresolved",
               calls.onOpen != 0 ? "resolved" : "unresolved");
}

void AutoArmorModule::onDisable() {
    endSession();
}

void AutoArmorModule::loadConfig(const nlohmann::json& json) {
    Module::loadConfig(json);

    int delay = m_delayMs;
    bool includeHotbar = m_includeHotbar;
    bool swapWorn = m_swapWorn;
    bool keepElytra = m_keepElytra;
    bool debugLog = m_debugLog;
    if (json.contains("delay")) {
        delay = std::clamp(json["delay"].get<int>(), kMinDelayMs, kMaxDelayMs);
    }
    if (json.contains("includeHotbar")) includeHotbar = json["includeHotbar"].get<bool>();
    if (json.contains("swapWorn")) swapWorn = json["swapWorn"].get<bool>();
    if (json.contains("keepElytra")) keepElytra = json["keepElytra"].get<bool>();
    if (json.contains("debugLog")) debugLog = json["debugLog"].get<bool>();

    if (delay != m_delayMs || includeHotbar != m_includeHotbar ||
        swapWorn != m_swapWorn || keepElytra != m_keepElytra) {
        // A move that was issued is judged against the settings it was issued
        // with, so the guard starts over instead of mixing two selections.
        resetMove();
        m_lastFailed = IssuedMove{};
        m_cursor = CursorPlan{};
        m_repeats = 0;
    }
    m_delayMs = delay;
    m_includeHotbar = includeHotbar;
    m_swapWorn = swapWorn;
    m_keepElytra = keepElytra;
    m_debugLog = debugLog;
}

void AutoArmorModule::saveConfig(nlohmann::json& json) {
    Module::saveConfig(json);
    json["delay"] = clampedDelayMs();
    json["includeHotbar"] = m_includeHotbar;
    json["swapWorn"] = m_swapWorn;
    json["keepElytra"] = m_keepElytra;
    json["debugLog"] = m_debugLog;
}

int AutoArmorModule::clampedDelayMs() const {
    return std::clamp(m_delayMs, kMinDelayMs, kMaxDelayMs);
}

void AutoArmorModule::onScreenState(const bedrocktools::events::ScreenStateEvent& event) {
    using namespace bedrocktools::events;
    if (event.screen != ScreenKind::Container) return;

    if (event.phase == ScreenPhase::Closed) {
        // A screen that is not ours ends nothing; ours is the one that has to
        // release its controller before the memory behind it goes away.
        if (m_active && (event.controller == m_controller || !event.controller)) {
            if (m_debugLog && m_active) logWarning("AutoArmor: screen closed");
            endSession();
        }
        return;
    }

    // A different screen opened while a session is running: the screen that
    // session belonged to is gone.
    if (m_active && event.controller != m_controller) endSession();

    if (!enabled || !event.controller) return;

    const int identity = screenIdentity(event.controller);
    // A screen the class check has already identified as something else (a
    // chest, a barrel, a furnace, ...) is not probed at all: nothing is asked of
    // a screen the module will not act on.
    const bool armorBound = identity == 0 ? false : armorCollectionBound(event.controller);
    // The inventory screen is the one that binds the armor container. The class
    // check is the second signal, for a build whose collection names moved. A
    // screen the module cannot recognize at all is never acted on, so a wrong
    // screen can never be handed a piece of armor.
    const bool inventoryScreen = armorBound || identity == 1;

    m_controller = event.controller;
    m_active = true;
    m_inventoryScreen = inventoryScreen;
    m_stopped = false;
    m_moves = 0;
    m_repeats = 0;
    m_cursor = CursorPlan{};
    resetMove();
    m_lastFailed = IssuedMove{};
    m_loggedCandidate.clear();
    reschedule();

    if (m_debugLog) {
        logWarning("AutoArmor: screen opened (%s, armor-collection=%s, cursor-route=%s) -> %s",
                   describeIdentity(identity),
                   armorBound ? "bound" : "not-bound",
                   screenCalls().cursorRoute() ? "yes" : "no",
                   inventoryScreen ? "working" : "ignored");
    }
}

void AutoArmorModule::onUpdate() {
    if (!enabled || !m_active || !m_inventoryScreen || !m_controller || m_stopped) return;
    if (Clock::now() < m_nextStepAt) return;
    step();
}

void AutoArmorModule::step() {
    auto* player = localPlayer();
    if (!player) {
        // The game has not handed out its player yet; look again after the delay.
        reschedule();
        return;
    }

    const WornArmor worn = readWornArmor(player);
    judgeLastMove(worn, player);
    if (m_stopped) return;

    // A piece was picked up on the step before: it is on the player's cursor and
    // has to go into the slot it was chosen for, whatever the inventory looks
    // like now.
    if (m_cursor.active) {
        issuePlaceFromCursor();
        return;
    }

    Candidate candidate;
    if (!findCandidate(worn, player, candidate)) {
        // Everything the player carries and can wear is already worn, or what is
        // worn is not something the module replaces. Look again after the delay,
        // so a piece that arrives while the screen is open - a container module
        // just filled the inventory, the player moved a stack - is equipped too.
        if (m_debugLog && !m_loggedCandidate.empty()) {
            m_loggedCandidate.clear();
            logWarning("AutoArmor: nothing to equip");
        }
        reschedule();
        return;
    }

    const std::string description = candidate.collection + "[" + std::to_string(candidate.index) + "]";
    if (m_debugLog && description != m_loggedCandidate) {
        m_loggedCandidate = description;
        logWarning("AutoArmor: best piece for arm.%d is %s (material %d, %d/%d durability) - %s",
                   static_cast<int>(cheststealer::armorIndex(candidate.slot)),
                   description.c_str(),
                   candidate.score.material, candidate.score.durability, candidate.score.maxDurability,
                   candidate.action == Candidate::Action::Unequip ? "the worn piece comes off first"
                                                                  : "equipping");
    }

    if (m_moves >= kMaxMovesPerScreen) {
        if (m_debugLog) logWarning("AutoArmor: move limit reached for this screen");
        m_stopped = true;
        return;
    }

    if (candidate.action == Candidate::Action::Unequip) {
        issueUnequip(candidate, worn);
    } else if (screenCalls().cursorRoute()) {
        // Pick the piece up; the step after this one places it into the armor
        // slot.
        CursorPlan destination;
        destination.active = true;
        destination.toArmorSlot = true;
        destination.slot = candidate.slot;
        destination.expected = candidate.score;
        destination.name = candidate.collection + "[" + std::to_string(candidate.index) + "]";
        issueTake(candidate, /*fromArmorSlot=*/false, destination);
    } else {
        issueAutoEquip(candidate, worn);
    }
}

// What the player wears. The equipment component is the same source the Armor
// HUD draws from, and a piece is matched to its slot by identifier, so the order
// the game keeps the slots in does not matter.
//
// A slot is reported as occupied whenever it holds anything at all - a piece
// this module cannot measure still means the slot is not free. The pieces that
// can be measured build the armor set the candidates are compared against, and
// an elytra is reported separately instead of being scored: it is not one of the
// pieces the module compares.
AutoArmorModule::WornArmor AutoArmorModule::readWornArmor(void* player) const {
    WornArmor worn;

    const bedrocktools::huditems::EquipmentStacks equipment =
        bedrocktools::huditems::getEquipmentStacks(player);
    for (int index = 0; index < cheststealer::kArmorSlotCount; ++index) {
        const ItemStack piece(equipment.armor[index]);
        if (piece.empty()) continue;

        worn.occupied[index] = true;
        const std::string name = cheststealer::unqualifiedItemName(piece.rawNameId());
        if (name == "elytra" || name.ends_with("_elytra")) {
            worn.elytra = true;
            continue;
        }

        const cheststealer::ArmorSlot slot = cheststealer::armorSlotOf(name);
        if (!cheststealer::isArmorSlot(slot)) continue;
        worn.scored.remember(slot, cheststealer::armorScoreOf(piece, name));
    }
    return worn;
}

// The strongest piece the inventory holds that is worth a move: the piece of the
// four slots that beats the piece worn in the same slot (a slot with nothing or
// with something unmeasurable in it counts as weaker than anything).
//
// The scan only reads, and it stops at the first index past the 36 stacks of the
// inventory container, so a container that reports more slots than the player
// has cannot be walked into.
bool AutoArmorModule::findCandidate(const WornArmor& worn, void* player, Candidate& candidate) const {
    const bedrocktools::huditems::ContainerSlots inventory =
        bedrocktools::huditems::playerInventory(player);
    if (!inventory) return false;

    // A worn piece that comes off needs a free stack in the inventory to land
    // on: armor does not stack, so the game cannot put it anywhere else. The
    // piece being equipped still occupies its own slot while this runs.
    bool hasFreeSlot = false;
    for (std::size_t index = 0; index < inventory.count && index < kInventorySlots; ++index) {
        if (ItemStack(inventory.stack(index)).empty()) {
            hasFreeSlot = true;
            break;
        }
    }

    const std::size_t first = m_includeHotbar ? 0 : kHotbarSlots;
    bool found = false;
    for (std::size_t index = first; index < inventory.count && index < kInventorySlots; ++index) {
        const ItemStack piece(inventory.stack(index));
        if (piece.empty()) continue;

        const std::string name = cheststealer::unqualifiedItemName(piece.rawNameId());
        const cheststealer::ArmorSlot slot = cheststealer::armorSlotOf(name);
        if (!cheststealer::isArmorSlot(slot)) continue;
        // The chestplate of a player who keeps the elytra is no candidate at all.
        if (m_keepElytra && worn.elytra && slot == cheststealer::ArmorSlot::Chestplate) continue;

        const cheststealer::ArmorScore score = cheststealer::armorScoreOf(piece, name);
        if (!worn.scored.wouldImprove(slot, score)) continue;

        const std::size_t slotIndex = cheststealer::armorIndex(slot);
        Candidate::Action action = Candidate::Action::Equip;
        if (worn.occupied[slotIndex]) {
            // The slot is not free, so the piece in it has to come off first -
            // but only when the module can measure it and knows the new piece is
            // better (or when it is an elytra the player asked to replace). A
            // carved pumpkin or an addon item that does not look like armor
            // stays where the player put it.
            const bool measured = worn.scored.known[slotIndex];
            const bool elytra = slot == cheststealer::ArmorSlot::Chestplate && worn.elytra;
            if ((!measured && !elytra) || !m_swapWorn || !hasFreeSlot) continue;
            action = Candidate::Action::Unequip;
        }

        // A piece that goes on without anything coming off first is preferred -
        // it never leaves the player without a piece - and within one action the
        // stronger piece wins.
        const bool better = !found ||
                            (candidate.action == Candidate::Action::Unequip &&
                             action == Candidate::Action::Equip) ||
                            (action == candidate.action && score.betterThan(candidate.score));
        if (!better) continue;

        candidate.action = action;
        candidate.slot = slot;
        candidate.score = score;
        candidate.name = name;
        candidate.stackIndex = static_cast<int>(index);
        if (index < kHotbarSlots) {
            candidate.collection = kHotbarCollection;
            candidate.index = static_cast<int>(index);
        } else {
            candidate.collection = kInventoryCollection;
            candidate.index = static_cast<int>(index - kHotbarSlots);
        }
        found = true;
    }
    return found;
}

// Did the move issued last change what it was meant to change? A move that
// landed resets the guard by itself; a move that did not is remembered, so
// issuing it again can be counted.
void AutoArmorModule::judgeLastMove(const WornArmor& worn, void* player) {
    if (m_issued.kind == IssuedMove::Kind::None) return;

    const std::size_t slotIndex = cheststealer::armorIndex(m_issued.slot);
    bool landed = false;
    switch (m_issued.kind) {
        case IssuedMove::Kind::TakeToCursor:
            if (m_issued.fromArmorSlot) {
                // The worn piece left its armor slot and sits on the cursor now.
                landed = !worn.occupied[slotIndex];
            } else {
                // The piece left its inventory slot: the slot no longer holds
                // that item, whether the game emptied it or put something else
                // there (a piece that was on the cursor swaps places with it).
                landed = inventoryStackItemName(player, m_issued.stackIndex) != m_issued.name;
            }
            if (!landed) {
                // Nothing was picked up, so nothing is on the cursor. Whatever
                // was chosen is still where it was and will be chosen again.
                m_cursor.active = false;
                if (m_debugLog) {
                    logWarning("AutoArmor: picking %s[%d] up did not work",
                               m_issued.collection.c_str(), m_issued.index);
                }
            }
            break;
        case IssuedMove::Kind::PlaceFromCursor:
            if (m_issued.armorDestination) {
                // The cursor stack went into the armor slot it was chosen for.
                landed = worn.scored.known[slotIndex] &&
                         !m_issued.expected.betterThan(worn.scored.score[slotIndex]);
            } else {
                // ... or into the inventory stack it was carried over to.
                landed = !inventoryStackEmpty(player, m_issued.destinationStackIndex);
            }
            if (!landed && m_debugLog) {
                logWarning("AutoArmor: the piece on the cursor could not be placed");
            }
            break;
        case IssuedMove::Kind::Unequip:
            // The worn piece left the slot.
            landed = !worn.occupied[slotIndex] ||
                     (worn.scored.known[slotIndex] && !(worn.scored.score[slotIndex] == m_issued.wornScore));
            if (!landed && m_debugLog) {
                logWarning("AutoArmor: taking the worn piece off arm.%d did not work",
                           static_cast<int>(slotIndex));
            }
            break;
        case IssuedMove::Kind::AutoEquip:
            landed = worn.occupied[slotIndex] != m_issued.wornOccupied ||
                     worn.scored.known[slotIndex] != m_issued.wornKnown ||
                     (worn.scored.known[slotIndex] && !(worn.scored.score[slotIndex] == m_issued.wornScore));
            break;
        case IssuedMove::Kind::None:
            break;
    }

    if (landed) {
        if (m_debugLog && m_issued.kind != IssuedMove::Kind::None) {
            logWarning("AutoArmor: move landed");
        }
        m_repeats = 0;
        m_lastFailed = IssuedMove{};
    } else {
        m_lastFailed = m_issued;
    }

    // A place that landed took the piece off the cursor; a place that did not
    // leaves it there and is retried.
    if (m_issued.kind == IssuedMove::Kind::PlaceFromCursor && landed) m_cursor = CursorPlan{};
    resetMove();
}

// A move that is issued again after the same move did not land is counted, and
// after a few tries the screen is given up instead of moving the same stack
// again and again.
bool AutoArmorModule::noteMoveAttempt(IssuedMove::Kind kind, const Candidate& candidate,
                                      const std::string& collection, int index) {
    bool repeated = m_lastFailed.kind == kind &&
                    m_lastFailed.collection == collection &&
                    m_lastFailed.index == index;
    // The quick-move fallback may shuffle the piece to another slot instead of
    // equipping it; the same piece failing for the same armor slot is a repeat
    // wherever the game left it.
    if (!repeated && kind == IssuedMove::Kind::AutoEquip && !candidate.name.empty() &&
        m_lastFailed.kind == kind && m_lastFailed.slot == candidate.slot &&
        m_lastFailed.name == candidate.name) {
        repeated = true;
        m_lastFailed.index = index;
        m_lastFailed.collection = collection;
    }
    if (!repeated) {
        m_repeats = 0;
        return true;
    }
    if (++m_repeats < kMaxRepeats) return true;
    if (m_debugLog) {
        logWarning("AutoArmor: %s[%d] does not land on this screen - stopping until it is reopened",
                   collection.c_str(), index);
    }
    m_stopped = true;
    return false;
}

// Pick a stack up onto the cursor: _handleTakeHalf(collection, index). Half of
// an armor stack is the whole piece, and the call keeps the same shape across
// game versions where the combined take-or-place entry point does not.
void AutoArmorModule::issueTake(const Candidate& candidate,
                               bool fromArmorSlot,
                               const CursorPlan& destination) {
    const ScreenCalls& calls = screenCalls();
    if (calls.takeHalf == 0) {
        if (m_debugLog) logWarning("AutoArmor: the cursor calls are not resolvable in this build");
        m_stopped = true;
        return;
    }

    const std::string collection = fromArmorSlot ? std::string(kArmorCollection) : candidate.collection;
    const int index = fromArmorSlot ? static_cast<int>(cheststealer::armorIndex(candidate.slot))
                                    : candidate.index;
    if (!noteMoveAttempt(IssuedMove::Kind::TakeToCursor, candidate, collection, index)) return;

    try {
        using TakeFunction = void (*)(void*, const void*, int);
        reinterpret_cast<TakeFunction>(calls.takeHalf)(m_controller, &collection, index);
    } catch (...) {
        if (m_debugLog) logWarning("AutoArmor: picking %s[%d] up failed", collection.c_str(), index);
        m_stopped = true;
        return;
    }

    m_issued.kind = IssuedMove::Kind::TakeToCursor;
    m_issued.slot = candidate.slot;
    m_issued.collection = collection;
    m_issued.index = index;
    m_issued.stackIndex = fromArmorSlot ? -1 : candidate.stackIndex;
    m_issued.name = fromArmorSlot ? std::string() : candidate.name;
    m_issued.fromArmorSlot = fromArmorSlot;
    m_issued.expected = destination.expected;
    m_cursor = destination;
    ++m_moves;
    if (m_debugLog) {
        logWarning("AutoArmor: picking %s[%d] up onto the cursor", collection.c_str(), index);
    }
    reschedule();
}

// Put the stack on the cursor into the slot it was chosen for:
// _handlePlaceAll(collection, index).
void AutoArmorModule::issuePlaceFromCursor() {
    const ScreenCalls& calls = screenCalls();
    const std::string collection = m_cursor.toArmorSlot ? std::string(kArmorCollection)
                                                        : m_cursor.destinationCollection;
    const int index = m_cursor.toArmorSlot ? static_cast<int>(cheststealer::armorIndex(m_cursor.slot))
                                           : m_cursor.destinationIndex;
    if (calls.placeAll == 0 || collection.empty() || index < 0) {
        if (m_debugLog) logWarning("AutoArmor: the cursor calls are not resolvable in this build");
        m_stopped = true;
        return;
    }
    if (!noteMoveAttempt(IssuedMove::Kind::PlaceFromCursor, Candidate{}, collection, index)) return;

    try {
        using PlaceFunction = void (*)(void*, const void*, int);
        reinterpret_cast<PlaceFunction>(calls.placeAll)(m_controller, &collection, index);
    } catch (...) {
        if (m_debugLog) logWarning("AutoArmor: placing into %s[%d] failed", collection.c_str(), index);
        m_stopped = true;
        return;
    }

    m_issued.kind = IssuedMove::Kind::PlaceFromCursor;
    m_issued.slot = m_cursor.slot;
    m_issued.collection = collection;
    m_issued.index = index;
    m_issued.armorDestination = m_cursor.toArmorSlot;
    m_issued.destinationStackIndex = m_cursor.destinationStackIndex;
    m_issued.expected = m_cursor.expected;
    ++m_moves;
    if (m_debugLog) {
        logWarning("AutoArmor: placing the cursor stack into %s[%d]", collection.c_str(), index);
    }
    reschedule();
}

// Take the worn piece off so the piece that beats it can go on. One quick-move
// when the game's own function is available, which sends the piece to the
// inventory by itself; otherwise the same two cursor moves, with a free
// inventory stack picked as the destination.
void AutoArmorModule::issueUnequip(const Candidate& candidate, const WornArmor& worn) {
    const std::string armor(kArmorCollection);
    const int index = static_cast<int>(cheststealer::armorIndex(candidate.slot));

    if (ContainerScreenController::available()) {
        if (!noteMoveAttempt(IssuedMove::Kind::Unequip, candidate, armor, index)) return;
        if (!quickMove(m_controller, armor, index)) {
            if (m_debugLog) logWarning("AutoArmor: the quick-move is not usable in this build");
            m_stopped = true;
            return;
        }
        const std::size_t slotIndex = cheststealer::armorIndex(candidate.slot);
        m_issued.kind = IssuedMove::Kind::Unequip;
        m_issued.slot = candidate.slot;
        m_issued.collection = armor;
        m_issued.index = index;
        m_issued.wornOccupied = worn.occupied[slotIndex];
        m_issued.wornKnown = worn.scored.known[slotIndex];
        m_issued.wornScore = worn.scored.score[slotIndex];
        ++m_moves;
        if (m_debugLog) {
            logWarning("AutoArmor: quick-moving the worn piece out of %s[%d]", armor.c_str(), index);
        }
        reschedule();
        return;
    }

    // No quick-move in this build: take the piece onto the cursor and carry it
    // over to the first free inventory stack.
    auto* player = localPlayer();
    const int freeSlot = freeInventorySlot(player);
    if (freeSlot < 0) {
        if (m_debugLog) logWarning("AutoArmor: no free inventory stack to take the worn piece off to");
        m_stopped = true;
        return;
    }
    CursorPlan destination;
    destination.active = true;
    destination.toArmorSlot = false;
    destination.slot = candidate.slot;
    destination.expected = candidate.score;
    destination.name = armor + "[" + std::to_string(index) + "]";
    destination.destinationStackIndex = freeSlot;
    if (freeSlot < static_cast<int>(kHotbarSlots)) {
        destination.destinationCollection = kHotbarCollection;
        destination.destinationIndex = freeSlot;
    } else {
        destination.destinationCollection = kInventoryCollection;
        destination.destinationIndex = freeSlot - static_cast<int>(kHotbarSlots);
    }
    issueTake(candidate, /*fromArmorSlot=*/true, destination);
}

// The fallback for a build whose cursor calls cannot be resolved: quick-move the
// piece and let the screen's auto-place order choose the destination. It only
// reaches an armor slot when the game's own order does that, which is why it is
// the last resort and its result is checked like every other move.
void AutoArmorModule::issueAutoEquip(const Candidate& candidate, const WornArmor& worn) {
    if (!ContainerScreenController::available()) {
        if (m_debugLog) {
            logWarning("AutoArmor: neither the cursor calls nor the quick-move are usable in this build");
        }
        m_stopped = true;
        return;
    }
    if (!noteMoveAttempt(IssuedMove::Kind::AutoEquip, candidate, candidate.collection, candidate.index)) return;
    if (!quickMove(m_controller, candidate.collection, candidate.index)) {
        if (m_debugLog) logWarning("AutoArmor: the quick-move is not usable in this build");
        m_stopped = true;
        return;
    }

    const std::size_t slotIndex = cheststealer::armorIndex(candidate.slot);
    m_issued.kind = IssuedMove::Kind::AutoEquip;
    m_issued.slot = candidate.slot;
    m_issued.collection = candidate.collection;
    m_issued.index = candidate.index;
    m_issued.stackIndex = candidate.stackIndex;
    m_issued.name = candidate.name;
    m_issued.wornOccupied = worn.occupied[slotIndex];
    m_issued.wornKnown = worn.scored.known[slotIndex];
    m_issued.wornScore = worn.scored.score[slotIndex];
    ++m_moves;
    if (m_debugLog) {
        logWarning("AutoArmor: quick-moving %s[%d] (no cursor route)",
                   candidate.collection.c_str(), candidate.index);
    }
    reschedule();
}

int AutoArmorModule::freeInventorySlot(void* player) const {
    const bedrocktools::huditems::ContainerSlots inventory =
        bedrocktools::huditems::playerInventory(player);
    if (!inventory) return -1;
    for (std::size_t index = 0; index < inventory.count && index < kInventorySlots; ++index) {
        if (ItemStack(inventory.stack(index)).empty()) return static_cast<int>(index);
    }
    return -1;
}

void AutoArmorModule::resetMove() {
    m_issued = IssuedMove{};
}

void AutoArmorModule::reschedule() {
    m_nextStepAt = Clock::now() + std::chrono::milliseconds(clampedDelayMs());
}

void AutoArmorModule::endSession() {
    m_active = false;
    m_inventoryScreen = false;
    m_stopped = false;
    m_controller = nullptr;
    m_moves = 0;
    m_repeats = 0;
    m_cursor = CursorPlan{};
    m_loggedCandidate.clear();
    resetMove();
    m_lastFailed = IssuedMove{};
}
