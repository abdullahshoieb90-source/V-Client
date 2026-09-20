#include "autoarmor.hpp"

#include "core/GameHooks.hpp"
#include "modules/hud/huditems.hpp"

#include <android/log.h>
#include <dlfcn.h>

#include <bedrocktools/events/EventBus.hpp>
#include <bedrocktools/sdk/Memory.hpp>
#include <bedrocktools/sdk/Offsets.hpp>
#include <bedrocktools/sdk/client/ContainerScreenController.hpp>
#include <pl/ModMenu.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cctype>
#include <cstdarg>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>

namespace {

using Clock = std::chrono::steady_clock;

namespace off = bedrocktools::sdk::offsets;

using bedrocktools::sdk::ContainerScreenController;
using bedrocktools::sdk::ItemStack;

// The tag the launcher's log overlay can be filtered by.
constexpr const char* kLogTag = "AutoArmor";

void logLine(int priority, const char* format, ...) {
    std::va_list args;
    va_start(args, format);
    __android_log_vprint(priority, kLogTag, format, args);
    va_end(args);
}

constexpr int kMinDelayMs = 1;
constexpr int kMaxDelayMs = 1000;

// The player's inventory container holds 36 stacks: the nine hotbar slots first,
// the 27-slot grid behind them. The inventory collection of the screen is the
// same list with the same indices - that is the collection the game's own
// quick-move is given, and it is the collection ChestStealer already moves items
// in and out of on a device.
constexpr std::size_t kInventorySlots = 36;
constexpr std::size_t kHotbarSlots = 9;

constexpr const char* kInventoryCollection = "inventory_items";
constexpr const char* kHotbarCollection = "hotbar_items";
constexpr const char* kArmorCollection = "armor_items";

// Time the screen is given to build itself before the first move.
constexpr int kOpenSettleMs = 500;
// Time the module stays quiet after the player taps a slot, so it never moves a
// piece while the player is moving one by hand.
constexpr int kTouchQuietMs = 1000;
// How often the same move may not land before the module stops for this screen.
constexpr int kMaxRepeats = 4;
// How many moves one visit to the inventory screen may take. A swap is two
// moves and every leftover piece is one, so the limit has to cover a full
// clean-up of all 36 stacks plus the four swaps it may take along the way.
constexpr int kMaxMovesPerScreen = 72;
// How long the status line stays up after the inventory screen is closed.
constexpr int kStatusHoldMs = 8000;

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

// --- Looking at the running game --------------------------------------------

// Does this address belong to the game library? Used before any pointer that
// came out of the game is dereferenced by hand.
bool insideGameLibrary(const void* address) {
    if (!address) return false;
    Dl_info info{};
    if (dladdr(address, &info) == 0 || !info.dli_fname) return false;
    return std::string_view(info.dli_fname).find("libminecraftpe") != std::string_view::npos;
}

void** vtableOf(const void* object) {
    if (!object) return nullptr;
    return *reinterpret_cast<void***>(const_cast<void*>(object));
}

// The C++ class name of a live object, read from the type information the
// compiler puts in front of every vtable ("24CraftingScreenController", with the
// name's length first, "13HumanoidArmorItem" for an item). This is a pure read:
// no game function is called, so it is safe anywhere, including after a screen
// has closed.
std::string objectClassName(const void* object) {
    auto** vtable = vtableOf(object);
    if (!vtable) return {};

    const auto typeInfoAddress = reinterpret_cast<std::uintptr_t>(vtable[-1]);
    if (!typeInfoAddress || !insideGameLibrary(reinterpret_cast<const void*>(typeInfoAddress))) {
        return {};
    }
    const auto namePointer = *reinterpret_cast<const char* const*>(typeInfoAddress + sizeof(std::uintptr_t));
    if (!namePointer || !insideGameLibrary(namePointer)) return {};

    std::string name;
    for (std::size_t index = 0; index < 128; ++index) {
        const char character = namePointer[index];
        if (character == '\0') break;
        const auto value = static_cast<unsigned char>(character);
        if (value < 0x20 || value > 0x7E) return {};
        name.push_back(character);
    }
    return name;
}

// "24CraftingScreenController" -> "CraftingScreenController". The leading number
// is the length the compiler writes in front of the name.
std::string shortClassName(std::string_view name) {
    std::size_t start = 0;
    while (start < name.size() && std::isdigit(static_cast<unsigned char>(name[start]))) ++start;
    return std::string(name.substr(start));
}

// The player's own inventory screen, or the crafting table (the same class
// builds both). Matched loosely on purpose: a class the game renames still says
// what it is.
bool isInventoryScreenClass(std::string_view name) {
    return name.find("CraftingScreenController") != std::string_view::npos ||
           name.find("InventoryScreenController") != std::string_view::npos;
}

// A wearable piece, by the class the game compiled for it.
bool isArmorItemClass(std::string_view name) {
    return name.find("ArmorItem") != std::string_view::npos ||
           name.find("ElytraItem") != std::string_view::npos;
}

// What the screen itself reports for one of its collection slots: whether it
// holds something, and the identifier of what it holds. A screen that does not
// bind the collection reports nothing at all (the game's lookup throws and is
// caught here).
struct ScreenSlot {
    bool filled = false;
    std::string name;

