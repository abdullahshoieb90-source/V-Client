#include "autototem.hpp"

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
constexpr const char* kLogTag = "AutoTotem";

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
// quick-move is given, and it is the collection AutoArmor already moves items
// in and out of on a device.
constexpr std::size_t kInventorySlots = 36;
constexpr std::size_t kHotbarSlots = 9;

constexpr const char* kInventoryCollection = "inventory_items";
constexpr const char* kHotbarCollection = "hotbar_items";
constexpr const char* kArmorCollection = "armor_items";

// The totem of undying, the one item the module looks for. The same identifier
// the Totem Counter counts, so what the module moves and what the counter
// shows agree.
constexpr std::string_view kTotemName = "totem";

// The chest armor slot, the only armor slot the module ever reads or writes.
constexpr int kChestSlot = static_cast<int>(cheststealer::ArmorSlot::Chestplate);

// Time the screen is given to build itself before the first move.
constexpr int kOpenSettleMs = 500;
// Time the module stays quiet after the player taps a slot, so it never moves a
// totem while the player is moving one by hand.
constexpr int kTouchQuietMs = 1000;
// How often the same move may not land before the module stops for this screen.
constexpr int kMaxRepeats = 4;
// How many moves one visit to the inventory screen may take. A swap is two
// moves, so this allows several of them without risking a loop.
constexpr int kMaxMovesPerScreen = 12;
// How long the status line stays up after the inventory screen is closed.
constexpr int kStatusHoldMs = 8000;

// ClientInstance::getLocalPlayer through the vtable. The launcher modules run
// inside the mod library itself, where the BedrockToolsPlus API lookup
// (sdk::ClientInstance::current) resolves nothing, so the same direct call the
// AutoArmor module makes is used here.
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
// compiler puts in front of every vtable. A pure read, safe anywhere.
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
// builds both). Matched loosely on purpose, the way AutoArmor does it: a class
// the game renames still says what it is.
bool isInventoryScreenClass(std::string_view name) {
    return name.find("CraftingScreenController") != std::string_view::npos ||
           name.find("InventoryScreenController") != std::string_view::npos;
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
// even when it is empty - which is exactly the state the chest slot is in when
// there is a totem to equip - so this is asked separately from "does the slot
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
    int maxDamage = 0;
    int damage = 0;
};

ReadStack readStack(void* player, int stackIndex) {
    ReadStack result;
    void* handle = inventoryStack(player, stackIndex);
    if (!handle) return result;
    const ItemStack stack(handle);
    if (stack.empty()) return result;
    result.filled = true;
    result.name = cheststealer::unqualifiedItemName(stack.rawNameId());
    result.maxDamage = stack.maxDamage();
    result.damage = stack.damage();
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

AutoTotemModule::AutoTotemModule()
    : Module("AutoTotem",
             "Keeps a totem of undying in your chest armor slot while the inventory screen is "
             "open: it equips one when the slot is empty and swaps a damaged totem for a fresher "
             "one from your inventory.") {}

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

    logLine(ANDROID_LOG_WARN, "AutoTotem: quick-move=%s",
            ContainerScreenController::available() ? "available" : "missing");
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

    int delay = m_delayMs;
    bool swapWorn = m_swapWornTotem;
    bool replaceChestplate = m_replaceChestplate;
    bool debugLog = m_debugLog;
    if (json.contains("delay")) delay = std::clamp(json["delay"].get<int>(), kMinDelayMs, kMaxDelayMs);
    if (json.contains("swapWornTotem")) swapWorn = json["swapWornTotem"].get<bool>();
    if (json.contains("replaceChestplate")) replaceChestplate = json["replaceChestplate"].get<bool>();
    if (json.contains("debugLog")) debugLog = json["debugLog"].get<bool>();

    if (delay != m_delayMs || swapWorn != m_swapWornTotem || replaceChestplate != m_replaceChestplate) {
        // Start over with the new rules: nothing is in flight, so the next step
        // only looks at the game state.
        m_issued = IssuedMove{};
        m_snapshot = Snapshot{};
        m_repeats = 0;
        m_failedKey.clear();
    }
    m_delayMs = delay;
    m_swapWornTotem = swapWorn;
    m_replaceChestplate = replaceChestplate;
    m_debugLog = debugLog;
}

