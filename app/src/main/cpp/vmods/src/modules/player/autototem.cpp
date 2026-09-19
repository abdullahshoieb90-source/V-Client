#include "autototem.hpp"

#include "core/GameHooks.hpp"
#include "modules/hud/huditems.hpp"

#include <android/log.h>
#include <dlfcn.h>

#include <bedrocktools/events/EventBus.hpp>
#include <bedrocktools/memory/Signatures.hpp>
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
#include <vector>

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

using bedrocktools::autototem::kHotbarSlots;
using bedrocktools::autototem::kInventorySlots;

constexpr const char* kInventoryCollection = "inventory_items";
constexpr const char* kHotbarCollection = "hotbar_items";
constexpr const char* kArmorCollection = "armor_items";

// The collection names builds give the offhand slot of the inventory screen,
// tried in turn until one of them turns out to be it. A wall of names is not a
// guess: each one is only believed after the tap on it did what it was meant to
// do, and a slot that answers with something else stops the sequence.
struct OffhandLocation {
    const char* collection;
    int index;
};
constexpr OffhandLocation kOffhandLocations[] = {
    {"offhand_items", 0},
    {"offhand", 0},
    {"offhand_slot", 0},
    {"offhand_item", 0},
    // Builds that show the offhand as a fifth slot of the armor panel.
    {kArmorCollection, 4},
};

// The word the totem of undying's identifier carries. The game's raw name for
// the item is not spelled the same in every build - "totem", "totem_of_undying",
// a namespaced form - so the identifier is searched for the word instead of
// being compared whole: the same test the Totem Counter makes, so what the
// module moves and what the counter counts agree. No other item carries it.
constexpr std::string_view kTotemName = "totem";

bool isTotemName(std::string_view name) {
    return name.find(kTotemName) != std::string_view::npos;
}

// Time the screen is given to build itself before the first tap.
constexpr int kOpenSettleMs = 500;
// Time the module stays quiet after the player taps a slot.
constexpr int kTouchQuietMs = 1000;
// How often the same tap may do nothing before the sequence stops.
constexpr int kMaxRepeats = 3;
// How many taps one visit to the inventory screen may take. Moving a totem is
// one tap and one put-down and swapping a worn one is twice that, while a build
// whose put-down works differently costs one step per way tried on each
// candidate slot - so this allows a whole put-down sequence without risking a
// loop.
constexpr int kMaxTapsPerScreen = 96;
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

// --- The game's own slot handlers -------------------------------------------

// The screen's slot handlers, exactly as the game's own class declares them:
//
//     ui::ViewRequest ContainerScreenController::_onContainerSlotSelected(
//         std::string const& collectionName, int index);
//     ui::ViewRequest ContainerScreenController::_onContainerSlotPressed(
//         std::string const& collectionName, int index);
//
// A tap on a slot runs both: "selected" records which slot the screen is
// working with, "pressed" is the one that takes the slot's item up onto the
// screen's cursor or puts the cursor's item down. Calling only the first is
// what the first version of this module did, and it moves nothing.
//
// Only "selected" has a signature in the launcher's table (the launcher hooks
// it to see the player tap a slot). "pressed" is found from it: the two are
// declared back to back in the class, so they sit back to back in the vtable,
// and the entry right after the one holding the resolved address is it. The
// candidate is checked to be real code inside the game library before it is
// ever called.
//
// A run of this module showed what the two halves each do once the item is on
// the cursor: the select half is what puts an item down, and the press half
// takes one up. Calling the whole pair on the offhand slot therefore placed the
// totem and took it straight back off the slot, which on a device looks exactly
// like the module grabbing the totem and never wearing it. So the pick-up (an
// item on the cursor at the end of it) is made with the pair, and the put-down
// with the select half alone.
//
// The item can also be put down by the take/place handlers of the game's own
// class - the ones the vanilla slot tap drives:
//
//     int  ContainerScreenController::_handleTakePlace(collection, index, bool allItems);
//     void ContainerScreenController::_handlePlaceAll(collection, index);
//     void ContainerScreenController::_handlePlaceOne(collection, index);
//     void ContainerScreenController::_handleTakeHalf(collection, index);
//
// The first is the action behind the slot button of the vanilla UI, which is
// literally named for what it does on one slot:
//
//     "button.menu_select" -> "button.container_take_all_place_all"
//     "button.menu_secondary_select" -> "button.container_take_half_place_one"
//
// - take the slot's item when the screen's cursor is empty, put the cursor's
// item into the slot when it is not. It takes its own argument for which of the
// two halves of that button was pressed, so it must be called with it: called
// with a stale register the handler is told a button it did not expect, and
// nothing is put down. That is what an earlier version of this module did.
//
// None of the four has a signature in the launcher's table, so they are reached
// the way the press handler is: from the resolved tap notification, by walking
// its vtable, with the game's own class declarations giving the distances (see
// kPlaceOffsets below).
using SlotSelectedFn = std::uint32_t (*)(void*, const std::string&, int);
// The take/place handlers: the last argument is `allItems`, which the handlers
// that do not declare it simply ignore.
using SlotHandlerFn = std::uint32_t (*)(void*, const std::string&, int, bool);

// Set while this module is the one tapping: the launcher's hook publishes the
// same slot-selected event for a synthetic tap as for a real one, and the
// module's own taps must not be mistaken for the player's.
bool g_tappingSynthetic = false;

struct SyntheticTapScope {
    SyntheticTapScope() { g_tappingSynthetic = true; }
    ~SyntheticTapScope() { g_tappingSynthetic = false; }
};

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

// Where the game's slot press handler sits: the vtable entry right after the
// one holding the tap notification the launcher resolves. The two are declared
// back to back in the game's class, so they are back to back in its vtable.
std::uintptr_t slotPressedAddress(void* controller, std::uintptr_t selected) {
    if (!controller || !selected) return 0;
    auto** vtable = vtableOf(controller);
    if (!vtable) return 0;
    for (std::size_t index = 0; index < 256; ++index) {
        if (reinterpret_cast<std::uintptr_t>(vtable[index]) != selected) continue;
        const auto pressed = reinterpret_cast<std::uintptr_t>(vtable[index + 1]);
        if (!pressed || pressed == selected) return 0;
        if ((pressed & 0x3u) != 0) return 0; // not an aligned instruction address
        if (!insideGameLibrary(reinterpret_cast<const void*>(pressed))) return 0;
        return pressed;
    }
    return 0;
}

// Where a slot handler that the game's class declares `offset` entries away
// from the tap notification sits in the same vtable. `offset` is negative: the
// handlers used here are declared before it. Every candidate is checked to be
// real code inside the game library before it is ever called, so an entry this
// build leaves empty (a pure virtual) or holds something else entirely is never
// reached.
std::uintptr_t slotHandlerAddress(void* controller, std::uintptr_t selected, int offset) {
    if (!controller || !selected || offset >= 0) return 0;
    auto** vtable = vtableOf(controller);
    if (!vtable) return 0;
    const auto distance = static_cast<std::size_t>(-offset);
    for (std::size_t index = 0; index < 256; ++index) {
        if (reinterpret_cast<std::uintptr_t>(vtable[index]) != selected) continue;
        if (index < distance) return 0;
        const auto handler = reinterpret_cast<std::uintptr_t>(vtable[index - distance]);
        if (!handler || handler == selected) return 0;
        if ((handler & 0x3u) != 0) return 0; // not an aligned instruction address
        if (!insideGameLibrary(reinterpret_cast<const void*>(handler))) return 0;
        return handler;
    }
    return 0;
}