    explicit operator bool() const { return filled; }
};

ScreenSlot screenSlot(void* controller, const std::string& collection, int index) {
    ScreenSlot slot;
    if (!controller || !ContainerScreenController::available()) return slot;
    try {
        const ContainerScreenController screen(controller);
        const ItemStack stack(screen.itemStack(collection, index));
        if (stack.empty()) return slot;
        slot.filled = true;
        slot.name = cheststealer::unqualifiedItemName(stack.rawNameId());
    } catch (...) {
        return ScreenSlot{};
    }
    return slot;
}

// Does this screen bind that slot of a collection at all? A bound slot answers
// even when it is empty - which is exactly the state the armor slots are in when
// there is something to equip - so this is asked separately from "does the slot
// hold something".
bool screenSlotExists(void* controller, const std::string& collection, int index) {
    if (!controller || !ContainerScreenController::available()) return false;
    try {
        const ContainerScreenController screen(controller);
        return screen.itemStack(collection, index) != nullptr;
    } catch (...) {
        // A collection the screen does not bind.
        return false;
    }
}

// Does this screen bind the armor collection at all? Only the player's own
// inventory screen and the crafting table do; a storage screen does not, and it
// is also the screen where a quick-move would mean "put it into the container".
bool armorCollectionBound(void* controller) {
    for (int slot = 0; slot < cheststealer::kArmorSlotCount; ++slot) {
        if (screenSlotExists(controller, kArmorCollection, slot)) return true;
    }
    return false;
}

// Does this screen hold a container of its own (a chest, a barrel, a shulker
// box, ...)? That is the screen the module must never move anything on: it binds
// the player's inventory too, so a piece is found there exactly as on the
// player's own screen - but the game's quick-move means "into the container"
// there, so the armor the module was asked to wear would go into the chest.
bool containerCollectionBound(void* controller) {
    // A row of its slots is asked rather than only the first one, so a build that
    // answers nothing at all for an empty slot is still recognized by the slots
    // the container does hold.
    for (int slot = 0; slot < 9; ++slot) {
        if (screenSlotExists(controller, ContainerScreenController::ContainerCollection, slot)) return true;
    }
    return false;
}

// Is this the player's own inventory screen, by the same two signals the session
// was accepted on: the armor collection it binds, or the class name the compiler
// wrote in front of the live object.
bool looksLikeInventoryScreen(void* controller) {
    return armorCollectionBound(controller) ||
           isInventoryScreenClass(shortClassName(objectClassName(controller)));
}

// Is the piece the module expects still shown in that armor slot? The armor
// container holds one piece per slot, so a filled slot is what makes taking a
// worn piece off safe.
bool armorSlotShows(void* controller, int slot, const std::string& expectedName) {
    const ScreenSlot onScreen = screenSlot(controller, kArmorCollection, slot);
    if (!onScreen) return false;
    return expectedName.empty() || onScreen.name.empty() || onScreen.name == expectedName;
}

// The one quick-move, wrapped: false when the build does not expose it, and a
// collection the screen does not bind cannot take the game down (the game's
// lookup throws and is caught here).
bool quickMove(void* controller, const std::string& collection, int index) {
    if (!controller || !ContainerScreenController::available()) return false;
    try {
        const ContainerScreenController screen(controller);
        return screen.autoPlace(collection, index);
    } catch (...) {
        return false;
    }
}

// The stack of one slot of the player's inventory container, null when the slot
// is empty or the container cannot be read.
void* inventoryStack(void* player, int stackIndex) {
    if (stackIndex < 0) return nullptr;
    const bedrocktools::huditems::ContainerSlots slots = bedrocktools::huditems::playerInventory(player);
    if (!slots || static_cast<std::size_t>(stackIndex) >= slots.count) return nullptr;
    return slots.stack(static_cast<std::size_t>(stackIndex));
}

struct ReadStack {
    bool filled = false;
    std::string name;
    int itemId = 0;
    int maxDamage = 0;
    int damage = 0;
    std::uint8_t count = 0;
};

ReadStack readStack(void* player, int stackIndex) {
    ReadStack result;
    void* handle = inventoryStack(player, stackIndex);
    if (!handle) return result;
    const ItemStack stack(handle);
    if (stack.empty()) return result;
    result.filled = true;
    result.name = cheststealer::unqualifiedItemName(stack.rawNameId());
    result.itemId = static_cast<int>(reinterpret_cast<std::uintptr_t>(stack.item()) & 0xFFFFu);
    result.maxDamage = stack.maxDamage();
    result.damage = stack.damage();
    result.count = stack.count();
    return result;
}

// FNV-1a over the things a move changes, for the "has the game settled?"
// question.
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

} // namespace

AutoArmorModule::AutoArmorModule()
    : Module("AutoArmor",
             "Equips the strongest armor piece of every slot from your inventory while the "
             "inventory screen is open, and drops the weaker pieces it leaves behind.") {}

AutoArmorModule::~AutoArmorModule() = default;

void AutoArmorModule::debug(const char* format, ...) const {
    if (!m_debugLog) return;
    std::va_list args;
    va_start(args, format);
    __android_log_vprint(ANDROID_LOG_INFO, kLogTag, format, args);
    va_end(args);
}

void AutoArmorModule::onInit() {
    using namespace bedrocktools::events;

    bus().subscribe<ScreenStateEvent>([this](auto& event) { onScreenState(event); });
    bus().subscribe<ContainerSlotSelectedEvent>([this](auto& event) { onSlotSelected(event); });
    bus().subscribe<ClientInstanceUpdateEvent>([this](auto&) { onUpdate(); });

    logLine(ANDROID_LOG_WARN, "AutoArmor: quick-move=%s, drop=%s",
            ContainerScreenController::available() ? "available" : "missing",
            ContainerScreenController::dropAvailable() ? "available" : "missing");
}

void AutoArmorModule::onDisable() {
    endSession();
    if (m_statusSubmitted) {
        pl::modmenu::submitDrawCommands(moduleId, std::span<const pl::modmenu::DrawCommand>{});
        m_statusSubmitted = false;
    }
}