void AutoTotemModule::saveConfig(nlohmann::json& json) {
    Module::saveConfig(json);
    json["delay"] = clampedDelayMs();
    json["swapWornTotem"] = m_swapWornTotem;
    json["replaceChestplate"] = m_replaceChestplate;
    json["debugLog"] = m_debugLog;
}

int AutoTotemModule::clampedDelayMs() const {
    return std::clamp(m_delayMs, kMinDelayMs, kMaxDelayMs);
}

// The screen events only record state. Nothing here calls into the game: the
// open, close and click paths of the game are never re-entered, which is what
// keeps a screen that is being closed or a slot that is being tapped from ever
// having this module run inside it.
void AutoTotemModule::onScreenState(const bedrocktools::events::ScreenStateEvent& event) {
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
    m_namesNoticed = false;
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
void AutoTotemModule::onSlotSelected(const bedrocktools::events::ContainerSlotSelectedEvent& event) {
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
    m_inventoryScreen = true;
    m_armorBound = true;
    m_stopped = false;
    m_digestLogged = false;
    m_namesNoticed = false;
    m_snapshot = Snapshot{};
    m_issued = IssuedMove{};
    m_repeats = 0;
    m_moves = 0;
    m_failedKey.clear();
    // The tap is the player's own move; the module waits the same moment it
    // waits after any other tap before it does anything.
    m_openSettleUntil = Clock::now() + std::chrono::milliseconds(kTouchQuietMs);
    logLine(ANDROID_LOG_WARN, "AutoTotem: inventory screen taken over from a tap (%s[%d])",
            event.collectionName.c_str(), event.index);
    setStatus("working", "looking at your inventory");
    reschedule();
}

void AutoTotemModule::onUpdate() {
    if (!enabled) return;
    refreshStatus();
    if (!m_active || !m_controller || m_stopped) return;
    if (Clock::now() < m_nextStepAt) return;
    step();
}

void AutoTotemModule::step() {
    const TimePoint now = Clock::now();

    void* player = localPlayer();
    if (!player) {
        reschedule();
        return;
    }

    // The first step of a session decides whether the screen is the one this
    // module acts on. Everything here is read-only. The screen gets a moment to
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
        if (!armorBound && !classMatch) {
            logLine(ANDROID_LOG_WARN, "AutoTotem: screen ignored (class=%s, armor-collection=%s)",
                    className.empty() ? "unreadable" : className.c_str(),
                    armorBound ? "bound" : "not-bound");
            setStatus("not the inventory screen",
                      className.empty() ? "this screen is not recognized" : className);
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
                "AutoTotem: inventory screen taken over (class=%s, armor-slots=%d/4, "
                "inventory_items=%s, hotbar_items=%s)",
                className.empty() ? "unreadable" : className.c_str(), armorSlots,
                inventorySlot ? "bound" : "not-bound", hotbarSlot ? "bound" : "not-bound");
        setStatus("working", "looking at your inventory");
        reschedule();
        return;
    }

    const WornChest worn = readWornChest(player);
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
        debug("AutoTotem: the inventory changed; waiting for it to settle");
        if (++m_settleWaits >= 8 && !m_settleWarned) {
            // Eight steps (two seconds by default) of change after change: say
            // so, because "nothing happens" and "something else is moving
            // items" look the same from the outside.
            m_settleWarned = true;
            logLine(ANDROID_LOG_WARN,
                    "AutoTotem: the inventory keeps changing - is another module or the player "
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
                        "AutoTotem: the screen keeps reporting slot selections; carrying on");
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

    NoMove reason = NoMove::Done;
    Candidate candidate;
    if (!findCandidate(worn, player, candidate, reason)) {
        if (!m_digestLogged) {
            m_digestLogged = true;
            logInventoryDigest(player);
        }
        if (reason == NoMove::NoNames) {
            // A totem cannot be told from any other item on this build. The
            // reason is said once, on the status line and in the log.
            m_namesUnreadable = true;
            if (!m_namesNoticed) {
                m_namesNoticed = true;
                logLine(ANDROID_LOG_WARN,
                        "AutoTotem: this build does not let the module read item identifiers; "
                        "it cannot tell a totem from anything else and does nothing");
            }
            setStatus("identifiers unreadable", "the module cannot find the totems");
        } else {
            switch (reason) {
                case NoMove::Done:
                    // Reachable only as: a pristine totem worn, a damaged
                    // totem worn with swapping turned off, or a plain
                    // chestplate worn with replacing turned off. (An empty
                    // slot with no totem carried is NoTotem, an elytra is
                    // Elytra.)
                    if (worn.totem) {
                        setStatus("working", worn.damage > 0 ? "damaged totem on you: swapping is off"
                                                            : "a fresh totem is on you");
                    } else {
                        setStatus("working", "a chestplate is on you: replacing is off");
                    }
                    break;
                case NoMove::NoFreeSlot:
                    setStatus("waiting", "the worn piece needs a free inventory slot");
                    break;
                case NoMove::NoBetter:
                    setStatus("working", "the worn totem is already the freshest one");
                    break;
                case NoMove::NoTotem:
                    setStatus("working", "no totem in your inventory");
                    break;
                case NoMove::Elytra:
                    setStatus("working", "an elytra is on you: never touched");
                    break;
                case NoMove::WornUnmeasurable:
                    setStatus("working", "the worn chest piece cannot be identified");
                    break;
                case NoMove::NoNames:
                    break; // handled above
            }
        }
        reschedule();
        return;
    }

    if (m_moves >= kMaxMovesPerScreen) {
        debug("AutoTotem: move limit reached for this screen");
        m_stopped = true;
        setStatus("stopped", "too many moves for one screen");
        return;
    }

    if (candidate.action == Candidate::Action::Unequip) {
        issueUnequip(candidate, snapshot);
        return;
    }
    issueEquip(candidate, player, snapshot);
}

AutoTotemModule::WornChest AutoTotemModule::readWornChest(void* player) const {
    WornChest worn;

    const bedrocktools::huditems::EquipmentStacks equipment =
        bedrocktools::huditems::getEquipmentStacks(player);
    const ItemStack piece(equipment.armor[kChestSlot]);
    if (piece.empty()) return worn;

    worn.occupied = true;
    worn.name = cheststealer::unqualifiedItemName(piece.rawNameId());
    if (worn.name.empty()) return worn;

    if (worn.name == "elytra" || worn.name.ends_with("_elytra")) {
        worn.elytra = true;
        return worn;
    }
    if (worn.name == kTotemName) {
        worn.totem = true;
        worn.damage = piece.damage();
    }
    return worn;
}

AutoTotemModule::Snapshot AutoTotemModule::takeSnapshot(void* player) const {
    Snapshot snapshot;
    snapshot.valid = true;

    for (int index = 0; index < static_cast<int>(kInventorySlots); ++index) {
        const ReadStack stack = readStack(player, index);
        snapshot.inventory = mix(snapshot.inventory, stack.filled ? 1u : 0u);
        if (!stack.filled) continue;
        snapshot.inventory = hashText(snapshot.inventory, stack.name);
        snapshot.inventory = mix(snapshot.inventory, static_cast<std::uint64_t>(stack.damage));
    }

    // All four armor slots take part, not just the chest: a move by AutoArmor
    // or by the player in any of them changes the fingerprint, and the module
    // waits for the game to settle again before it moves.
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

bool AutoTotemModule::hasFreeSlot(void* player) const {
    const bedrocktools::huditems::ContainerSlots inventory =
        bedrocktools::huditems::playerInventory(player);
    if (!inventory) return false;
    for (std::size_t index = 0; index < inventory.count && index < kInventorySlots; ++index) {
        if (ItemStack(inventory.stack(index)).empty()) return true;
    }
    return false;
}

bool AutoTotemModule::findCandidate(const WornChest& worn, void* player, Candidate& candidate,
                                    NoMove& reason) const {
    // One pass over the player's inventory: the freshest totem it carries (the
    // one with the least damage; of two equally fresh ones the earlier one in
    // the inventory, which keeps the choice stable), whether any stack is
    // filled at all, and whether any of them can be named.
    int bestIndex = -1;
    int bestDamage = 0;
    bool anyFilled = false;
    bool anyNamed = false;
    const bedrocktools::huditems::ContainerSlots inventory =
        bedrocktools::huditems::playerInventory(player);
    if (inventory) {
        for (std::size_t index = 0; index < inventory.count && index < kInventorySlots; ++index) {
            const ReadStack stack = readStack(player, static_cast<int>(index));
            if (!stack.filled) continue;
            anyFilled = true;
            if (!stack.name.empty()) anyNamed = true;
            if (stack.name != kTotemName) continue;
            if (bestIndex < 0 || stack.damage < bestDamage) {
                bestIndex = static_cast<int>(index);
                bestDamage = stack.damage;
            }
        }
    }
    const bool hasTotem = bestIndex >= 0;

    // No identifiers at all: a totem cannot be recognized, worn or carried, so
    // the module does nothing and says why.
    if (anyFilled && !anyNamed) {
        reason = NoMove::NoNames;
        return false;
    }

    if (worn.elytra) {
        reason = NoMove::Elytra;
        return false;
    }

    if (worn.totem) {
        if (worn.damage == 0) {
            // A pristine totem is already on: nothing fresher can be put on it.
            reason = NoMove::Done;
            return false;
        }
        if (!m_swapWornTotem) {
            reason = NoMove::Done;
            return false;
        }
        if (!hasTotem) {
            reason = NoMove::NoTotem;
            return false;
        }
        if (bestDamage >= worn.damage) {
            // The carried totems are as used or more used than the worn one:
            // swapping would only trade one used totem for another.
            reason = NoMove::NoBetter;
            return false;
        }
        if (!hasFreeSlot(player)) {
            reason = NoMove::NoFreeSlot;
            return false;
        }
        candidate.action = Candidate::Action::Unequip;
        candidate.name = worn.name;
        candidate.stackIndex = kChestSlot;
        candidate.damage = worn.damage;
        return true;
    }

    // The chest slot is empty or holds a plain chestplate.
    if (!hasTotem) {
        reason = NoMove::NoTotem;
        return false;
    }
    if (worn.occupied) {
        if (worn.name.empty()) {
            // A piece the module cannot measure is never taken off (the same
            // rule AutoArmor keeps): it might be anything, including a piece
            // the player wants to keep wearing.
            reason = NoMove::WornUnmeasurable;
            return false;
        }
        if (!m_replaceChestplate) {
            reason = NoMove::Done;
            return false;
        }
        if (!hasFreeSlot(player)) {
            reason = NoMove::NoFreeSlot;
            return false;
        }
        candidate.action = Candidate::Action::Unequip;
        candidate.name = worn.name;
        candidate.stackIndex = kChestSlot;
        candidate.damage = 0;
        return true;
    }

    candidate.action = Candidate::Action::Equip;
    candidate.name = std::string(kTotemName);
    candidate.stackIndex = bestIndex;
    candidate.damage = bestDamage;
    return true;
}

bool AutoTotemModule::locateInScreen(void* player, int stackIndex, const std::string& name,
                                      std::string& collection, int& index, bool& hotbar) const {
    hotbar = false;
    if (stackIndex < 0 || !player) return false;

    struct Location {
        const char* collection;
        int index;
        bool ownCollection;
    };
    Location candidates[2];
    int candidateCount = 0;

    if (stackIndex < static_cast<int>(kHotbarSlots)) {
        // A hotbar totem: the screen's own inventory collection may list the
        // hotbar first (the totem is at the hotbar's own index there), and
        // otherwise the totem is in the hotbar's own collection.
        candidates[candidateCount++] = {kInventoryCollection, stackIndex, true};
        candidates[candidateCount++] = {kHotbarCollection, stackIndex, false};
    } else {
        // A totem in the grid: the inventory collection, numbered from the
        // first grid slot or from the hotbar, whichever the screen answers
        // with.
        candidates[candidateCount++] = {kInventoryCollection, stackIndex - static_cast<int>(kHotbarSlots), true};
        candidates[candidateCount++] = {kInventoryCollection, stackIndex, true};
    }

    for (int choice = 0; choice < candidateCount; ++choice) {
        const Location& candidate = candidates[choice];
        if (candidate.index < 0) continue;
        const ScreenSlot slot = screenSlot(m_controller, candidate.collection, candidate.index);
        if (!slot) continue;
        // The screen's answer is compared with the player's own view of the
        // slot, so a build whose collections are laid out differently is caught
        // here - before any call is made.
        if (!name.empty() && !slot.name.empty() && slot.name != name) continue;
        collection = candidate.collection;
        index = candidate.index;
        hotbar = !candidate.ownCollection;
        return true;
    }
    return false;
}

void AutoTotemModule::judgeLastMove(const WornChest& worn, void* player, const Snapshot& snapshot) {
    const IssuedMove move = m_issued;
    m_issued = IssuedMove{};

    bool landed = false;
    bool movedWithoutWearing = false;

    if (move.kind == IssuedMove::Kind::Equip) {
        if (move.name.empty()) {
            // This build does not let the module read identifiers, so "the
            // totem left its slot" cannot be asked by name; anything having
            // changed at all is the answer.
            landed = !snapshot.sameAs(move.before);
        } else {
            // The totem left the stack it was in. Its only destinations are the
            // chest slot and an empty inventory stack (the totem does not
            // stack, so the game cannot merge it somewhere else).
            const ReadStack after = readStack(player, move.stackIndex);
            landed = !after.filled || after.name != move.name;
        }
        if (landed) {
            movedWithoutWearing = snapshot.armor == move.armorBefore;
            if (movedWithoutWearing) {
                // It moved, but no armor slot changed: this build routes the
                // totem elsewhere, and moving it again would only shuffle the
                // inventory.
                debug("AutoTotem: the totem left its slot but the chest slot did not take it");
            }
        }
    } else {
        // The chest slot is no longer occupied by that piece - by name, so the
        // unequip of a chestplate and the unequip of the worn totem are judged
        // the same way.
        landed = !worn.occupied || worn.name != move.name;
    }

    if (landed && !movedWithoutWearing) {
        m_repeats = 0;
        m_failedKey.clear();
        debug("AutoTotem: %s landed", move.kind == IssuedMove::Kind::Equip ? "the equip" : "the unequip");
        return;
    }

    // The move did not change anything. Retry it a few times, then give up on
    // this screen with a message instead of looping.
    const std::string key = std::string(move.kind == IssuedMove::Kind::Equip ? "equip#" : "unequip#") +
                            std::to_string(move.stackIndex);
    if (key == m_failedKey) {
        ++m_repeats;
    } else {
        m_failedKey = key;
        m_repeats = 1;
    }

    debug("AutoTotem: the move did not land (time %d)", m_repeats);
    const int limit = movedWithoutWearing ? 2 : kMaxRepeats;
    if (m_repeats >= limit) {
        m_stopped = true;
        setStatus("stopped",
                  movedWithoutWearing ? "the game moves the totem but does not wear it"
                                      : "the game does not move this totem");
        logLine(ANDROID_LOG_WARN,
                "AutoTotem: giving up on this screen - the quick-move on %s#%d did not change anything",
                move.kind == IssuedMove::Kind::Equip ? "inventory" : "armor", move.stackIndex);
    }
}

void AutoTotemModule::issueEquip(const Candidate& candidate, void* player, const Snapshot& before) {
    if (!ContainerScreenController::available()) {
        m_stopped = true;
        setStatus("stopped", "this build has no quick-move");
        return;
    }

    // Ask the screen where the totem is first: the module never hands the
    // game's auto-place a collection and index it has not just read back, and a
    // totem the screen does not show where the module thinks it is stays where
    // it is.
    std::string collection;
    int index = -1;
    bool hotbar = false;
    if (!locateInScreen(player, candidate.stackIndex, candidate.name, collection, index, hotbar)) {
        debug("AutoTotem: the screen does not show inventory slot %d%s", candidate.stackIndex,
              candidate.name.empty() ? "" : (std::string(" (") + candidate.name + ")").c_str());
        setStatus(m_statusState.empty() ? "working" : m_statusState,
                  candidate.stackIndex < static_cast<int>(kHotbarSlots)
                      ? "totem in your hotbar: move it into your inventory"
                      : "the screen does not show that totem");
        reschedule();
        return;
    }
    if (hotbar) {
        // The totem is only in the hotbar's own collection. The game's
        // quick-move resolves a collection through the map the screen
        // registered for it, so this is the one collection the screen may not
        // know; the call is named on its own line, so a failure points at
        // itself in the log.
        logLine(ANDROID_LOG_WARN,
                "AutoTotem: quick-moving from the hotbar's own collection (hotbar_items[%d])", index);
    }

    if (!quickMove(m_controller, collection, index)) {
        m_stopped = true;
        setStatus("stopped", "the quick-move call failed");
        return;
    }

    m_issued.kind = IssuedMove::Kind::Equip;
    m_issued.name = candidate.name;
    m_issued.stackIndex = candidate.stackIndex;
    m_issued.before = before;
    m_issued.armorBefore = before.armor;
    ++m_moves;
    debug("AutoTotem: quick-moving the totem (damage %d) from %s[%d]", candidate.damage,
          collection.c_str(), index);
    setStatus("working", "putting the totem on");
    reschedule();
}

void AutoTotemModule::issueUnequip(const Candidate& candidate, const Snapshot& before) {
    // The screen shows the chest slot; the piece that comes off is named so the
    // step after it can tell the unequip landed. The take-off is the same
    // quick-move on the chest's armor slot AutoArmor uses for its take-offs.
    const ScreenSlot onScreen = screenSlot(m_controller, kArmorCollection, kChestSlot);
    if (!onScreen) {
        debug("AutoTotem: the screen does not show the chest slot");
        m_stopped = true;
        setStatus("stopped", "the screen does not show the armor slot");
        return;
    }
    if (!onScreen.name.empty() && !candidate.name.empty() && onScreen.name != candidate.name) {
        // The chest slot holds something other than the piece the module meant
        // to take off: the state changed under it, so it looks again before it
        // moves anything.
        debug("AutoTotem: the chest slot shows %s, not %s; looking again",
              onScreen.name.c_str(), candidate.name.c_str());
        setStatus(m_statusState.empty() ? "working" : m_statusState, "looking at your inventory");
        reschedule();
        return;
    }

    logLine(ANDROID_LOG_WARN, "AutoTotem: taking the worn %s off (armor_items[%d])",
            candidate.name.empty() ? "piece" : candidate.name.c_str(), kChestSlot);
    if (!quickMove(m_controller, kArmorCollection, kChestSlot)) {
        m_stopped = true;
        setStatus("stopped", "the quick-move call failed");
        return;
    }

    m_issued.kind = IssuedMove::Kind::Unequip;
    m_issued.name = candidate.name;
    m_issued.stackIndex = kChestSlot;
    m_issued.before = before;
    ++m_moves;
    debug("AutoTotem: quick-moving the worn piece out of armor_items[%d]", kChestSlot);
    setStatus("working",
              candidate.name == kTotemName ? "taking the worn totem off" : "taking the chestplate off");
    reschedule();
}

// What the inventory holds, in one line. This is what a report about the module
// not working needs: it says whether the build lets the module read identifiers
// at all, and what the module sees in the slots.
void AutoTotemModule::logInventoryDigest(void* player) {
    const bedrocktools::huditems::ContainerSlots inventory =
        bedrocktools::huditems::playerInventory(player);
    if (!inventory) {
        m_namesUnreadable = true;
        setStatus("no inventory", "the player container is unreadable");
        logLine(ANDROID_LOG_WARN, "AutoTotem: the inventory container is unreadable");
        return;
    }

    int filled = 0;
    int named = 0;
    int totems = 0;
    std::string sample;
    for (std::size_t index = 0; index < inventory.count && index < kInventorySlots; ++index) {
        const ReadStack stack = readStack(player, static_cast<int>(index));
        if (!stack.filled) continue;
        ++filled;
        if (!stack.name.empty()) ++named;
        if (stack.name == kTotemName) ++totems;
        if (sample.size() < 200) {
            if (!sample.empty()) sample += ", ";
            sample += stack.name.empty() ? std::string("(no identifier)") : stack.name;
        }
    }

    if (named == 0 && filled > 0) m_namesUnreadable = true;
    logLine(ANDROID_LOG_WARN,
            "AutoTotem: inventory %zu slots, %d filled, %d with an identifier, %d totems [%s]",
            inventory.count, filled, named, totems, sample.c_str());
    if (m_namesUnreadable) {
        logLine(ANDROID_LOG_WARN,
                "AutoTotem: this build does not let the module read item identifiers; it cannot "
                "find the totems");
    }
}

void AutoTotemModule::endSession() {
    m_active = false;
    m_inventoryScreen = false;
    m_armorBound = false;
    m_stopped = false;
    m_namesUnreadable = false;
    m_digestLogged = false;
    m_namesNoticed = false;
    m_controller = nullptr;
    m_moves = 0;
    m_repeats = 0;
    m_failedKey.clear();
    m_snapshot = Snapshot{};
    m_issued = IssuedMove{};
    m_statusUntil = Clock::now() + std::chrono::milliseconds(kStatusHoldMs);
}

void AutoTotemModule::reschedule() {
    m_nextStepAt = Clock::now() + std::chrono::milliseconds(clampedDelayMs());
}

void AutoTotemModule::setStatus(const std::string& state, const std::string& action) {
    m_statusState = state;
    m_statusAction = action;
    // The line stays up after the screen closes, so the outcome can be read.
    m_statusUntil = Clock::now() + std::chrono::milliseconds(kStatusHoldMs);
    m_statusSubmitted = false;
}

// Two lines of text under the mod menu's overlay: the state of the module and
// the last thing it did or could not do. Just below AutoArmor's own two lines,
// so both can run at the same time without overwriting each other.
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
        command.w = -1.0f; // right-aligned at x
        command.h = 12.0f;
        command.color = color;
        command.size = 12.0f;
        command.text = text;
        commands[count++] = std::move(command);
    };

    add("AutoTotem: " + m_statusState, 0xFF66CCFFu, 36.0f);
    if (!m_statusAction.empty()) add(m_statusAction, 0xFFFFFFFFu, 51.0f);

    pl::modmenu::submitDrawCommands(moduleId, std::span<const pl::modmenu::DrawCommand>(commands.data(), count));
    m_statusSubmitted = true;
}