// The put-down handlers the module tries, likeliest first, as distances from
// the tap notification. The slot handler family is declared together in the
// game's class, and the two layouts that have been read off real clients put
// the handlers in the same window:
//
//   1.20.51 class layout                current class layout
//   -12 _isStillValid                   -12 _handleTakeHalf   <- half / one
//   -11 _handlePlaceAll   <- a stack    -11 _handlePlaceAll   <- a stack
//   -10 _handlePlaceOne   <- one item   -10 _handlePlaceOne   <- one item
//    -9 _handleSelectSlot                 -9 _handleTakePlace <- takes or places
//    -8 _getSelectedSlotInfo              -8 _handleSelectSlot
//    -7 _getItemStack                     -7 _getSelectedSlotInfo
//
// Every entry in that window is a slot handler of the same shape, so an entry
// that turns out to be a different one of them selects a slot or moves a single
// item, never something else - and with the totem on the cursor they either put
// it down or do nothing at all. Nothing below -9 is tried: two entries further
// down sit the item getters and the button descriptions, which would be called
// with the wrong arguments.
//
// The take/place handler comes first because it is the one the vanilla slot tap
// drives, and it is asked for the whole stack first: `allItems` is the button's
// own argument, and the whole-stack half of the button is what a tap does.
constexpr int kTakePlaceOffset = -9;
constexpr int kPlaceOffsets[] = {kTakePlaceOffset, -11, -10, -12};
constexpr std::size_t kPlaceOffsetCount = sizeof(kPlaceOffsets) / sizeof(kPlaceOffsets[0]);

// How many collection names the player's own taps may add to the ones the
// module already tries for the offhand slot.
constexpr std::size_t kMaxTappedCollections = 4;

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
// even when it is empty - which is exactly the state the offhand is in when
// there is a totem to put there.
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

// What the screen says about one slot, for the log: a build whose offhand slot
// is somewhere else entirely can be read off it.
std::string describeScreenSlot(void* controller, const std::string& collection, int index) {
    if (!controller || collection.empty() || index < 0) return "no slot";
    if (!screenSlotExists(controller, collection, index)) return "the screen does not bind it";
    const ScreenSlot onScreen = screenSlot(controller, collection, index);
    if (!onScreen) return "empty";
    return onScreen.name.empty() ? "an unnamed item" : onScreen.name;
}

// Does this screen bind the armor collection at all? Only the player's own
// inventory screen and the crafting table do; a storage screen does not, and it
// is also the screen where a totem must never be tapped.
bool armorCollectionBound(void* controller) {
    for (int slot = 0; slot < cheststealer::kArmorSlotCount; ++slot) {
        if (screenSlotExists(controller, kArmorCollection, slot)) return true;
    }
    return false;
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
    std::uint8_t count = 0;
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
    result.count = stack.count();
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
             "Keeps a totem of undying in your offhand while the inventory screen is open: it "
             "puts the freshest totem from your inventory there when the offhand is empty, and "
             "swaps a damaged one for a fresher one.") {}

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

    const bool tapAvailable = bedrocktools::memory::resolve(
        bedrocktools::memory::SignatureId::ContainerScreenControllerOnContainerSlotSelected) != 0;
    logLine(ANDROID_LOG_WARN, "AutoTotem: the game's slot handler is %s, the screen reads are %s",
            tapAvailable ? "available" : "missing",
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
    bool clearOffhand = m_clearOffhand;
    bool debugLog = m_debugLog;
    if (json.contains("delay")) delay = std::clamp(json["delay"].get<int>(), kMinDelayMs, kMaxDelayMs);
    if (json.contains("swapWornTotem")) swapWorn = json["swapWornTotem"].get<bool>();
    if (json.contains("clearOffhand")) clearOffhand = json["clearOffhand"].get<bool>();
    if (json.contains("debugLog")) debugLog = json["debugLog"].get<bool>();

    if (delay != m_delayMs || swapWorn != m_swapWornTotem || clearOffhand != m_clearOffhand) {
        // Start over with the new rules: nothing is in flight, so the next step
        // only looks at the game state.
        forgetMove();
        m_snapshot = Snapshot{};
    }
    m_delayMs = delay;
    m_swapWornTotem = swapWorn;
    m_clearOffhand = clearOffhand;
    m_debugLog = debugLog;
}

void AutoTotemModule::saveConfig(nlohmann::json& json) {
    Module::saveConfig(json);
    json["delay"] = clampedDelayMs();
    json["swapWornTotem"] = m_swapWornTotem;
    json["clearOffhand"] = m_clearOffhand;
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
        if (m_active && (event.controller == m_controller || !event.controller)) {
            if (m_move.kind != Move::Kind::None && m_move.pickedUp) {
                // The screen went away in the middle of a move: the item was on
                // the screen's cursor. The game puts a held item back when its
                // screen closes; say so, because the player can see it.
                logLine(ANDROID_LOG_WARN,
                        "AutoTotem: the screen closed while a %s was held; the game puts it back "
                        "in the inventory",
                        m_move.itemName.empty() ? "n item" : m_move.itemName.c_str());
            }
            endSession();
        }
        return;
    }

    // Another screen opening means the one this session belonged to is gone.
    if (m_active && event.controller != m_controller) endSession();
    if (!enabled || !event.controller) return;

    // The screen is looked at on the next step, not here.
    m_controller = event.controller;
    m_pressHandler = 0;
    m_active = event.controller != nullptr;
    m_stopped = false;
    m_inventoryScreen = false;
    m_armorBound = false;
    m_digestLogged = false;
    m_namesNoticed = false;
    m_snapshot = Snapshot{};
    forgetMove();
    m_taps = 0;
    m_settleWaits = 0;
    m_settleWarned = false;
    m_touchBlockedSince = TimePoint{};
    m_touchWarned = false;
    m_openSettleUntil = Clock::now() + std::chrono::milliseconds(kOpenSettleMs);
    reschedule();
}

// A tap inside a screen is the player moving something by hand. The module does
// not call into the game here either - it only notes the time and the slot, and
// stays quiet for a moment afterwards. The slot is looked at on the next step,
// never here.
// The collection a tap named is one the screen really binds, so it is worth
// trying as the offhand slot too - the names a build uses for that slot are the
// one thing about it the module cannot read anywhere. Only names it does not
// already know about are kept, an output slot is never a place to put an item
// down, and the list is short: the put-down on each of them is checked like
// every other one.
void AutoTotemModule::rememberTappedCollection(const std::string& collection) {
    if (collection.empty()) return;
    if (collection == kInventoryCollection || collection == kHotbarCollection ||
        collection == kArmorCollection) {
        return; // the module already knows what these are
    }
    if (collection.find("output") != std::string::npos) return;
    if (collection.find("cursor") != std::string::npos) return;
    if (m_tappedCollections.size() >= kMaxTappedCollections) return;
    for (const std::string& known : m_tappedCollections) {
        if (known == collection) return;
    }
    m_tappedCollections.push_back(collection);
    logLine(ANDROID_LOG_WARN,
            "AutoTotem: the screen answered a tap on %s - it is tried for the offhand too",
            collection.c_str());
}