void AutoArmorModule::loadConfig(const nlohmann::json& json) {
    Module::loadConfig(json);

    int delay = m_delayMs;
    bool swapWorn = m_swapWorn;
    bool keepElytra = m_keepElytra;
    bool dropLeftoverArmor = m_dropLeftoverArmor;
    bool debugLog = m_debugLog;
    if (json.contains("delay")) delay = std::clamp(json["delay"].get<int>(), kMinDelayMs, kMaxDelayMs);
    if (json.contains("swapWorn")) swapWorn = json["swapWorn"].get<bool>();
    if (json.contains("keepElytra")) keepElytra = json["keepElytra"].get<bool>();
    if (json.contains("dropLeftoverArmor")) dropLeftoverArmor = json["dropLeftoverArmor"].get<bool>();
    if (json.contains("debugLog")) debugLog = json["debugLog"].get<bool>();

    if (delay != m_delayMs || swapWorn != m_swapWorn || keepElytra != m_keepElytra ||
        dropLeftoverArmor != m_dropLeftoverArmor) {
        // Start over with the new rules: nothing is in flight, so the next step
        // only looks at the game state.
        m_issued = IssuedMove{};
        m_snapshot = Snapshot{};
        m_repeats = 0;
        m_failedKey.clear();
    }
    m_delayMs = delay;
    m_swapWorn = swapWorn;
    m_keepElytra = keepElytra;
    m_dropLeftoverArmor = dropLeftoverArmor;
    m_debugLog = debugLog;
}

void AutoArmorModule::saveConfig(nlohmann::json& json) {
    Module::saveConfig(json);
    json["delay"] = clampedDelayMs();
    json["swapWorn"] = m_swapWorn;
    json["keepElytra"] = m_keepElytra;
    json["dropLeftoverArmor"] = m_dropLeftoverArmor;
    json["debugLog"] = m_debugLog;
}

int AutoArmorModule::clampedDelayMs() const {
    return std::clamp(m_delayMs, kMinDelayMs, kMaxDelayMs);
}

// The screen events only record state. Nothing here calls into the game: the
// open, close and click paths of the game are never re-entered, which is what
// keeps a screen that is being closed or a slot that is being tapped from ever
// having this module run inside it.
void AutoArmorModule::onScreenState(const bedrocktools::events::ScreenStateEvent& event) {
    using namespace bedrocktools::events;
    if (event.screen != ScreenKind::Container) return;

    if (event.phase == ScreenPhase::Closed) {
        if (m_active && (event.controller == m_controller || !event.controller)) endSession();
        return;
    }

    // Another screen opening means the one this session belonged to is gone.
    if (m_active && event.controller != m_controller) endSession();
    if (!enabled || !event.controller) return;

    // The screen is looked at on the next step, not here.
    m_controller = event.controller;
    m_active = event.controller != nullptr;
    m_stopped = false;
    m_inventoryScreen = false;
    m_armorBound = false;
    m_digestLogged = false;
    m_hotbarNoticed = false;
    m_dropNoticed = false;
    m_snapshot = Snapshot{};
    m_issued = IssuedMove{};
    m_repeats = 0;
    m_moves = 0;
    m_failedKey.clear();
    m_settleWaits = 0;
    m_settleWarned = false;
    m_touchBlockedSince = TimePoint{};
    m_touchWarned = false;
    m_openSettleUntil = Clock::now() + std::chrono::milliseconds(kOpenSettleMs);
    reschedule();
}

// A tap inside a screen is the player moving something by hand. The module does
// not call into the game here either - it only notes the time, and stays quiet
// for a moment afterwards.
void AutoArmorModule::onSlotSelected(const bedrocktools::events::ContainerSlotSelectedEvent& event) {
    if (!enabled || !event.controller || event.afterSelection) return;
    m_lastTouchAt = Clock::now();

    // The tap names the collection the player touched, so a screen whose class
    // name and armor collection could not be read is still recognized when the
    // player taps their own inventory: the game itself is saying which
    // collection belongs to this screen.
    const bool ownCollection = event.collectionName == kInventoryCollection ||
                               event.collectionName == kHotbarCollection ||
                               event.collectionName == kArmorCollection;
    if (!ownCollection) return;
    if (m_active && m_controller == event.controller) return;

    if (m_active) endSession();
    m_controller = event.controller;
    m_active = true;
    // Which screen this is stays open: the tap says the game sent a slot
    // selection for one of the player's own collections, and a storage screen
    // binds those too. The next step asks the screen itself (the armor slots it
    // binds, and whether it holds a container of its own) before anything is
    // moved, so a tap inside a chest screen never turns that screen into one the
    // module acts on.
    m_inventoryScreen = false;
    m_armorBound = false;
    m_stopped = false;
    m_digestLogged = false;
    m_dropNoticed = false;
    m_snapshot = Snapshot{};
    m_issued = IssuedMove{};
    m_repeats = 0;
    m_moves = 0;
    m_failedKey.clear();
    // The tap is the player's own move; the module waits the same moment it
    // waits after any other tap before it does anything.
    m_openSettleUntil = Clock::now() + std::chrono::milliseconds(kTouchQuietMs);
    logLine(ANDROID_LOG_WARN, "AutoArmor: screen taken over from a tap (%s[%d]); it is checked next",
            event.collectionName.c_str(), event.index);
    setStatus("working", "looking at your inventory");
    reschedule();
}

void AutoArmorModule::onUpdate() {
    if (!enabled) return;
    refreshStatus();
    if (!m_active || !m_controller || m_stopped) return;
    if (Clock::now() < m_nextStepAt) return;
    step();
}