void AutoTotemModule::onSlotSelected(const bedrocktools::events::ContainerSlotSelectedEvent& event) {
    // The module's own taps come back through the same hook: they are not the
    // player moving something.
    if (g_tappingSynthetic) return;
    if (!enabled || !event.controller || event.afterSelection) return;

    m_lastTouchAt = Clock::now();
    m_lastPlayerTapAt = m_lastTouchAt;
    m_lastPlayerTap.collection = event.collectionName;
    m_lastPlayerTap.index = event.index;

    // The tap names the collection the player touched, so a screen whose class
    // name and armor collection could not be read is still recognized when the
    // player taps their own inventory: the game itself is saying which
    // collection belongs to this screen.
    const bool ownCollection = event.collectionName == kInventoryCollection ||
                               event.collectionName == kHotbarCollection ||
                               event.collectionName == kArmorCollection;
    // A tap reports a collection the screen really binds. Remembering the name
    // is what lets the module try the offhand slot of a build that calls it
    // something else entirely: the name comes from the game itself, and every
    // put-down on it is checked before it is believed.
    rememberTappedCollection(event.collectionName);
    if (m_active && m_controller == event.controller) return;
    if (m_active) endSession();
    if (!ownCollection) return;

    m_controller = event.controller;
    m_active = true;
    m_inventoryScreen = true;
    m_armorBound = true;
    m_stopped = false;
    m_digestLogged = false;
    m_namesNoticed = false;
    m_snapshot = Snapshot{};
    forgetMove();
    m_taps = 0;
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
        // Which of the names builds give the offhand slot this screen answers to
        // at all. An empty slot may answer with nothing even when it is bound,
        // so this is a hint for the log, not a decision.
        std::string offhandNames;
        for (const OffhandLocation& candidate : kOffhandLocations) {
            if (!offhandNames.empty()) offhandNames += ", ";
            offhandNames += candidate.collection;
            offhandNames += '[';
            offhandNames += std::to_string(candidate.index);
            offhandNames += "]=";
            offhandNames +=
                screenSlotExists(m_controller, candidate.collection, candidate.index) ? "answers"
                                                                                      : "silent";
        }
        logLine(ANDROID_LOG_WARN, "AutoTotem: offhand slot candidates on this screen: %s",
                offhandNames.c_str());
        setStatus("working", "looking at your inventory");
        reschedule();
        return;
    }

    const Offhand offhand = readOffhand(player);
    const SlotPicture picture = takePicture(player);
    const Snapshot snapshot = takeSnapshot(player);

    // A move that is being carried out: judge the tap it is waiting on, and go
    // on from there. One tap per step.
    if (m_move.kind != Move::Kind::None) {
        m_snapshot = snapshot;
        continueMove(offhand, picture);
        return;
    }

    // What the player last tapped may be the offhand slot; the read that tells
    // is made here, outside the event.
    if (m_lastPlayerTap.valid() && now - m_lastPlayerTapAt < std::chrono::seconds(5)) {
        learnOffhandSlot(player);
    }

    // The game has to sit still for a whole step before anything is tapped: no
    // tap lands on top of another move, or on top of something the player just
    // did by hand.
    if (!snapshot.sameAs(m_snapshot)) {
        m_snapshot = snapshot;
        debug("AutoTotem: the inventory changed; waiting for it to settle");
        if (++m_settleWaits >= 8 && !m_settleWarned) {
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
    if (!touchQuietNow(now)) {
        reschedule();
        return;
    }

    NoMove reason = NoMove::Done;
    Move::Kind kind = Move::Kind::None;
    std::string itemName;
    Slot source;
    std::vector<Slot> destinations;
    if (!findCandidate(offhand, player, kind, itemName, source, destinations, reason)) {
        if (!m_digestLogged) {
            m_digestLogged = true;
            logInventoryDigest(player);
        }
        switch (reason) {
            case NoMove::NoNames:
                m_namesUnreadable = true;
                if (!m_namesNoticed) {
                    m_namesNoticed = true;
                    logLine(ANDROID_LOG_WARN,
                            "AutoTotem: this build does not let the module read item identifiers; "
                            "it cannot tell a totem from anything else and does nothing");
                }
                setStatus("identifiers unreadable", "the module cannot find the totems");
                break;
            case NoMove::Done:
                // Reachable only with a totem in the offhand: an empty offhand
                // with a totem carried is an equip, one holding another item is
                // OffhandOccupied.
                setStatus("working",
                          offhand.damage > 0 ? "damaged totem in your offhand: swapping is off"
                                             : "a fresh totem is in your offhand");
                break;
            case NoMove::NoFreeSlot:
                setStatus("waiting", "the offhand item needs a free inventory slot");
                break;
            case NoMove::NoBetter:
                setStatus("working", "the worn totem is already the freshest one");
                break;
            case NoMove::NoTotem:
                setStatus("no totem found", describeInventory(player));
                break;
            case NoMove::OffhandOccupied:
                setStatus("nothing to do", "your offhand holds " +
                                               (offhand.name.empty() ? std::string("something else")
                                                                     : offhand.name));
                break;
            case NoMove::SourceHidden:
                setStatus("waiting", "the screen does not show that totem");
                break;
            case NoMove::OffhandHidden:
                setStatus("waiting", "the screen does not show the offhand slot");
                break;
        }
        reschedule();
        return;
    }

    if (m_taps >= kMaxTapsPerScreen) {
        debug("AutoTotem: tap limit reached for this screen");
        m_stopped = true;
        setStatus("stopped", "too many taps for one screen");
        return;
    }

    startMove(kind, std::move(itemName), source, std::move(destinations), picture);
}

// --- Reading the game -------------------------------------------------------

AutoTotemModule::Offhand AutoTotemModule::readOffhand(void* player) const {
    Offhand offhand;

    const bedrocktools::huditems::EquipmentStacks equipment =
        bedrocktools::huditems::getEquipmentStacks(player);
    const ItemStack piece(equipment.offhand);
    if (piece.empty()) return offhand;

    offhand.occupied = true;
    offhand.name = cheststealer::unqualifiedItemName(piece.rawNameId());
    if (offhand.name.empty()) return offhand;

    if (isTotemName(offhand.name)) {
        offhand.totem = true;
        offhand.damage = piece.damage(); // 0 for a pristine totem
    }
    return offhand;
}

AutoTotemModule::SlotPicture AutoTotemModule::takePicture(void* player) const {
    SlotPicture picture;
    if (!player) return picture;
    const bedrocktools::huditems::ContainerSlots inventory =
        bedrocktools::huditems::playerInventory(player);
    if (!inventory) return picture;

    picture.valid = true;
    for (std::size_t index = 0; index < kInventorySlots; ++index) {
        const ReadStack stack = readStack(player, static_cast<int>(index));
        if (!stack.filled) continue;
        picture.names[index] = stack.name;
        picture.counts[index] = stack.count;
    }
    const bedrocktools::huditems::EquipmentStacks equipment =
        bedrocktools::huditems::getEquipmentStacks(player);
    const ReadStack offhand = [&] {
        ReadStack result;
        const ItemStack stack(equipment.offhand);
        if (stack.empty()) return result;
        result.filled = true;
        result.name = cheststealer::unqualifiedItemName(stack.rawNameId());
        result.count = stack.count();
        return result;
    }();
    if (offhand.filled) {
        picture.names[SlotPicture::kOffhand] = offhand.name;
        picture.counts[SlotPicture::kOffhand] = offhand.count;
    }
    return picture;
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

    // The armor slots take part so a move by AutoArmor or by the player among
    // the armor makes this module wait for the game to settle too.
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

// --- Deciding ---------------------------------------------------------------

bool AutoTotemModule::findCandidate(const Offhand& offhand, void* player, Move::Kind& kind,
                                    std::string& itemName, Slot& source,
                                    std::vector<Slot>& destinations, NoMove& reason) const {
    // One pass over the player's inventory: the freshest totem it carries (the
    // one with the least damage; of two equally fresh ones the earlier one in
    // the inventory, which keeps the choice stable), whether any stack is
    // filled at all, and whether any of them can be named.
    int bestIndex = -1;
    int bestDamage = 0;
    std::string bestName;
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
            if (!isTotemName(stack.name)) continue;
            if (bestIndex < 0 || stack.damage < bestDamage) {
                bestIndex = static_cast<int>(index);
                bestDamage = stack.damage;
                bestName = stack.name;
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

    if (offhand.totem) {
        if (offhand.damage == 0) {
            // A pristine totem is already there: nothing fresher can be put in.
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
        if (bestDamage >= offhand.damage) {
            reason = NoMove::NoBetter;
            return false;
        }
        // The worn totem comes out first - the same two moves AutoArmor makes
        // for a worn armor piece: the slot has to be empty before a totem can
        // go in.
        Slot worn;
        if (!locateOffhandInScreen(offhand, worn)) {
            reason = NoMove::OffhandHidden;
            return false;
        }
        Slot free;
        if (!freeInventorySlot(player, free)) {
            reason = NoMove::NoFreeSlot;
            return false;
        }
        kind = Move::Kind::ClearOffhand;
        itemName = offhand.name;
        source = worn;
        collectFreeDestinations(free, destinations);
        return true;
    }

    if (!hasTotem) {
        reason = NoMove::NoTotem;
        return false;
    }

    if (offhand.occupied) {
        // An item the module cannot name is an item it cannot check anything
        // about afterwards, so it is left alone - the same rule AutoArmor keeps
        // for a worn piece it cannot measure.
        if (offhand.name.empty()) {
            reason = NoMove::NoNames;
            return false;
        }
        // Something else is in the offhand - a shield, arrows, a map. It is the
        // player's, so it stays unless the module is told to make room.
        if (!m_clearOffhand) {
            reason = NoMove::OffhandOccupied;
            return false;
        }
        Slot worn;
        if (!locateOffhandInScreen(offhand, worn)) {
            reason = NoMove::OffhandHidden;
            return false;
        }
        Slot free;
        if (!freeInventorySlot(player, free)) {
            reason = NoMove::NoFreeSlot;
            return false;
        }
        kind = Move::Kind::ClearOffhand;
        itemName = offhand.name;
        source = worn;
        collectFreeDestinations(free, destinations);
        return true;
    }

    bool hotbar = false;
    if (!locateInScreen(bestIndex, bestName, source, hotbar)) {
        reason = NoMove::SourceHidden;
        return false;
    }
    if (hotbar) {
        debug("AutoTotem: the totem is in the hotbar's own collection (hotbar_items[%d])",
              source.index);
    }
    kind = Move::Kind::EquipTotem;
    itemName = bestName;
    collectOffhandDestinations(destinations);
    return true;
}

bool AutoTotemModule::freeInventorySlot(void* player, Slot& slot) const {
    const bedrocktools::huditems::ContainerSlots inventory =
        bedrocktools::huditems::playerInventory(player);
    if (!inventory) return false;
    for (std::size_t index = 0; index < inventory.count && index < kInventorySlots; ++index) {
        if (!ItemStack(inventory.stack(index)).empty()) continue;
        slot.collection = kInventoryCollection;
        slot.index = static_cast<int>(index);
        slot.stackIndex = static_cast<int>(index);
        return true;
    }
    return false;
}

bool AutoTotemModule::locateInScreen(int stackIndex, const std::string& name, Slot& slot,
                                     bool& hotbar) const {
    hotbar = false;
    if (stackIndex < 0) return false;

    struct Location {
        const char* collection;
        int index;
        bool ownCollection;
    };
    Location candidates[2];
    int candidateCount = 0;

    if (stackIndex < static_cast<int>(kHotbarSlots)) {
        // A hotbar item: the screen's own inventory collection may list the
        // hotbar first (the item is at the hotbar's own index there), and
        // otherwise it is in the hotbar's own collection.
        candidates[candidateCount++] = {kInventoryCollection, stackIndex, true};
        candidates[candidateCount++] = {kHotbarCollection, stackIndex, false};
    } else {
        // An item in the grid: the inventory collection, numbered from the
        // first grid slot or from the hotbar, whichever the screen answers
        // with.
        candidates[candidateCount++] = {kInventoryCollection, stackIndex - static_cast<int>(kHotbarSlots), true};
        candidates[candidateCount++] = {kInventoryCollection, stackIndex, true};
    }

    for (int choice = 0; choice < candidateCount; ++choice) {
        const Location& candidate = candidates[choice];
        if (candidate.index < 0) continue;
        const ScreenSlot onScreen = screenSlot(m_controller, candidate.collection, candidate.index);
        if (!onScreen) continue;
        // The screen's answer is compared with the player's own view of the
        // slot, so a build whose collections are laid out differently is caught
        // here - before any tap is made.
        if (!name.empty() && !onScreen.name.empty() && onScreen.name != name) continue;
        slot.collection = candidate.collection;
        slot.index = candidate.index;
        slot.stackIndex = stackIndex;
        hotbar = !candidate.ownCollection;
        return true;
    }
    return false;
}

bool AutoTotemModule::locateOffhandInScreen(const Offhand& offhand, Slot& slot) const {
    if (!offhand.occupied) return false;

    // The slot the module already learned, first.
    if (m_offhandSlot.valid()) {
        const ScreenSlot learned = screenSlot(m_controller, m_offhandSlot.collection, m_offhandSlot.index);
        if (learned && (offhand.name.empty() || learned.name.empty() || learned.name == offhand.name)) {
            slot = m_offhandSlot;
            return true;
        }
    }

    for (const OffhandLocation& candidate : kOffhandLocations) {
        const ScreenSlot onScreen = screenSlot(m_controller, candidate.collection, candidate.index);
        if (!onScreen) continue;
        // Only a slot that reports the item the player actually holds in the
        // offhand is taken for the offhand slot: a name out of a table is never
        // trusted on its own.
        if (!offhand.name.empty() && !onScreen.name.empty() && onScreen.name != offhand.name) continue;
        slot.collection = candidate.collection;
        slot.index = candidate.index;
        slot.stackIndex = -1; // not one of the player's inventory stacks
        return true;
    }
    return false;
}

void AutoTotemModule::collectOffhandDestinations(std::vector<Slot>& destinations) const {
    destinations.clear();

    // What the module has learned is what a build says its offhand slot is: it
    // was read back from the screen when it was learned, so it is used as it is.
    if (m_offhandSlot.valid()) destinations.push_back(m_offhandSlot);

    const auto known = [&destinations](const std::string& collection, int index) {
        return std::any_of(destinations.begin(), destinations.end(), [&](const Slot& slot) {
            return slot.collection == collection && slot.index == index;
        });
    };
    const auto add = [&](const std::string& collection, int index) {
        if (collection.empty() || index < 0 || known(collection, index)) return;
        // The slot has to be one the screen just reported: a slot handler is
        // never called with a collection name this screen does not bind, so a
        // name out of the table that this build does not use is skipped instead
        // of being called with.
        if (!screenSlotExists(m_controller, collection, index)) return;
        Slot slot;
        slot.collection = collection;
        slot.index = index;
        slot.stackIndex = -1;
        destinations.push_back(std::move(slot));
    };

    // The names builds give the offhand slot of the player's own inventory
    // screen, and - first of all - the names the player's own taps have named on
    // this screen: a tap reports a collection the screen really binds, so one
    // tap on the offhand slot teaches the module a build's own name for it.
    for (const std::string& collection : m_tappedCollections) add(collection, 0);
    for (const OffhandLocation& candidate : kOffhandLocations) {
        add(candidate.collection, candidate.index);
    }
}

void AutoTotemModule::collectFreeDestinations(const Slot& freeSlot, std::vector<Slot>& destinations) const {
    destinations.clear();
    if (freeSlot.index < 0) return;

    // An empty slot reads the same wherever it is in the collection, so the two
    // ways builds number that collection are both offered; the check after the
    // tap is what decides whether the item ended up in the inventory at all.
    const int playerIndex = freeSlot.stackIndex >= 0 ? freeSlot.stackIndex : freeSlot.index;
    if (playerIndex < static_cast<int>(kHotbarSlots)) {
        Slot first;
        first.collection = kInventoryCollection;
        first.index = playerIndex;
        first.stackIndex = playerIndex;
        destinations.push_back(std::move(first));
        Slot second;
        second.collection = kHotbarCollection;
        second.index = playerIndex;
        second.stackIndex = playerIndex;
        destinations.push_back(std::move(second));
    } else {
        Slot first;
        first.collection = kInventoryCollection;
        first.index = playerIndex - static_cast<int>(kHotbarSlots);
        first.stackIndex = playerIndex;
        destinations.push_back(std::move(first));
        Slot second;
        second.collection = kInventoryCollection;
        second.index = playerIndex;
        second.stackIndex = playerIndex;
        destinations.push_back(std::move(second));
    }
}

// --- Carrying a move out ----------------------------------------------------

void AutoTotemModule::startMove(Move::Kind kind, std::string itemName, const Slot& source,
                                std::vector<Slot> destinations, const SlotPicture& picture) {
    if (!source.valid() || destinations.empty()) {
        m_stopped = true;
        setStatus("stopped", destinations.empty() ? "this screen does not show the offhand slot"
                                                  : "the screen does not show that slot");
        return;
    }
    if (!bedrocktools::memory::resolve(
            bedrocktools::memory::SignatureId::ContainerScreenControllerOnContainerSlotSelected)) {
        m_stopped = true;
        setStatus("stopped", "this build has no slot handler to use");
        return;
    }

    m_move = Move{};
    m_move.kind = kind;
    m_move.itemName = std::move(itemName);
    m_move.source = source;
    m_move.destinations = std::move(destinations);
    m_move.before = picture;
    m_move.expect = picture;
    m_move.judging = Move::Judging::Pickup;

    tapScreen(m_move.source, "pick-up");
    setStatus("working", kind == Move::Kind::EquipTotem ? "putting a totem in your offhand"
                                                        : "clearing your offhand");
    reschedule();
}

void AutoTotemModule::continueMove(const Offhand& offhand, const SlotPicture& picture) {
    if (!picture.valid) {
        // The player container could not be read this step; wait for another.
        reschedule();
        return;
    }

    const TimePoint now = Clock::now();
    const Move::Judging judging = m_move.judging;
    m_move.judging = Move::Judging::Nothing;

    if (judging == Move::Judging::Pickup) {
        if (picture.sameAs(m_move.expect)) {
            // The tap did nothing. Try again a couple of times, then stop.
            if (++m_move.repeats >= kMaxRepeats) {
                debug("AutoTotem: the tap on %s[%d] does nothing", m_move.source.collection.c_str(),
                      m_move.source.index);
                stopMove("the screen does not answer the tap on that slot", false);
                return;
            }
            debug("AutoTotem: the pick-up tap did nothing; trying again");
            tapScreen(m_move.source, "pick-up");
            // The retry is judged the same way the first tap was.
            m_move.judging = Move::Judging::Pickup;
            reschedule();
            return;
        }
        // The only thing a pick-up may change is its own slot being emptied.
        if (!sourceBecameEmpty(m_move.expect, picture, m_move.source)) {
            const std::string changes = describeChanges(m_move.expect, picture);
            logLine(ANDROID_LOG_WARN, "AutoTotem: the pick-up tap changed the wrong thing: %s",
                    changes.c_str());
            stopMove("the screen did something unexpected", false);
            return;
        }

        m_move.repeats = 0;
        m_move.pickedUp = true;
        m_move.afterPickup = picture;
        debug("AutoTotem: %s is on the cursor", m_move.itemName.empty() ? "the item"
                                                                       : m_move.itemName.c_str());

        // The offhand may already hold it (a build that takes it straight).
        if (offhand.totem && m_move.kind == Move::Kind::EquipTotem) {
            finishMove("the totem went into your offhand");
            return;
        }
    } else if (judging == Move::Judging::Place) {
        if (placedCorrectly(offhand, picture)) {
            if (m_move.kind == Move::Kind::EquipTotem) {
                m_offhandSlot = m_move.tapped; // learned: this is where the offhand is
                if (m_move.handlerOffset != 0 &&
                    (m_move.handlerOffset != m_placeOffset || m_move.handlerAll != m_placeAll)) {
                    m_placeOffset = m_move.handlerOffset;
                    m_placeAll = m_move.handlerAll;
                    logLine(ANDROID_LOG_WARN,
                            "AutoTotem: the put-down handler is the vtable entry %+d from the tap "
                            "notification",
                            m_placeOffset);
                } else {
                    debug("AutoTotem: the offhand slot is %s[%d] (put down by %s)",
                          m_move.tapped.collection.c_str(), m_move.tapped.index,
                          m_move.handlerOffset != 0 ? "a place handler" : "the select half of a tap");
                }
                finishMove("a totem is in your offhand");
            } else {
                finishMove("the offhand is clear");
            }
            return;
        }
        if (picture.sameAs(m_move.afterPickup)) {
            // That attempt did nothing; the next one is made on the same slot.
            // The item is still on the cursor, so nothing is lost.
            debug("AutoTotem: %s[%d] did not take the item (screen says: %s; the offhand read "
                  "says: %s)",
                  m_move.tapped.collection.c_str(), m_move.tapped.index,
                  describeScreenSlot(m_controller, m_move.tapped.collection, m_move.tapped.index)
                      .c_str(),
                  offhand.occupied ? offhand.name.c_str() : "empty");
        } else {
            const std::string changes = describeChanges(m_move.afterPickup, picture);
            logLine(ANDROID_LOG_WARN, "AutoTotem: the put-down tap went its own way: %s",
                    changes.c_str());
            stopMove(m_move.itemName.empty() ? "the item went somewhere unexpected"
                                             : (m_move.itemName + " went somewhere unexpected"),
                     false);
            return;
        }
    } else if (judging == Move::Judging::Rollback) {
        // The put-back is judged by the picture being what it was before the
        // sequence started.
        if (picture.sameAs(m_move.before)) {
            // The put-back landed. When one of the game's own place handlers did
            // it, that is the entry that puts items down on this build, and it is
            // remembered for the rest of the session.
            if (m_move.handlerOffset != 0 &&
                (m_placeOffset == 0 || m_placeOffset != m_move.handlerOffset)) {
                m_placeOffset = m_move.handlerOffset;
                m_placeAll = m_move.handlerAll;
                logLine(ANDROID_LOG_WARN,
                        "AutoTotem: the put-down handler is the vtable entry %+d from the tap "
                        "notification",
                        m_placeOffset);
            }
            m_stopped = true;
            setStatus("stopped", m_move.itemName.empty() ? "the item is back where it was"
                                                         : (m_move.itemName + " is back where it was"));
            forgetMove();
            return;
        }
        if (picture.sameAs(m_move.expect)) {
            // The last put-back attempt did nothing and nothing else changed:
            // the item is still on the cursor, so the next attempt is made.
            debug("AutoTotem: the put-back did nothing; trying the next way to put it back");
            m_move.expect = picture;
            if (placeAttempt(m_move.source, m_move.rollbackAttempt, Move::Judging::Rollback,
                             "put-back")) {
                ++m_move.rollbackAttempt;
                return;
            }
        }
        // Somewhere other than the slot it came from: if the item is in the
        // player's inventory at all, nothing is in the air and this is only a
        // move the module did not make itself.
        if (itemInInventory(picture, m_move.itemName)) {
            logLine(ANDROID_LOG_WARN,
                    "AutoTotem: the put-back left %s in the inventory rather than in %s[%d]",
                    m_move.itemName.empty() ? "the item" : m_move.itemName.c_str(),
                    m_move.source.collection.c_str(), m_move.source.index);
            forgetMove();
            m_stopped = true;
            setStatus("stopped", m_move.itemName.empty() ? "the item is back in your inventory"
                                                         : (m_move.itemName + " is in your inventory"));
            return;
        }
        logLine(ANDROID_LOG_WARN,
                "AutoTotem: %s is still on the screen's cursor (the screen says %s[%d] is: %s)",
                m_move.itemName.empty() ? "an item" : m_move.itemName.c_str(),
                m_move.source.collection.c_str(), m_move.source.index,
                describeScreenSlot(m_controller, m_move.source.collection, m_move.source.index)
                    .c_str());
        forgetMove();
        m_stopped = true;
        setStatus("stopped", "an item is on your cursor: tap your inventory");
        return;
    }

    // Nothing may be put down before the item has actually been picked up: with
    // an empty cursor a tap on a slot *takes* what is in it, which would grab
    // the player's item instead of placing one.
    if (!m_move.pickedUp) {
        reschedule();
        return;
    }

    if (now - m_lastTouchAt < std::chrono::milliseconds(kTouchQuietMs)) {
        // The player is moving something by hand; wait rather than fight them.
        reschedule();
        return;
    }

    // The item is on the cursor: put it down. One destination is given every
    // attempt the module knows of - the tap's select half first, the game's own
    // put-down handlers after it, the whole tap last - and only then is the next
    // destination tried.
    for (;;) {
        if (m_move.nextDestination >= m_move.destinations.size()) {
            if (!m_move.destinations.empty()) {
                logLine(ANDROID_LOG_WARN,
                        "AutoTotem: none of the offhand slots the module knows took the item "
                        "(tried %zu); putting it back",
                        m_move.destinations.size());
                // What the screen says about each of them, so a build that keeps
                // the offhand slot somewhere else can be read off the log.
                for (const Slot& tried : m_move.destinations) {
                    logLine(ANDROID_LOG_WARN, "AutoTotem: put-down was tried on %s[%d] - the screen "
                                              "says: %s",
                            tried.collection.c_str(), tried.index,
                            describeScreenSlot(m_controller, tried.collection, tried.index).c_str());
                }
            } else {
                logLine(ANDROID_LOG_WARN,
                        "AutoTotem: this screen does not show an offhand slot the module knows "
                        "(a slot the screen has to bind before it is used)");
            }
            stopMove(m_move.kind == Move::Kind::EquipTotem
                         ? "this build does not take a totem into the offhand"
                         : "the offhand item could not be put in the inventory",
                     true);
            return;
        }

        const Slot destination = m_move.destinations[m_move.nextDestination];
        // A slot the screen says already holds something else is never offered
        // the item: nothing of the player's is ever swapped out by accident. An
        // empty slot, or one holding the same item, is fine, and so is a slot
        // the screen says nothing about - a build whose offhand slot does not
        // answer for an empty slot still takes the item, and the check after
        // the put-down is what decides whether it landed.
        const ScreenSlot existing =
            screenSlot(m_controller, destination.collection, destination.index);
        if (existing && !existing.name.empty() && !m_move.itemName.empty() &&
            existing.name != m_move.itemName) {
            debug("AutoTotem: %s[%d] holds %s; not putting anything there",
                  destination.collection.c_str(), destination.index, existing.name.c_str());
            ++m_move.nextDestination;
            m_move.nextAttempt = 0;
            continue;
        }

        if (placeAttempt(destination, m_move.nextAttempt, Move::Judging::Place, "put-down")) {
            ++m_move.nextAttempt;
            return;
        }

        // Every attempt on that slot was made and none of them put the item
        // down: on to the next destination.
        ++m_move.nextDestination;
        m_move.nextAttempt = 0;
    }
}

// Which attempt of the put-down ladder attempt number `attempt` is, on one slot.
// Returns false once the slot has had every attempt there is. The order is the
// order of what the game itself does, and of what is left to try when it does
// not:
//
//   1. the take/place handler of the vanilla slot tap, asked for the whole stack
//      - the action behind "button.container_take_all_place_all"
//   2. the game's own place handlers, whole stack first, then one item
//   3. the same take/place handler asked for one item instead
//   4. the select half of a tap on its own
//   5. the whole tap (the select half and the press half)
//
// The entry that put an item down on this build before is tried first, with the
// argument it worked with; everything else follows in that order.
bool AutoTotemModule::placeStep(std::size_t attempt, PlaceCall& call) const {
    call = PlaceCall{};
    const bool remembered = m_placeOffset != 0;
    if (remembered) {
        if (attempt == 0) {
            call.method = PlaceMethod::Handler;
            call.offset = m_placeOffset;
            call.allItems = m_placeAll;
            return true;
        }
        --attempt;
    }

    for (std::size_t index = 0; index < kPlaceOffsetCount; ++index) {
        const int offset = kPlaceOffsets[index];
        if (remembered && offset == m_placeOffset && m_placeAll) continue; // already tried
        if (attempt == 0) {
            call.method = PlaceMethod::Handler;
            call.offset = offset;
            call.allItems = true;
            return true;
        }
        --attempt;
    }

    // The same take/place handler, asked for one item instead of the whole
    // stack: the other half of the vanilla slot button.
    if (!(remembered && m_placeOffset == kTakePlaceOffset && !m_placeAll)) {
        if (attempt == 0) {
            call.method = PlaceMethod::Handler;
            call.offset = kTakePlaceOffset;
            call.allItems = false;
            return true;
        }
        --attempt;
    }

    if (attempt == 0) {
        call.method = PlaceMethod::Select;
        return true;
    }
    if (attempt == 1) {
        call.method = PlaceMethod::Tap;
        return true;
    }
    return false;
}

// Makes one put-down attempt on a slot and arms the check that judges it.
// Returns false when there is no attempt left for that slot.
bool AutoTotemModule::placeAttempt(const Slot& slot, std::size_t attempt, Move::Judging judging,
                                   const char* what) {
    PlaceCall call;
    if (!placeStep(attempt, call)) return false;

    m_move.tapped = slot;
    m_move.handlerOffset = call.method == PlaceMethod::Handler ? call.offset : 0;
    m_move.handlerAll = call.allItems;
    switch (call.method) {
        case PlaceMethod::Select:
            selectSlot(slot, what);
            break;
        case PlaceMethod::Handler:
            callSlotHandler(slot, call, what);
            break;
        case PlaceMethod::Tap:
            tapScreen(slot, what);
            break;
    }
    m_move.judging = judging;
    reschedule();
    return true;
}

// Runs the tap's select half alone on a slot - the call the launcher resolves by
// signature. With an item on the cursor it is what puts the item down; the press
// half beside it is what takes an item up, so it is left out here (see the
// comment above SlotSelectedFn).
void AutoTotemModule::selectSlot(const Slot& slot, const char* what) {
    ++m_taps;
    const auto selected = bedrocktools::memory::resolve(
        bedrocktools::memory::SignatureId::ContainerScreenControllerOnContainerSlotSelected);
    if (!selected || !m_controller || !slot.valid()) {
        m_stopped = true;
        setStatus("stopped", "this build has no slot handler to use");
        return;
    }

    debug("AutoTotem: %s by the select half of a tap on %s[%d] (screen says: %s)", what,
          slot.collection.c_str(), slot.index,
          describeScreenSlot(m_controller, slot.collection, slot.index).c_str());
    try {
        const SyntheticTapScope scope;
        reinterpret_cast<SlotSelectedFn>(selected)(m_controller, slot.collection, slot.index);
    } catch (...) {
        m_stopped = true;
        setStatus("stopped", "the tap call failed");
    }
}

// Runs one attempt through a slot handler of the game's own and logs it. The
// handler is picked out of the controller's vtable every time - it is the same
// address on every screen - and a build that does not have a usable entry there
// simply moves nothing: the caller's check sees that and the next attempt is
// made.
void AutoTotemModule::callSlotHandler(const Slot& slot, const PlaceCall& call, const char* what) {
    ++m_taps;
    const auto selected = bedrocktools::memory::resolve(
        bedrocktools::memory::SignatureId::ContainerScreenControllerOnContainerSlotSelected);
    if (!selected || !m_controller || !slot.valid()) {
        m_stopped = true;
        setStatus("stopped", "this build has no slot handler to use");
        return;
    }

    const std::uintptr_t handler = slotHandlerAddress(m_controller, selected, call.offset);
    if (!handler) {
        debug("AutoTotem: this build has no slot handler %+d from the tap notification", call.offset);
        return;
    }

    debug("AutoTotem: %s through the slot handler %+d (%s) on %s[%d]", what, call.offset,
          call.allItems ? "whole stack" : "one item", slot.collection.c_str(), slot.index);
    try {
        // The module's own calls come back through the launcher's hook the same
        // way a tap does, and must not look like the player's.
        const SyntheticTapScope scope;
        // The screen is told which slot it is working with first, the way a tap
        // tells it, so the handler acts on the slot this call names whether it
        // takes it from the argument or from the screen's own selected slot.
        reinterpret_cast<SlotSelectedFn>(selected)(m_controller, slot.collection, slot.index);
        // The last argument is the button's own: the handler the slot tap drives
        // takes it, the others do not declare it and ignore it.
        reinterpret_cast<SlotHandlerFn>(handler)(m_controller, slot.collection, slot.index,
                                                 call.allItems);
    } catch (...) {
        m_stopped = true;
        setStatus("stopped", "the slot handler call failed");
    }
}

void AutoTotemModule::tapScreen(const Slot& slot, const char* what) {
    ++m_taps;
    const auto selected = bedrocktools::memory::resolve(
        bedrocktools::memory::SignatureId::ContainerScreenControllerOnContainerSlotSelected);
    if (!selected || !m_controller || !slot.valid()) {
        m_stopped = true;
        setStatus("stopped", "this build has no slot handler to use");
        return;
    }

    // The press handler is looked up once per screen and remembered.
    if (!m_pressHandler) {
        m_pressHandler = slotPressedAddress(m_controller, selected);
        logLine(ANDROID_LOG_WARN, "AutoTotem: slot handlers - tap notification found, press %s",
                m_pressHandler ? "found" : "not found");
    }

    debug("AutoTotem: %s tap on %s[%d]", what, slot.collection.c_str(), slot.index);
    try {
        // The module's own taps come back through the launcher's hook; the flag
        // keeps them from looking like the player's.
        const SyntheticTapScope scope;
        // A tap is both calls, on the same slot, in the order a real tap makes
        // them: the screen notes the slot, then the press takes the item up or
        // puts it down. Only the second one moves anything.
        reinterpret_cast<SlotSelectedFn>(selected)(m_controller, slot.collection, slot.index);
        if (m_pressHandler) {
            reinterpret_cast<SlotSelectedFn>(m_pressHandler)(m_controller, slot.collection, slot.index);
        } else {
            m_stopped = true;
            setStatus("stopped", "this build does not show how a slot is tapped");
            logLine(ANDROID_LOG_WARN,
                    "AutoTotem: the press handler next to the tap notification is not usable in "
                    "this build; nothing is moved");
        }
    } catch (...) {
        m_stopped = true;
        setStatus("stopped", "the tap call failed");
    }
}

void AutoTotemModule::finishMove(const char* message) {
    const std::string item = m_move.itemName;
    debug("AutoTotem: done (%s)", message);
    forgetMove();
    // The state changed, so the next step waits for the game to settle again
    // before a new move is started.
    m_snapshot = Snapshot{};
    setStatus("working", message);
    reschedule();
}

void AutoTotemModule::stopMove(const std::string& message, bool rollback) {
    if (!rollback && m_move.pickedUp) {
        // The item was picked up and something the module did not expect
        // happened: tapping again could make it worse, so it stops and says
        // where to look instead.
        logLine(ANDROID_LOG_WARN,
                "AutoTotem: stopping on this screen - %s (%s may be on the screen's cursor)",
                message.c_str(), m_move.itemName.empty() ? "an item" : m_move.itemName.c_str());
        forgetMove();
        m_stopped = true;
        setStatus("stopped", message + ": check your cursor");
        return;
    }
    if (rollback && m_move.pickedUp && m_move.source.valid()) {
        // The item is on the cursor: put it back where it came from, so nothing
        // is left in the air. The same ladder the module puts items down with is
        // used on the source slot - the way that has just been seen to work
        // comes first - and continueMove walks it to the end.
        m_move.expect = m_move.afterPickup;
        m_move.rollbackAttempt = 0;
        if (!placeAttempt(m_move.source, m_move.rollbackAttempt, Move::Judging::Rollback,
                          "put-back")) {
            forgetMove();
            m_stopped = true;
            setStatus("stopped", "an item is on your cursor: tap your inventory");
            return;
        }
        ++m_move.rollbackAttempt;
        setStatus("working", "putting the item back");
        reschedule();
        return;
    }
    logLine(ANDROID_LOG_WARN, "AutoTotem: stopping on this screen - %s", message.c_str());
    forgetMove();
    m_stopped = true;
    setStatus("stopped", message);
}

void AutoTotemModule::forgetMove() {
    m_move = Move{};
}

// The item has to be exactly where it was meant to go, and nothing else may
// have changed.
//
// A totem counts as worn when either read says so: what the player's offhand
// holds, or what the *screen* shows in the slot the module just put it into. The
// screen is the same source the module decides from and the one a placement
// shows up in first, so a build whose offhand stack read lags a step behind -
// or reads the hands container in a different order - does not turn a totem that
// went into the offhand into one that "did not move".
bool AutoTotemModule::placedCorrectly(const Offhand& offhand, const SlotPicture& picture) const {
    if (m_move.kind == Move::Kind::EquipTotem) {
        if (offhand.totem && (m_move.itemName.empty() || offhand.name == m_move.itemName)) {
            return true;
        }
        return screenHolds(m_move.tapped, m_move.itemName);
    }
    // Clearing the offhand: the item left the offhand's slot and is now in the
    // inventory, which is all the move was for.
    if (picture.names[SlotPicture::kOffhand] == m_move.itemName) return false;
    if (offhand.occupied && offhand.name == m_move.itemName) return false;
    return !m_move.itemName.empty() && itemInInventory(picture, m_move.itemName);
}

// Does the screen now show the item in that slot? Read straight after a
// put-down, this says whether the item left the cursor and landed where it was
// meant to.
bool AutoTotemModule::screenHolds(const Slot& slot, const std::string& name) const {
    if (!m_controller || !slot.valid() || name.empty()) return false;
    const ScreenSlot onScreen = screenSlot(m_controller, slot.collection, slot.index);
    return onScreen && onScreen.name == name;
}

bool AutoTotemModule::itemInInventory(const SlotPicture& picture, const std::string& name) const {
    for (std::size_t index = 0; index < kInventorySlots; ++index) {
        if (picture.names[index] == name) return true;
    }
    return false;
}

// The only change between the two pictures has to be the source slot becoming
// empty - anything else means the tap did something the module did not intend.
bool AutoTotemModule::sourceBecameEmpty(const SlotPicture& before, const SlotPicture& after,
                                        const Slot& source) const {
    // The picture is numbered the way the player's own inventory is, so the
    // slot's own stack index is what is compared - not the index it has in the
    // screen's collection, which a build may number differently.
    const std::size_t sourceIndex = source.stackIndex >= 0
                                        ? static_cast<std::size_t>(source.stackIndex)
                                        : SlotPicture::kOffhand;
    if (sourceIndex > SlotPicture::kOffhand) return false;
    if (before.names[sourceIndex].empty() || !after.names[sourceIndex].empty()) return false;

    for (std::size_t index = 0; index <= SlotPicture::kOffhand; ++index) {
        if (index == sourceIndex) continue;
        if (before.names[index] != after.names[index]) return false;
        if (before.counts[index] != after.counts[index]) return false;
    }
    return true;
}

std::string AutoTotemModule::slotLabel(std::size_t index) const {
    if (index == SlotPicture::kOffhand) return "your offhand";
    if (index < kHotbarSlots) return "hotbar[" + std::to_string(index) + "]";
    return "inventory[" + std::to_string(index) + "]";
}

std::string AutoTotemModule::describeChanges(const SlotPicture& before, const SlotPicture& after) const {
    std::string text;
    for (std::size_t index = 0; index <= SlotPicture::kOffhand; ++index) {
        if (before.names[index] == after.names[index] && before.counts[index] == after.counts[index]) {
            continue;
        }
        if (!text.empty()) text += "; ";
        const std::string beforeText =
            before.names[index].empty()
                ? std::string("(empty)")
                : before.names[index] + " x" + std::to_string(before.counts[index]);
        const std::string afterText =
            after.names[index].empty()
                ? std::string("(empty)")
                : after.names[index] + " x" + std::to_string(after.counts[index]);
        text += slotLabel(index) + ": " + beforeText + " -> " + afterText;
        if (text.size() > 160) {
            text += "; ...";
            break;
        }
    }
    if (text.empty()) text = "nothing changed";
    return text;
}

// --- Reports ----------------------------------------------------------------

// The distinct identifiers of the filled inventory slots, so the player can
// read off the screen what the module actually sees. This is what turns "it
// says there is no totem" into an answer: if the totem is in the list under a
// name the module does not know, the name is right there.
std::string AutoTotemModule::describeInventory(void* player) const {
    const bedrocktools::huditems::ContainerSlots inventory =
        bedrocktools::huditems::playerInventory(player);
    if (!inventory) return "the inventory cannot be read";

    int filled = 0;
    int unnamed = 0;
    std::string names;
    for (std::size_t index = 0; index < inventory.count && index < kInventorySlots; ++index) {
        const ReadStack stack = readStack(player, static_cast<int>(index));
        if (!stack.filled) continue;
        ++filled;
        if (stack.name.empty()) {
            ++unnamed;
            continue;
        }
        // One entry per item, so a full inventory does not read as noise.
        if (names.find(stack.name) != std::string::npos) continue;
        if (!names.empty()) names += ", ";
        names += stack.name;
        if (names.size() > 70) break;
    }

    if (filled == 0) return "your inventory is empty";
    if (names.empty()) return "item names cannot be read on this build";
    std::string line = "sees: " + names;
    if (unnamed > 0) line += " (+" + std::to_string(unnamed) + " unnamed)";
    return line;
}

// The slot the player tapped may be the offhand slot: if it holds what the
// offhand holds, it is. Read here, on the step - never inside the tap event.
void AutoTotemModule::learnOffhandSlot(void* player) {
    if (m_lastPlayerTapAt == TimePoint{} || m_offhandSlot.valid()) {
        m_lastPlayerTap = Slot{};
        return;
    }
    // The offhand is never one of the inventory's own collections: a tap there
    // says nothing about where the offhand is, even if the item matches.
    if (m_lastPlayerTap.collection == kInventoryCollection ||
        m_lastPlayerTap.collection == kHotbarCollection) {
        m_lastPlayerTap = Slot{};
        return;
    }

    const Offhand offhand = readOffhand(player);
    const ScreenSlot tapped = screenSlot(m_controller, m_lastPlayerTap.collection, m_lastPlayerTap.index);
    m_lastPlayerTap = Slot{};
    if (!offhand.occupied) return;
    if (!tapped || tapped.name != offhand.name) return;

    // The player tapped the slot that holds what they are holding in the
    // offhand: that is the offhand slot, straight from the game.
    m_offhandSlot = m_lastPlayerTap;
    logLine(ANDROID_LOG_WARN, "AutoTotem: the offhand slot is %s[%d] (from your tap)",
            m_offhandSlot.collection.c_str(), m_offhandSlot.index);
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
        if (isTotemName(stack.name)) ++totems;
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
    m_pressHandler = 0;
    m_tappedCollections.clear();
    m_taps = 0;
    m_snapshot = Snapshot{};
    forgetMove();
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

// True when the player has been quiet long enough for the module to act. A
// screen that reports selections over and over on its own would otherwise keep
// the module quiet forever, so the wait is bounded and says so once.
bool AutoTotemModule::touchQuietNow(const TimePoint& now) {
    if (now - m_lastTouchAt >= std::chrono::milliseconds(kTouchQuietMs)) {
        m_touchBlockedSince = TimePoint{};
        m_touchWarned = false;
        return true;
    }
    if (m_touchBlockedSince == TimePoint{}) m_touchBlockedSince = now;
    if (now - m_touchBlockedSince > std::chrono::seconds(3)) {
        if (!m_touchWarned) {
            m_touchWarned = true;
            logLine(ANDROID_LOG_WARN,
                    "AutoTotem: the screen keeps reporting slot selections; carrying on");
        }
        return true;
    }
    setStatus(m_statusState.empty() ? "working" : m_statusState,
              "waiting for you to stop tapping");
    return false;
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