void AutoArmorModule::step() {
    const TimePoint now = Clock::now();

    void* player = localPlayer();
    if (!player) {
        reschedule();
        return;
    }

    // The screen is looked at before anything is moved, and again before every
    // move: the session may have been taken over from a tap on a screen that is
    // not the player's own, and on such a screen the same quick-move means "into
    // the container". Everything here is read-only. The screen gets a moment to
    // build itself first: its container bindings are not all there the instant
    // its open event fires.
    if (!m_inventoryScreen && !m_armorBound) {
        if (now < m_openSettleUntil) {
            reschedule();
            return;
        }
        const std::string className = shortClassName(objectClassName(m_controller));
        const bool classMatch = isInventoryScreenClass(className);
        const bool armorBound = armorCollectionBound(m_controller);
        const bool containerBound = containerCollectionBound(m_controller);
        if (containerBound || (!armorBound && !classMatch)) {
            logLine(ANDROID_LOG_WARN,
                    "AutoArmor: screen ignored (class=%s, armor-collection=%s, container-collection=%s)",
                    className.empty() ? "unreadable" : className.c_str(),
                    armorBound ? "bound" : "not-bound", containerBound ? "bound" : "not-bound");
            setStatus("not the inventory screen",
                      containerBound ? "a container screen: the armor stays in your inventory"
                                     : (className.empty() ? "this screen is not recognized" : className));
            endSession();
            return;
        }
        m_inventoryScreen = true;
        m_armorBound = armorBound;
        m_snapshot = Snapshot{};
        // What the screen reports, so a build whose collections differ can be
        // read off the log instead of guessed at.
        int armorSlots = 0;
        for (int slot = 0; slot < cheststealer::kArmorSlotCount; ++slot) {
            if (screenSlotExists(m_controller, kArmorCollection, slot)) ++armorSlots;
        }
        const bool inventorySlot = screenSlotExists(m_controller, kInventoryCollection, 0);
        const bool hotbarSlot = screenSlotExists(m_controller, kHotbarCollection, 0);
        logLine(ANDROID_LOG_WARN,
                "AutoArmor: inventory screen taken over (class=%s, armor-slots=%d/4, "
                "inventory_items=%s, hotbar_items=%s)",
                className.empty() ? "unreadable" : className.c_str(), armorSlots,
                inventorySlot ? "bound" : "not-bound", hotbarSlot ? "bound" : "not-bound");
        setStatus("working", "looking at your inventory");
        reschedule();
        return;
    }

    const WornArmor worn = readWornArmor(player);
    const Snapshot snapshot = takeSnapshot(player);

    // A move that was issued is judged here, from the game's state only.
    if (m_issued.kind != IssuedMove::Kind::None) {
        judgeLastMove(worn, player, snapshot);
        m_snapshot = snapshot;
        if (m_stopped) return;
        // The step after a move never issues another one.
        reschedule();
        return;
    }

    // The game has to sit still for a whole step before anything is moved: no
    // move lands on top of another move, or on top of something the player just
    // did by hand.
    if (!snapshot.sameAs(m_snapshot)) {
        m_snapshot = snapshot;
        debug("AutoArmor: the inventory changed; waiting for it to settle");
        if (++m_settleWaits >= 8 && !m_settleWarned) {
            // Eight steps (two seconds by default) of change after change: say
            // so, because "nothing happens" and "something else is moving items"
            // look the same from the outside.
            m_settleWarned = true;
            logLine(ANDROID_LOG_WARN,
                    "AutoArmor: the inventory keeps changing - is another module or the player "
                    "moving items?");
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
        // A screen that reports slot selections over and over on its own would
        // otherwise keep the module quiet forever, so the wait is bounded.
        if (now - m_touchBlockedSince > std::chrono::seconds(3)) {
            if (!m_touchWarned) {
                m_touchWarned = true;
                logLine(ANDROID_LOG_WARN,
                        "AutoArmor: the screen keeps reporting slot selections; carrying on");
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

    Candidate candidate;
    const bool hasCandidate = findCandidate(worn, player, candidate);

    // Nothing to equip. With "Drop Leftover Armor" on, the weaker pieces that
    // did not win their slot are dropped one by one instead of staying in the
    // grid. A build without the game's drop handler is told so once, and the
    // screen goes quiet the way it did before the rule existed.
    DropTarget drop;
    bool hasDrop = false;
    if (!hasCandidate && m_dropLeftoverArmor) {
        if (ContainerScreenController::dropAvailable()) {
            hasDrop = findDropTarget(worn, player, drop);
        } else if (!m_dropNoticed) {
            m_dropNoticed = true;
            logLine(ANDROID_LOG_WARN,
                    "AutoArmor: this build has no drop - the leftover armor stays in the inventory");
        }
    }

    if (!hasCandidate && !hasDrop) {
        if (!m_digestLogged) {
            m_digestLogged = true;
            logInventoryDigest(player);
        }
        if (m_statusState != "stopped") {
            if (hotbarHoldsArmor(player)) {
                // What is in the hotbar cannot be moved by the module, so say
                // what to do about it instead of going quiet.
                if (!m_hotbarNoticed) {
                    m_hotbarNoticed = true;
                    logLine(ANDROID_LOG_WARN,
                            "AutoArmor: the hotbar holds armor - move the piece into the inventory "
                            "and it will be worn");
                }
                setStatus("working", "armor in your hotbar: move it into your inventory");
            } else if (m_dropLeftoverArmor && !ContainerScreenController::dropAvailable()) {
                setStatus("working", "leftover armor stays: no drop in this build");
            } else {
                setStatus("working", "nothing left to equip");
            }
        }
        reschedule();
        return;
    }

    if (m_moves >= kMaxMovesPerScreen) {
        debug("AutoArmor: move limit reached for this screen");
        m_stopped = true;
        setStatus("stopped", "too many moves for one screen");
        return;
    }

    if (hasDrop) {
        issueDrop(drop, snapshot);
        return;
    }

    if (candidate.action == Candidate::Action::Unequip) {
        issueUnequip(candidate, snapshot);
        return;
    }
    issueEquip(candidate, snapshot);
}

AutoArmorModule::WornArmor AutoArmorModule::readWornArmor(void* player) const {
    WornArmor worn;

    const bedrocktools::huditems::EquipmentStacks equipment =
        bedrocktools::huditems::getEquipmentStacks(player);
    for (int index = 0; index < cheststealer::kArmorSlotCount; ++index) {
        const ItemStack piece(equipment.armor[index]);
        if (piece.empty()) continue;

        worn.occupied[index] = true;
        const std::string name = cheststealer::unqualifiedItemName(piece.rawNameId());
        worn.names[index] = name;
        if (name == "elytra" || name.ends_with("_elytra")) {
            worn.elytra = true;
            continue;
        }

        cheststealer::ArmorSlot slot = cheststealer::armorSlotOf(name);
        if (!cheststealer::isArmorSlot(slot)) {
            // Without identifiers the class still says the piece is wearable,
            // and the equipment slot the game keeps it in says which one it is.
            if (!isArmorItemClass(shortClassName(objectClassName(piece.item())))) continue;
            slot = static_cast<cheststealer::ArmorSlot>(index);
        }
        worn.scored.remember(slot, cheststealer::armorScoreOf(piece, name));
        ++worn.measuredCount;
    }
    return worn;
}

AutoArmorModule::Snapshot AutoArmorModule::takeSnapshot(void* player) const {
    Snapshot snapshot;
    snapshot.valid = true;

    for (int index = 0; index < static_cast<int>(kInventorySlots); ++index) {
        const ReadStack stack = readStack(player, index);
        snapshot.inventory = mix(snapshot.inventory, stack.filled ? 1u : 0u);
        if (!stack.filled) continue;
        snapshot.inventory = hashText(snapshot.inventory, stack.name);
        snapshot.inventory = mix(snapshot.inventory, static_cast<std::uint64_t>(stack.itemId));
        snapshot.inventory = mix(snapshot.inventory, static_cast<std::uint64_t>(stack.count));
    }

    const bedrocktools::huditems::EquipmentStacks equipment =
        bedrocktools::huditems::getEquipmentStacks(player);
    for (int index = 0; index < cheststealer::kArmorSlotCount; ++index) {
        const ItemStack piece(equipment.armor[index]);
        snapshot.armor = mix(snapshot.armor, piece.empty() ? 0u : 1u);
        if (piece.empty()) continue;
        snapshot.armor = hashText(snapshot.armor, cheststealer::unqualifiedItemName(piece.rawNameId()));
        snapshot.armor = mix(snapshot.armor, static_cast<std::uint64_t>(piece.maxDamage() - piece.damage()));
    }
    return snapshot;
}

bool AutoArmorModule::locateInScreen(int stackIndex, const std::string& name, std::string& collection,
                                     int& index) const {
    collection.clear();
    index = -1;

    // The nine hotbar stacks are not movable at all: the hotbar is a collection
    // of its own, the screen does not register it for the game's quick-move, and
    // a call on it takes the game down (see the class comment). A piece that
    // sits only in the hotbar is reported to the player instead of being moved.
    if (stackIndex < static_cast<int>(kHotbarSlots)) return false;

    // A piece in the grid: the screen's own inventory collection - the one
    // collection the game's auto-place takes on this screen and the one
    // ChestStealer moves items with - numbered from the first grid slot or from
    // the hotbar, whichever the screen answers with.
    const int candidates[2] = {stackIndex - static_cast<int>(kHotbarSlots), stackIndex};

    for (const int choice : candidates) {
        if (choice < 0) continue;
        const ScreenSlot slot = screenSlot(m_controller, kInventoryCollection, choice);
        if (!slot) continue;
        // The screen's answer is compared with the player's own view of the
        // slot, so a build whose collections are laid out differently is caught
        // here - before any call is made.
        if (!name.empty() && !slot.name.empty() && slot.name != name) continue;
        collection = kInventoryCollection;
        index = choice;
        return true;
    }
    return false;
}

// Is the screen still one the module may move things on? Asked again right
// before a move, because the move is the only step here the game cannot undo: it
// has to be the player's own inventory screen, since on any other screen the same
// quick-move means "put it into the container" (and the drop the leftover rule
// runs is the drop callback this screen was built with).
bool AutoArmorModule::screenTakesMoves() const {
    return m_controller && looksLikeInventoryScreen(m_controller) && !containerCollectionBound(m_controller);
}

bool AutoArmorModule::hotbarHoldsArmor(void* player) const {
    const bedrocktools::huditems::ContainerSlots inventory =
        bedrocktools::huditems::playerInventory(player);
    if (!inventory) return false;
    for (std::size_t index = 0; index < inventory.count && index < kHotbarSlots; ++index) {
        const ReadStack piece = readStack(player, static_cast<int>(index));
        if (!piece.filled) continue;
        if (cheststealer::isArmorSlot(cheststealer::armorSlotOf(piece.name))) return true;
        if (piece.name.empty() &&
            isArmorItemClass(shortClassName(objectClassName(ItemStack(inventory.stack(index)).item())))) {
            return true;
        }
    }
    return false;
}

bool AutoArmorModule::findCandidate(const WornArmor& worn, void* player, Candidate& candidate) const {
    const bedrocktools::huditems::ContainerSlots inventory =
        bedrocktools::huditems::playerInventory(player);
    if (!inventory) return false;

    // A worn piece that comes off needs a free stack in the inventory to land
    // on: armor does not stack, so the game cannot put it anywhere else.
    bool hasFreeSlot = false;
    for (std::size_t index = 0; index < inventory.count && index < kInventorySlots; ++index) {
        if (ItemStack(inventory.stack(index)).empty()) {
            hasFreeSlot = true;
            break;
        }
    }

    // Every stack of the inventory grid takes part. The nine hotbar stacks do
    // not: the screen does not register the hotbar for the game's quick-move and
    // a call on it takes the game down, so a piece that sits only in the hotbar
    // cannot be moved - it is reported to the player instead (see
    // hotbarHoldsArmor) while the module goes on equipping what the grid holds.
    bool found = false;
    for (std::size_t index = kHotbarSlots; index < inventory.count && index < kInventorySlots; ++index) {
        const ReadStack piece = readStack(player, static_cast<int>(index));
        if (!piece.filled) continue;

        cheststealer::ArmorSlot slot = cheststealer::armorSlotOf(piece.name);
        bool slotUnknown = false;
        if (!cheststealer::isArmorSlot(slot)) {
            if (piece.name.empty()) {
                // The build does not let the module read identifiers: the item
                // class still says the piece is wearable, and the game itself
                // routes it into the slot it belongs to - but then the module
                // cannot compare it with what is worn, so it only fills empty
                // slots.
                const ItemStack handle(inventoryStack(player, static_cast<int>(index)));
                if (!isArmorItemClass(shortClassName(objectClassName(handle.item())))) continue;
                slotUnknown = true;
            } else {
                continue;
            }
        }
        if (m_keepElytra && !slotUnknown && worn.elytra && slot == cheststealer::ArmorSlot::Chestplate) {
            continue;
        }

        const cheststealer::ArmorScore score =
            cheststealer::armorScoreOf(ItemStack(inventoryStack(player, static_cast<int>(index))), piece.name);

        Candidate::Action action = Candidate::Action::Equip;
        if (slotUnknown) {
            // No slot known: equip only into an empty slot, and never take
            // anything off.
            bool anyFree = false;
            for (int armorSlot = 0; armorSlot < cheststealer::kArmorSlotCount; ++armorSlot) {
                if (!worn.occupied[armorSlot]) {
                    anyFree = true;
                    break;
                }
            }
            if (!anyFree) continue;
        } else {
            const std::size_t slotIndex = cheststealer::armorIndex(slot);
            if (!worn.scored.wouldImprove(slot, score)) continue;
            if (worn.occupied[slotIndex]) {
                const bool measured = worn.scored.known[slotIndex];
                const bool elytra = slot == cheststealer::ArmorSlot::Chestplate && worn.elytra;
                if ((!measured && !elytra) || !m_swapWorn || !hasFreeSlot) continue;
                action = Candidate::Action::Unequip;
            }
        }

        const bool better = !found ||
                            (candidate.action == Candidate::Action::Unequip &&
                             action == Candidate::Action::Equip) ||
                            (action == candidate.action && score.betterThan(candidate.score));
        if (!better) continue;

        candidate.action = action;
        candidate.slot = slotUnknown ? cheststealer::ArmorSlot::Helmet : slot;
        candidate.slotUnknown = slotUnknown;
        candidate.score = score;
        candidate.name = piece.name;
        candidate.stackIndex = static_cast<int>(index);
        candidate.wornName = (!slotUnknown && cheststealer::isArmorSlot(slot))
                                 ? worn.names[cheststealer::armorIndex(slot)]
                                 : std::string{};
        found = true;
    }
    return found;
}

bool AutoArmorModule::findDropTarget(const WornArmor& worn, void* player, DropTarget& target) const {
    const bedrocktools::huditems::ContainerSlots inventory =
        bedrocktools::huditems::playerInventory(player);
    if (!inventory) return false;

    // Every stack the player carries in the inventory grid is looked at, the
    // same way the equip rule does. A piece in the hotbar is left alone: the
    // screen does not register the hotbar's collection for the moves this module
    // makes, so a hotbar piece is reported instead of being dropped. The piece
    // is dropped only when the equip rule has finished with it for sure:
    //
    //   * no identifier at all on this build: a piece the module cannot name
    //     cannot be compared with the worn one, so it is never dropped;
    //   * the elytra and everything the game files under armor but never goes
    //     into one of the four slots: there is no "better" to be dropped for;
    //   * a slot the equip phase would still fill, or whose worn piece the
    //     module cannot measure: the module would still act on it, so it is
    //     not a leftover yet;
    //   * a piece that beats the worn one: the equip phase is meant to take
    //     it - unless "Swap Worn Armor" is off, in which case it stays too.
    for (std::size_t index = kHotbarSlots; index < inventory.count && index < kInventorySlots; ++index) {
        const ReadStack piece = readStack(player, static_cast<int>(index));
        if (!piece.filled || piece.name.empty()) continue;

        const cheststealer::ArmorSlot slot = cheststealer::armorSlotOf(piece.name);
        if (!cheststealer::isArmorSlot(slot)) continue;
        const std::size_t slotIndex = cheststealer::armorIndex(slot);
        if (!worn.occupied[slotIndex]) continue;
        if (!worn.scored.known[slotIndex]) continue;

        const cheststealer::ArmorScore score =
            cheststealer::armorScoreOf(ItemStack(inventoryStack(player, static_cast<int>(index))), piece.name);
        if (worn.scored.wouldImprove(slot, score)) continue;

        target.stackIndex = static_cast<int>(index);
        target.slot = slot;
        target.name = piece.name;
        return true;
    }
    return false;
}

void AutoArmorModule::judgeLastMove(const WornArmor& worn, void* player, const Snapshot& snapshot) {
    const IssuedMove move = m_issued;
    m_issued = IssuedMove{};

    const std::size_t slotIndex = cheststealer::armorIndex(move.slot);
    bool landed = false;

    bool movedWithoutWearing = false;
    if (move.kind == IssuedMove::Kind::Equip) {
        if (move.name.empty()) {
            // This build does not let the module read identifiers, so "the piece
            // left its slot" cannot be asked by name; anything having changed at
            // all is the answer.
            landed = !snapshot.sameAs(move.before);
        } else {
            // The piece left the stack it was in. Its only destinations are the
            // armor slot it belongs to and an empty inventory stack (armor does
            // not stack, so the game cannot merge it somewhere else).
            const ReadStack after = readStack(player, move.stackIndex);
            landed = !after.filled || after.name != move.name;
        }
        if (landed) {
            movedWithoutWearing = snapshot.armor == move.armorBefore;
            if (movedWithoutWearing) {
                // It moved, but no armor slot changed: this build routes the
                // piece elsewhere, and moving it again would only shuffle the
                // inventory.
                debug("AutoArmor: the piece left its slot but the armor slot did not take it");
            }
        }
    } else if (move.kind == IssuedMove::Kind::Unequip) {
        // The armor slot is no longer occupied by that piece - by name, so a
        // piece the module cannot measure (an elytra it took off because "Keep
        // Elytra" is off) is judged the same way.
        landed = !worn.occupied[slotIndex] || worn.names[slotIndex] != move.name;
    } else if (move.kind == IssuedMove::Kind::Drop) {
        // The piece left the stack it was in. Its only other destination is
        // the ground - a drop cannot merge it somewhere else, armor does not
        // stack. A drop always carries the piece's name, so the name check is
        // the one that runs.
        const ReadStack after = readStack(player, move.stackIndex);
        landed = move.name.empty() ? !snapshot.sameAs(move.before)
                                   : !after.filled || after.name != move.name;
    }

    const char* kindName = move.kind == IssuedMove::Kind::Equip
                               ? "equip"
                               : (move.kind == IssuedMove::Kind::Unequip ? "unequip" : "drop");

    if (landed && !movedWithoutWearing) {
        m_repeats = 0;
        m_failedKey.clear();
        debug("AutoArmor: %s landed", kindName);
        return;
    }

    // The move did not change anything. Retry it a few times, then give up on
    // this screen with a message instead of looping.
    const std::string key = std::string(kindName) + "#" +
                            std::to_string(move.stackIndex) + "#" + std::to_string(static_cast<int>(move.slot));
    if (key == m_failedKey) {
        ++m_repeats;
    } else {
        m_failedKey = key;
        m_repeats = 1;
    }

    debug("AutoArmor: the move did not land (time %d)", m_repeats);
    const int limit = movedWithoutWearing ? 2 : kMaxRepeats;
    if (m_repeats >= limit) {
        m_stopped = true;
        setStatus("stopped",
                  movedWithoutWearing ? "the game moves the piece but does not wear it"
                                      : "the game does not move this piece");
        logLine(ANDROID_LOG_WARN,
                "AutoArmor: giving up on this screen - the %s on %s#%d did not change anything",
                kindName, move.kind == IssuedMove::Kind::Unequip ? "armor" : "inventory", move.stackIndex);
    }
}

void AutoArmorModule::issueEquip(const Candidate& candidate, const Snapshot& before) {
    if (!ContainerScreenController::available()) {
        m_stopped = true;
        setStatus("stopped", "this build has no quick-move");
        return;
    }
    if (!screenTakesMoves()) {
        // The screen went away, or it is not one the module may move on.
        m_stopped = true;
        setStatus("stopped", "the screen is not the inventory screen");
        logLine(ANDROID_LOG_WARN, "AutoArmor: the screen is gone or is not the inventory screen");
        return;
    }

    // Ask the screen where the piece is first: the module never hands the
    // game's auto-place a collection and index it has not just read back, and a
    // piece the screen does not show where the module thinks it is stays where
    // it is.
    std::string collection;
    int index = -1;
    if (!locateInScreen(candidate.stackIndex, candidate.name, collection, index)) {
        debug("AutoArmor: the screen does not show inventory slot %d%s", candidate.stackIndex,
              candidate.name.empty() ? "" : (" (" + candidate.name + ")").c_str());
        setStatus(m_statusState.empty() ? "working" : m_statusState, "the screen does not show that piece");
        reschedule();
        return;
    }

    if (!quickMove(m_controller, collection, index)) {
        m_stopped = true;
        setStatus("stopped", "the quick-move call failed");
        return;
    }

    m_issued.kind = IssuedMove::Kind::Equip;
    m_issued.slot = candidate.slot;
    m_issued.name = candidate.name;
    m_issued.stackIndex = candidate.stackIndex;
    m_issued.collection = collection;
    m_issued.index = index;
    m_issued.before = before;
    m_issued.armorBefore = before.armor;
    ++m_moves;
    debug("AutoArmor: quick-moving %s[%d]%s", collection.c_str(), index,
          candidate.name.empty() ? "" : (" (" + candidate.name + ")").c_str());
    setStatus("working", "moving " + (candidate.name.empty() ? std::string("a piece") : candidate.name));
    reschedule();
}

void AutoArmorModule::issueUnequip(const Candidate& candidate, const Snapshot& before) {
    const int index = static_cast<int>(cheststealer::armorIndex(candidate.slot));
    if (!ContainerScreenController::available()) {
        m_stopped = true;
        setStatus("stopped", "this build has no quick-move");
        return;
    }
    if (!screenTakesMoves()) {
        m_stopped = true;
        setStatus("stopped", "the screen is not the inventory screen");
        logLine(ANDROID_LOG_WARN, "AutoArmor: the screen is gone or is not the inventory screen");
        return;
    }
    if (!armorSlotShows(m_controller, index, candidate.wornName)) {
        // The screen does not show the worn piece in that armor slot, so the
        // take-off is not issued.
        debug("AutoArmor: the screen does not show the worn piece in armor_items[%d]", index);
        setStatus("stopped", "the screen does not show the armor slot");
        m_stopped = true;
        return;
    }
    logLine(ANDROID_LOG_WARN, "AutoArmor: taking the worn %s off (armor_items[%d])",
            candidate.wornName.empty() ? "piece" : candidate.wornName.c_str(), index);
    if (!quickMove(m_controller, kArmorCollection, index)) {
        m_stopped = true;
        setStatus("stopped", "the quick-move call failed");
        return;
    }

    m_issued.kind = IssuedMove::Kind::Unequip;
    m_issued.slot = candidate.slot;
    m_issued.name = candidate.wornName;
    m_issued.stackIndex = index;
    m_issued.before = before;
    ++m_moves;
    debug("AutoArmor: quick-moving the worn piece out of armor_items[%d]", index);
    setStatus("working", "taking the worn piece off");
    reschedule();
}

void AutoArmorModule::issueDrop(const DropTarget& target, const Snapshot& before) {
    if (!ContainerScreenController::dropAvailable()) {
        // step() already checked this before calling; keep the guard so a
        // future caller cannot hand a missing handler to the screen.
        if (!m_dropNoticed) {
            m_dropNoticed = true;
            logLine(ANDROID_LOG_WARN,
                    "AutoArmor: this build has no drop - the leftover armor stays in the inventory");
        }
        setStatus("working", "leftover armor stays: no drop in this build");
        reschedule();
        return;
    }
    // The drop runs through the screen's own drop callback, and that callback is
    // the one the inventory screen was built with: it is only called while this
    // screen still is that screen.
    if (!screenTakesMoves()) {
        m_stopped = true;
        setStatus("stopped", "the screen is not the inventory screen");
        logLine(ANDROID_LOG_WARN, "AutoArmor: the screen is gone or is not the inventory screen");
        return;
    }

    // Ask the screen where the piece is, exactly as an equip does: the module
    // never hands the game a collection and index it has not just read back,
    // and a piece the screen does not show where the module thinks it is stays
    // where it is.
    std::string collection;
    int index = -1;
    if (!locateInScreen(target.stackIndex, target.name, collection, index)) {
        debug("AutoArmor: the screen does not show inventory slot %d (%s)", target.stackIndex,
              target.name.c_str());
        setStatus(m_statusState.empty() ? "working" : m_statusState, "the screen does not show that piece");
        reschedule();
        return;
    }

    const ContainerScreenController screen(m_controller);
    if (!screen.dropItem(collection, index)) {
        m_stopped = true;
        setStatus("stopped", "the drop call failed");
        return;
    }

    m_issued.kind = IssuedMove::Kind::Drop;
    m_issued.slot = target.slot;
    m_issued.name = target.name;
    m_issued.stackIndex = target.stackIndex;
    m_issued.collection = collection;
    m_issued.index = index;
    m_issued.before = before;
    m_issued.armorBefore = before.armor;
    ++m_moves;
    debug("AutoArmor: dropping %s[%d] (%s)", collection.c_str(), index, target.name.c_str());
    setStatus("working", "dropping " + target.name);
    reschedule();
}

// What the inventory holds, in one line. This is what a report about the module
// not working needs: it says whether the build lets the module read identifiers
// at all, and what the module sees in the slots.
void AutoArmorModule::logInventoryDigest(void* player) {
    const bedrocktools::huditems::ContainerSlots inventory =
        bedrocktools::huditems::playerInventory(player);
    if (!inventory) {
        m_namesUnreadable = true;
        setStatus("no inventory", "the player container is unreadable");
        logLine(ANDROID_LOG_WARN, "AutoArmor: the inventory container is unreadable");
        return;
    }

    int filled = 0;
    int named = 0;
    int wearable = 0;
    std::string sample;
    for (std::size_t index = 0; index < inventory.count && index < kInventorySlots; ++index) {
        const ReadStack stack = readStack(player, static_cast<int>(index));
        if (!stack.filled) continue;
        ++filled;
        if (!stack.name.empty()) ++named;
        const bool armorClass =
            isArmorItemClass(shortClassName(objectClassName(ItemStack(inventory.stack(index)).item())));
        if (cheststealer::isArmorSlot(cheststealer::armorSlotOf(stack.name)) || armorClass) ++wearable;
        if (sample.size() < 200) {
            if (!sample.empty()) sample += ", ";
            sample += stack.name.empty() ? std::string("(no identifier)") : stack.name;
        }
    }

    std::string hotbarSample;
    for (int index = 0; index < static_cast<int>(kHotbarSlots); ++index) {
        const ReadStack stack = readStack(player, index);
        if (!stack.filled) continue;
        if (!hotbarSample.empty()) hotbarSample += ", ";
        hotbarSample += stack.name.empty() ? std::string("(no identifier)") : stack.name;
    }

    if (named == 0 && filled > 0) m_namesUnreadable = true;
    logLine(ANDROID_LOG_WARN,
            "AutoArmor: inventory %zu slots, %d filled, %d with an identifier, %d wearable [%s]",
            inventory.count, filled, named, wearable, sample.c_str());
    logLine(ANDROID_LOG_WARN, "AutoArmor: hotbar [%s]",
            hotbarSample.empty() ? "" : hotbarSample.c_str());
    if (m_namesUnreadable) {
        logLine(ANDROID_LOG_WARN,
                "AutoArmor: this build does not let the module read item identifiers; only empty "
                "armor slots are filled");
        setStatus("identifiers unreadable", "only empty armor slots are filled");
    }
}

void AutoArmorModule::endSession() {
    m_active = false;
    m_inventoryScreen = false;
    m_armorBound = false;
    m_stopped = false;
    m_namesUnreadable = false;
    m_digestLogged = false;
    m_controller = nullptr;
    m_moves = 0;
    m_repeats = 0;
    m_failedKey.clear();
    m_snapshot = Snapshot{};
    m_issued = IssuedMove{};
    m_statusUntil = Clock::now() + std::chrono::milliseconds(kStatusHoldMs);
}

void AutoArmorModule::reschedule() {
    m_nextStepAt = Clock::now() + std::chrono::milliseconds(clampedDelayMs());
}

void AutoArmorModule::setStatus(const std::string& state, const std::string& action) {
    m_statusState = state;
    m_statusAction = action;
    // The line stays up after the screen closes, so the outcome can be read.
    m_statusUntil = Clock::now() + std::chrono::milliseconds(kStatusHoldMs);
    m_statusSubmitted = false;
}

// Two lines of text under the mod menu's overlay: the state of the module and the
// last thing it did or could not do. It is the on-screen half of the log, so a
// build where the module does nothing says why without a logcat reader.
void AutoArmorModule::refreshStatus() {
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
        command.w = -1.0f; // right-aligned at x
        command.h = 12.0f;
        command.color = color;
        command.size = 12.0f;
        command.text = text;
        commands[count++] = std::move(command);
    };

    add("AutoArmor: " + m_statusState, 0xFFFFD24Du, 6.0f);
    if (!m_statusAction.empty()) add(m_statusAction, 0xFFFFFFFFu, 21.0f);

    pl::modmenu::submitDrawCommands(moduleId, std::span<const pl::modmenu::DrawCommand>(commands.data(), count));
    m_statusSubmitted = true;
}
