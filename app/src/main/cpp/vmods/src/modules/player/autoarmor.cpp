#include "autoarmor.hpp"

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
#include <pl/memory/Vtable.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cctype>
#include <cstdarg>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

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
// screen is the same class and the same container model); no storage screen
// binds the armor container or may be acted on.
constexpr const char* kInventoryScreenType = "24CraftingScreenController";
constexpr const char* kMinecraftLibrary = "libminecraftpe.so";

// ScreenController::onOpen - the first virtual of the screen class itself, and
// the one every screen of its own kind overrides, which makes it the class
// identity test. Its slot is derived from the interface it follows: two
// destructor slots, then the five interface virtuals (preFrameTick, tick,
// handleEvent, getRoute, setScreenState).
constexpr std::size_t kOnOpenSlot = 7;

// `tick`, one of the interface virtuals, for a second, weaker identity signal.
constexpr std::size_t kTickSlot = 3;

// How often the same move may not land before the module stops for this screen.
constexpr int kMaxRepeats = 4;

// How many moves one visit to the inventory screen may take.
constexpr int kMaxMovesPerScreen = 24;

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

// --- Reading the running game instead of guessing ----------------------------

// Does this address belong to the game library? Every function this module
// calls has to be one, so a slot that turns out to hold something else - an old
// build with a shorter vtable, a class that is not what it looked like - is
// never called.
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
// name's length first). This is how the module tells an inventory screen from a
// chest, tells a wearable item from anything else, and reports both in the log -
// all without a signature or a slot number, so a game update cannot break it.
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
// is the length the compiler writes in front of a class name.
std::string shortClassName(std::string_view name) {
    std::size_t start = 0;
    while (start < name.size() && std::isdigit(static_cast<unsigned char>(name[start]))) ++start;
    return std::string(name.substr(start));
}

bool mentions(std::string_view haystack, std::string_view needle) {
    return haystack.find(needle) != std::string_view::npos;
}

// The player's own inventory screen, or the crafting table (the same class). The
// names are matched loosely on purpose: a class the game renames still says what
// it is.
bool isInventoryScreenClass(std::string_view name) {
    return mentions(name, "CraftingScreenController") || mentions(name, "InventoryScreenController");
}

// A wearable piece, by the class the game compiled for it: the armor item class
// itself (and its subclasses, e.g. a humanoid armor item) and the elytra.
bool isArmorItemClass(std::string_view name) {
    return mentions(name, "ArmorItem") || mentions(name, "ElytraItem");
}

// The functions of one screen controller that were found in the running game.
struct ScreenCalls {
    std::uintptr_t onOpen = 0;
    std::uintptr_t tick = 0;
    // The cursor route, when it could be located: the screen's "take half a
    // stack" and "put the cursor stack down" entries.
    std::uintptr_t takeHalf = 0;
    std::uintptr_t placeAll = 0;
    // Where those two came from, and which slots they sit in, for the log.
    const char* takeSource = "not found";
    int takeSlot = -1;
    int placeSlot = -1;

    bool cursorRoute() const { return takeHalf != 0 && placeAll != 0; }
};

// A `bl` (or a tail `b`) to the given target inside a function's first
// instructions. The screen's own "move the whole stack" entry calls the
// quick-move this way, which is what makes that entry findable in a build whose
// vtable layout is not known here.
bool callsInto(const void* function, const void* target) {
    if (!function || !target || !insideGameLibrary(function)) return false;

    const auto* code = static_cast<const std::uint32_t*>(function);
    const auto base = reinterpret_cast<std::uintptr_t>(function);
    for (std::size_t index = 0; index < 96; ++index) {
        const std::uint32_t instruction = code[index];
        if (instruction == 0xD65F03C0u) break; // ret: the function ends here
        const std::uint32_t opcode = instruction & 0xFC000000u;
        if (opcode != 0x94000000u && opcode != 0x14000000u) continue;
        const auto immediate = static_cast<std::int32_t>(instruction << 6) >> 6;
        const auto destination = base + static_cast<std::uintptr_t>(static_cast<std::intptr_t>(immediate) * 4);
        if (reinterpret_cast<const void*>(destination) == target) return true;
    }
    return false;
}

// How many slots of a vtable still look like functions. The class' own entries
// are functions and the entry after them is the next vtable's offset-to-top word
// (0 or negative, never a function), so this measures the vtable's size - and
// with it which of the two known layouts an unknown build has.
std::size_t vtableExtent(void** vtable, std::size_t limit) {
    std::size_t extent = 0;
    for (std::size_t slot = 0; slot < limit; ++slot) {
        if (!insideGameLibrary(vtable[slot])) break;
        ++extent;
    }
    return extent;
}

std::size_t slotOfAddress(void** vtable, std::size_t limit, std::uintptr_t address) {
    if (!address) return static_cast<std::size_t>(-1);
    for (std::size_t slot = 0; slot < limit; ++slot) {
        if (reinterpret_cast<std::uintptr_t>(vtable[slot]) == address) return slot;
    }
    return static_cast<std::size_t>(-1);
}

// The four cursor/quick-move entry points of a container screen are consecutive:
//
//     _handleTakeHalf, _handlePlaceAll, _handlePlaceOne, _handleTakePlace
//
// (the order is the same in every game version checked, only the absolute slot
// moves), and the last of them is the one the touch UI uses for "move the whole
// stack" - so it is the one whose code calls the quick-move. That is the anchor:
// find the entry that calls the quick-move, and the two cursor calls the module
// needs sit three and two slots before it.
//
// A second anchor is available when the launcher's own slot-selected signature
// resolves, since that function is a vtable entry too; both are tried, and
// whichever hypothesis is consistent with the quick-move caller wins. When
// nothing is consistent, the module stays on the quick-move route rather than
// calling a slot it cannot identify.
void resolveCursorCalls(void** vtable, std::size_t limit, ScreenCalls& calls) {
    const auto quickMove = bedrocktools::memory::resolve(
        bedrocktools::memory::SignatureId::ContainerScreenControllerHandleAutoPlace);
    if (!quickMove || !vtable) return;

    // Every screen-controller entry whose code calls the quick-move.
    std::vector<std::size_t> callers;
    for (std::size_t slot = 8; slot + 4 < limit; ++slot) {
        if (callsInto(vtable[slot], reinterpret_cast<const void*>(quickMove))) callers.push_back(slot);
    }
    const auto isCaller = [&callers](std::size_t slot) {
        return std::find(callers.begin(), callers.end(), slot) != callers.end();
    };

    const auto slotOfSelected = slotOfAddress(
        vtable, limit,
        bedrocktools::memory::resolve(
            bedrocktools::memory::SignatureId::ContainerScreenControllerOnContainerSlotSelected));

    // Candidate positions of _handleTakeHalf, best first. The launcher's own
    // slot-selected signature is the anchor when it resolves: that entry follows
    // the take/place family by one slot, so the family starts four slots before
    // it - the relation both known layouts have, without either layout's numbers
    // being written down anywhere.
    std::vector<std::pair<std::size_t, const char*>> candidates;
    if (slotOfSelected != static_cast<std::size_t>(-1) && slotOfSelected >= 4) {
        candidates.emplace_back(slotOfSelected - 4, "slot-selected signature");
    }
    // The layouts seen so far, for a build where the signature does not resolve.
    candidates.emplace_back(40, "known 1.21.9x layout");
    candidates.emplace_back(10, "known 1.21.0 layout");

    for (const auto& [takeHalf, source] : candidates) {
        const std::size_t placeAll = takeHalf + 1;
        const std::size_t placeOne = takeHalf + 2;
        const std::size_t takePlace = takeHalf + 3;
        if (takePlace >= limit) continue;
        if (!insideGameLibrary(vtable[takeHalf]) || !insideGameLibrary(vtable[placeAll]) ||
            !insideGameLibrary(vtable[placeOne]) || !insideGameLibrary(vtable[takePlace])) {
            continue;
        }
        // _handleTakeHalf itself is not the entry that calls the quick-move; the
        // one that does is its fourth neighbour. Requiring that keeps a stray
        // hypothesis (a different function that also happens to call it) out.
        if (isCaller(takeHalf) || isCaller(placeAll) || isCaller(placeOne) || !isCaller(takePlace)) continue;

        calls.takeHalf = reinterpret_cast<std::uintptr_t>(vtable[takeHalf]);
        calls.placeAll = reinterpret_cast<std::uintptr_t>(vtable[placeAll]);
        calls.takeSource = source;
        calls.takeSlot = static_cast<int>(takeHalf);
        calls.placeSlot = static_cast<int>(placeAll);
        return;
    }
}

const ScreenCalls& screenCallsFor(void* controller) {
    static ScreenCalls calls;
    static std::once_flag once;
    std::call_once(once, [&] {
        calls.tick = pl::memory::resolveVtableFunction(kInventoryScreenType, kTickSlot, kMinecraftLibrary);
        calls.onOpen = pl::memory::resolveVtableFunction(kInventoryScreenType, kOnOpenSlot, kMinecraftLibrary);

        void** vtable = vtableOf(controller);
        if (!vtable) return;
        const std::size_t extent = vtableExtent(vtable, 96);
        resolveCursorCalls(vtable, extent > 96 ? 96 : extent, calls);
        logLine(ANDROID_LOG_INFO,
                "AutoArmor: screen controller vtable is %zu entries long; cursor calls %s%s%s",
                extent, calls.cursorRoute() ? "found at " : "not found",
                calls.cursorRoute() ? std::to_string(calls.takeSlot).c_str() : "",
                calls.cursorRoute() ? (" and " + std::to_string(calls.placeSlot)).c_str() : "");
    });
    return calls;
}

// Whether the controller in hand is the player's own inventory screen:
//
//   * the class' onOpen entry, resolved from the class' typeinfo and compared
//     with the live object's - every screen kind overrides it, so a chest screen
//     does not match;
//   * the class name of the live object;
//   * and, independently of both, whether the screen binds the armor collection
//     at all - only the inventory screen and the crafting table do.
int screenIdentity(void* controller) {
    if (!controller) return -1;
    void** vtable = vtableOf(controller);
    if (!vtable) return -1;

    const ScreenCalls& calls = screenCallsFor(controller);
    bool known = false;
    if (calls.onOpen != 0) {
        if (reinterpret_cast<std::uintptr_t>(vtable[kOnOpenSlot]) != calls.onOpen) return 0;
        known = true;
    }
    if (calls.tick != 0 && !known) {
        // Weaker: the shared interface entry, which every screen of this family
        // has. It cannot separate two screens, but it can tell "some container
        // screen" from "not one".
        known = reinterpret_cast<std::uintptr_t>(vtable[kTickSlot]) == calls.tick;
    }
    return known ? 1 : -1;
}

const char* describeIdentity(int identity) {
    if (identity == 1) return "inventory-class";
    if (identity == 0) return "other-screen";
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

// What the screen itself reports for one of its collection slots: whether it
// holds anything, and the identifier of what it holds (empty when the build
// does not let the module read identifiers). A screen that does not bind the
// collection reports nothing at all.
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
        // A collection the screen does not bind.
        return ScreenSlot{};
    }
    return slot;
}

// Is the piece the module expects still in that slot of the armor collection?
// The armor container holds one piece per slot, and only the inventory screen
// (and the crafting table) binds it at all, so a filled slot the screen reports
// is what makes a take-off safe.
bool armorSlotReady(void* controller, int slot, const std::string& expectedName) {
    const ScreenSlot onScreen = screenSlot(controller, kArmorCollection, slot);
    if (!onScreen) return false;
    return expectedName.empty() || onScreen.name.empty() || onScreen.name == expectedName;
}

// Is the armor collection part of this screen? Only the inventory screen (and
// the crafting table, which is the same class) binds it, which answers the
// question the module asks without depending on any class name. A screen that
// does not bind the name throws inside the game's map lookup; that is caught
// here and means "no".
bool armorCollectionBound(void* controller) {
    for (int slot = 0; slot < cheststealer::kArmorSlotCount; ++slot) {
        if (screenSlot(controller, kArmorCollection, slot)) return true;
    }
    return false;
}

// The identifier of the stack in one slot of the player's 36-stack inventory
// container, empty for an empty slot or an unreadable one.
std::string inventoryStackItemName(void* player, int stackIndex) {
    if (stackIndex < 0) return {};
    const bedrocktools::huditems::ContainerSlots slots = bedrocktools::huditems::playerInventory(player);
    if (!slots || static_cast<std::size_t>(stackIndex) >= slots.count) return {};
    const ItemStack stack(slots.stack(static_cast<std::size_t>(stackIndex)));
    if (stack.empty()) return {};
    return cheststealer::unqualifiedItemName(stack.rawNameId());
}

// The piece a slot of the inventory container holds, as the module reads it.
struct ReadStack {
    bool filled = false;
    void* handle = nullptr;
    std::string name;
    std::string itemClass;
    int maxDamage = 0;
    int damage = 0;
};

ReadStack readStack(void* player, int stackIndex) {
    ReadStack result;
    const bedrocktools::huditems::ContainerSlots slots = bedrocktools::huditems::playerInventory(player);
    if (!slots || static_cast<std::size_t>(stackIndex) >= slots.count) return result;
    const ItemStack stack(slots.stack(static_cast<std::size_t>(stackIndex)));
    if (stack.empty()) return result;
    result.filled = true;
    result.handle = slots.stack(static_cast<std::size_t>(stackIndex));
    result.name = cheststealer::unqualifiedItemName(stack.rawNameId());
    result.itemClass = shortClassName(objectClassName(stack.item()));
    result.maxDamage = stack.maxDamage();
    result.damage = stack.damage();
    return result;
}

} // namespace

int AutoArmorModule::s_lastGoodRoute = -1;

AutoArmorModule::AutoArmorModule()
    : Module("AutoArmor",
             "Equips the strongest armor piece of every slot from your inventory while the "
             "inventory screen is open.") {}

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

    logLine(ANDROID_LOG_WARN, "AutoArmor: quick-move=%s",
            ContainerScreenController::available() ? "available" : "missing");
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
    bool includeHotbar = m_includeHotbar;
    bool swapWorn = m_swapWorn;
    bool keepElytra = m_keepElytra;
    bool debugLog = m_debugLog;
    if (json.contains("delay")) delay = std::clamp(json["delay"].get<int>(), kMinDelayMs, kMaxDelayMs);
    if (json.contains("includeHotbar")) includeHotbar = json["includeHotbar"].get<bool>();
    if (json.contains("swapWorn")) swapWorn = json["swapWorn"].get<bool>();
    if (json.contains("keepElytra")) keepElytra = json["keepElytra"].get<bool>();
    if (json.contains("debugLog")) debugLog = json["debugLog"].get<bool>();

    if (delay != m_delayMs || includeHotbar != m_includeHotbar || swapWorn != m_swapWorn ||
        keepElytra != m_keepElytra) {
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

void AutoArmorModule::beginSession(void* controller, const char* how) {
    const int identity = screenIdentity(controller);
    const std::string className = shortClassName(objectClassName(controller));
    const bool classMatch = isInventoryScreenClass(className);
    // The identity test is only run when the class is one the module knows (a
    // mismatch on an unresolved class would say "not the inventory screen" about
    // something the module simply cannot see).
    const bool slotMatch = identity == 1;
    const bool armorBound = armorCollectionBound(controller);
    // The armor collection is the honest answer: only the inventory screen (and
    // the crafting table) binds it. The class name is the second signal, for a
    // build where a collection name moved.
    const bool inventoryScreen = armorBound || classMatch || slotMatch;

    m_controller = controller;
    m_active = true;
    m_inventoryScreen = inventoryScreen;
    m_stopped = false;
    m_moves = 0;
    m_repeats = 0;
    m_routeSwitches = 0;
    m_softKey.clear();
    m_softRepeats = 0;
    m_softFailure = false;
    m_digestLogged = false;
    m_cursor = CursorPlan{};
    resetMove();
    m_lastFailed = IssuedMove{};
    reschedule();

    const ScreenCalls& calls = screenCallsFor(controller);
    logLine(ANDROID_LOG_WARN,
            "AutoArmor: screen %s (%s, class=%s, armor-collection=%s, class-check=%s, vtable-check=%s, "
            "cursor-calls=%s)",
            inventoryScreen ? "taken over" : "ignored", how,
            className.empty() ? "unreadable" : className.c_str(),
            armorBound ? "bound" : "not-bound", classMatch ? "yes" : "no",
            describeIdentity(identity), calls.cursorRoute() ? "found" : "missing");

    // The first route is the one that worked last time in this process.
    m_route = s_lastGoodRoute == static_cast<int>(Route::Cursor) ? Route::Cursor : Route::QuickMove;
    if (m_route == Route::Cursor && !calls.cursorRoute()) m_route = Route::QuickMove;

    if (!inventoryScreen) {
        setStatus("screen not the inventory: " + (className.empty() ? std::string("unknown") : className),
                  "AutoArmor only works in your own inventory");
        return;
    }
    setStatus(std::string("working (") + (m_route == Route::Cursor ? "cursor" : "quick-move") + " route)",
              "looking at your inventory");
}

void AutoArmorModule::onScreenState(const bedrocktools::events::ScreenStateEvent& event) {
    using namespace bedrocktools::events;
    if (event.screen != ScreenKind::Container) return;

    if (event.phase == ScreenPhase::Closed) {
        if (m_active && (event.controller == m_controller || !event.controller)) endSession();
        return;
    }

    // Another screen opening means the one this session belongs to is gone.
    if (m_active && event.controller != m_controller) endSession();
    if (!enabled || !event.controller) return;
    // A controller the module already gave up on (its moves do not land) is not
    // taken over again by its own open event.
    if (event.controller == m_adoptedFrom) return;

    beginSession(event.controller, "opened");
    if (!m_inventoryScreen) {
        // Not a screen the module acts on - release it right away, so a stale
        // controller pointer is never kept around, and remember it so its own
        // open event does not start a second session.
        m_adoptedFrom = m_controller;
        endSession();
    }
}

// A tap inside an open screen hands over the controller and the name of the
// collection that was tapped. That is the module's fallback way of finding the
// inventory screen (and its built-in diagnosis: the name is logged), used when
// the open event did not match, and it doubles as the answer to "does this build
// call the armor collection armor_items?".
void AutoArmorModule::onSlotSelected(const bedrocktools::events::ContainerSlotSelectedEvent& event) {
    if (!enabled || !event.controller || event.afterSelection) return;

    const bool armor = event.collectionName == kArmorCollection;
    if (!m_active && !m_stopped) {
        const std::string className = shortClassName(objectClassName(event.controller));
        if (armor || (isInventoryScreenClass(className) &&
                      (event.collectionName == kInventoryCollection ||
                       event.collectionName == kHotbarCollection))) {
            logLine(ANDROID_LOG_WARN, "AutoArmor: took the screen over from a tap (%s[%d])",
                    event.collectionName.c_str(), event.index);
            beginSession(event.controller, "slot tap");
        } else if (m_debugLog) {
            debug("AutoArmor: tap on %s[%d] (class=%s) - not taken over", event.collectionName.c_str(),
                  event.index, className.empty() ? "unreadable" : className.c_str());
        }
    }
}

void AutoArmorModule::onUpdate() {
    if (!enabled) return;
    refreshStatus();
    if (!m_active || !m_inventoryScreen || !m_controller || m_stopped) return;
    if (Clock::now() < m_nextStepAt) return;
    step();
}

void AutoArmorModule::step() {
    auto* player = localPlayer();
    if (!player) {
        reschedule();
        return;
    }

    const WornArmor worn = readWornArmor(player);
    judgeLastMove(worn, player);
    if (m_stopped) return;

    // A piece is on the cursor and has to be set down before anything else.
    if (m_cursor.active) {
        issuePlaceFromCursor();
        return;
    }

    Candidate candidate;
    if (!findCandidate(worn, player, candidate)) {
        if (!m_digestLogged) {
            m_digestLogged = true;
            logInventoryDigest(player);
        }
        if (!m_namesUnreadable && !m_statusState.empty() && m_statusState.starts_with("working")) {
            setStatus(m_statusState, "nothing left to equip");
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

    // Where the screen keeps that stack. The mapping is asked of the screen
    // itself instead of being assumed, and a piece that cannot be found in any
    // of its collections is left where it is.
    std::string collection;
    int index = -1;
    if (!locateStackInScreen(player, candidate.stackIndex, candidate.name, collection, index)) {
        debug("AutoArmor: the screen does not show the stack in slot %d; leaving it alone",
              candidate.stackIndex);
        setStatus(m_statusState, "the screen does not show the piece");
        m_digestLogged = false;
        reschedule();
        return;
    }

    if (candidate.action == Candidate::Action::Unequip) {
        if (m_route == Route::Cursor && screenCallsFor(m_controller).cursorRoute()) {
            // Take the worn piece onto the cursor and carry it into the first
            // free inventory stack.
            const int freeSlot = freeInventorySlot(player);
            if (freeSlot < 0) {
                debug("AutoArmor: no free inventory stack for the worn piece");
                m_stopped = true;
                setStatus("stopped", "no free inventory slot");
                return;
            }
            CursorPlan destination;
            destination.active = true;
            destination.toArmorSlot = false;
            destination.slot = candidate.slot;
            destination.expected = candidate.score;
            destination.name = kArmorCollection;
            destination.sourceCollection = kArmorCollection;
            destination.sourceIndex = static_cast<int>(cheststealer::armorIndex(candidate.slot));
            destination.destinationStackIndex = freeSlot;
            if (freeSlot < static_cast<int>(kHotbarSlots)) {
                destination.destinationCollection = kHotbarCollection;
                destination.destinationIndex = freeSlot;
            } else {
                destination.destinationCollection = kInventoryCollection;
                destination.destinationIndex = freeSlot - static_cast<int>(kHotbarSlots);
            }
            issueTake(candidate, destination);
            return;
        }
        issueQuickUnequip(candidate);
        return;
    }

    // A piece whose armor slot could not be read is moved with the quick-move,
    // which lets the game choose the slot it belongs to; the cursor route would
    // have to name a slot this mode does not know.
    if (!candidate.slotUnknown && m_route == Route::Cursor && screenCallsFor(m_controller).cursorRoute()) {
        CursorPlan destination;
        destination.active = true;
        destination.toArmorSlot = true;
        destination.slot = candidate.slot;
        destination.expected = candidate.score;
        destination.name = candidate.name;
        destination.sourceCollection = collection;
        destination.sourceIndex = index;
        destination.sourceStackIndex = candidate.stackIndex;
        issueTake(candidate, destination);
        return;
    }
    issueQuickEquip(candidate, collection, index);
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
        worn.names[index] = name;
        worn.scored.remember(slot, cheststealer::armorScoreOf(piece, name));
        ++worn.measuredCount;
    }
    return worn;
}

bool AutoArmorModule::locateStackInScreen(void* player, int stackIndex, const std::string& name,
                                          std::string& collection, int& index) const {
    if (stackIndex < 0 || !player) return false;

    struct Location {
        const char* collection;
        int index;
    };
    // The layout the player's own inventory screen uses is offered first, then
    // the variations a build could have (the hotbar listed as part of the
    // inventory grid, the grid listed by the container's own numbering).
    const std::vector<Location> candidates = stackIndex < static_cast<int>(kHotbarSlots)
        ? std::vector<Location>{{kHotbarCollection, stackIndex},
                                {kInventoryCollection, stackIndex}}
        : std::vector<Location>{{kInventoryCollection, stackIndex - static_cast<int>(kHotbarSlots)},
                                {kInventoryCollection, stackIndex},
                                {kHotbarCollection, stackIndex}};

    for (const Location& candidate : candidates) {
        if (candidate.index < 0) continue;
        const ScreenSlot slot = screenSlot(m_controller, candidate.collection, candidate.index);
        if (!slot) continue;
        if (!name.empty() && !slot.name.empty() && slot.name != name) continue;
        collection = candidate.collection;
        index = candidate.index;
        return true;
    }
    return false;
}

bool AutoArmorModule::findCandidate(const WornArmor& worn, void* player, Candidate& candidate) const {
    const bedrocktools::huditems::ContainerSlots inventory =
        bedrocktools::huditems::playerInventory(player);
    if (!inventory) return false;

    // A worn piece that comes off needs a free stack in the inventory to land on:
    // armor does not stack, so the game cannot put it anywhere else.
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
        const ReadStack piece = readStack(player, static_cast<int>(index));
        if (!piece.filled) continue;

        cheststealer::ArmorSlot slot = cheststealer::armorSlotOf(piece.name);
        bool slotUnknown = false;
        if (!cheststealer::isArmorSlot(slot)) {
            if (piece.name.empty() && isArmorItemClass(piece.itemClass)) {
                // The build does not let the module read identifiers: it can
                // still see that the piece is wearable, and the game itself
                // routes it into the slot it belongs to - but then the module
                // cannot compare it with what is worn, so it only fills empty
                // slots.
                slotUnknown = true;
            } else {
                continue;
            }
        }
        if (m_keepElytra && worn.elytra &&
            slot == cheststealer::ArmorSlot::Chestplate) {
            continue;
        }

        const cheststealer::ArmorScore score = cheststealer::armorScoreOf(ItemStack(piece.handle), piece.name);

        Candidate::Action action = Candidate::Action::Equip;
        int targetSlot = -1;
        if (slotUnknown) {
            // No slot known: equip only when some armor slot is free, and never
            // take anything off.
            bool anyFree = false;
            for (int armorSlot = 0; armorSlot < cheststealer::kArmorSlotCount; ++armorSlot) {
                if (!worn.occupied[armorSlot]) {
                    anyFree = true;
                    targetSlot = armorSlot;
                    break;
                }
            }
            // Filling an empty slot takes nothing off the player, so the
            // "only fill empty slots" setting has nothing to say about it.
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
        candidate.slot = slotUnknown
                             ? static_cast<cheststealer::ArmorSlot>(targetSlot < 0 ? 0 : targetSlot)
                             : slot;
        candidate.slotUnknown = slotUnknown;
        candidate.score = score;
        candidate.name = piece.name;
        candidate.stackIndex = static_cast<int>(index);
        candidate.wornName = cheststealer::isArmorSlot(slot)
                                 ? worn.names[cheststealer::armorIndex(slot)]
                                 : std::string{};
        found = true;
    }
    return found;
}

void AutoArmorModule::judgeLastMove(const WornArmor& worn, void* player) {
    if (m_issued.kind == IssuedMove::Kind::None) return;

    const std::size_t slotIndex = cheststealer::armorIndex(m_issued.slot);
    bool landed = false;
    bool routeFailure = false;
    m_softFailure = false;
    switch (m_issued.kind) {
        case IssuedMove::Kind::QuickMoveEquip: {
            // The piece left the stack it was in. Its only destinations are the
            // armor slot it belongs to and an empty inventory stack (armor does
            // not stack, so the game cannot merge it somewhere), and a piece
            // that ends up back in the inventory is simply chosen again - until
            // it has been sent there often enough that this build is clearly not
            // routing wearables into their armor slot.
            landed = m_issued.stackIndex >= 0 &&
                     inventoryStackItemName(player, m_issued.stackIndex) != m_issued.name;
            if (landed && worn.measuredCount <= m_issued.wornMeasuredCount) {
                noteMoveWithoutWearing(m_issued.name, m_issued.slot);
            }
            if (!landed) routeFailure = true;
            break;
        }
        case IssuedMove::Kind::QuickMoveUnequip:
            landed = !worn.occupied[slotIndex] ||
                     (worn.scored.known[slotIndex] && !(worn.scored.score[slotIndex] == m_issued.wornScore));
            break;
        case IssuedMove::Kind::TakeToCursor:
            if (m_issued.fromArmorSlot) {
                // Out of the armor slot onto the cursor.
                landed = !worn.occupied[slotIndex];
            } else {
                landed = inventoryStackItemName(player, m_issued.stackIndex) != m_issued.name;
            }
            if (!landed) {
                // Nothing was picked up, so nothing is on the cursor.
                m_cursor.active = false;
                routeFailure = true;
                debug("AutoArmor: picking %s[%d] up did not work", m_issued.collection.c_str(),
                      m_issued.index);
            }
            break;
        case IssuedMove::Kind::PlaceFromCursor:
            if (m_issued.armorDestination) {
                landed = worn.scored.known[slotIndex] &&
                         !m_issued.expected.betterThan(worn.scored.score[slotIndex]);
            } else {
                const std::string held = inventoryStackItemName(player, m_issued.destinationStackIndex);
                landed = !held.empty() || m_issued.name.empty();
            }
            if (!landed) {
                routeFailure = true;
                debug("AutoArmor: putting the cursor stack into %s[%d] did not work",
                      m_issued.collection.c_str(), m_issued.index);
                if (!m_cursor.returning && m_cursor.sourceIndex >= 0) {
                    // Put the piece back where it came from before anything
                    // else, so it is not left on the cursor.
                    m_cursor.toArmorSlot = false;
                    m_cursor.returning = true;
                    m_cursor.destinationCollection = m_cursor.sourceCollection;
                    m_cursor.destinationIndex = m_cursor.sourceIndex;
                    m_cursor.destinationStackIndex = m_cursor.sourceStackIndex;
                }
            }
            break;
        case IssuedMove::Kind::None:
            break;
    }

    if (landed) {
        m_repeats = 0;
        m_lastFailed = IssuedMove{};
        if (m_issued.kind == IssuedMove::Kind::PlaceFromCursor) m_cursor = CursorPlan{};
        // Remember the route that works, so the next screen starts with it.
        s_lastGoodRoute = static_cast<int>(m_route);
    } else {
        m_lastFailed = m_issued;
    }
    const IssuedMove::Kind kind = m_issued.kind;
    resetMove();

    if (m_softFailure) {
        advanceRoute("the quick-move moves the piece but does not put it on");
        return;
    }
    if (routeFailure && m_cursor.returning) {
        // The piece is on its way back; do not change routes underneath it.
        return;
    }
    if (routeFailure) {
        if (m_route == Route::Cursor) {
            advanceRoute(kind == IssuedMove::Kind::PlaceFromCursor
                             ? "the cursor stack was not accepted"
                             : "the piece could not be picked up");
        } else if (!noteMoveAttempt(kind, Candidate{}, m_lastFailed.collection, m_lastFailed.index)) {
            advanceRoute("the quick-move does not reach the armor slot");
        }
    }
}

void AutoArmorModule::noteMoveWithoutWearing(const std::string& name, cheststealer::ArmorSlot slot) {
    const std::string key = name + "#" + std::to_string(static_cast<int>(slot));
    if (key == m_softKey) {
        ++m_softRepeats;
    } else {
        m_softKey = key;
        m_softRepeats = 1;
    }
    debug("AutoArmor: the piece left its slot but is still not worn (time %d)", m_softRepeats);
    if (m_softRepeats >= 2) m_softFailure = true;
}

void AutoArmorModule::advanceRoute(const char* why) {
    if (++m_routeSwitches > 3) {
        // Neither route moves anything on this build; stop instead of switching
        // back and forth.
        m_stopped = true;
        setStatus("stopped", why);
        logLine(ANDROID_LOG_WARN, "AutoArmor: neither route works here (%s)", why);
        return;
    }
    if (m_route == Route::Cursor) {
        m_route = Route::QuickMove;
        debug("AutoArmor: %s - falling back to the quick-move route", why);
        setStatus("working (quick-move route)", why);
    } else {
        m_route = Route::Cursor;
        debug("AutoArmor: %s - trying the cursor route", why);
        setStatus("working (cursor route)", why);
    }
    m_repeats = 0;
    m_lastFailed = IssuedMove{};
    m_moves = 0;
    m_softKey.clear();
    m_softRepeats = 0;
    m_softFailure = false;
    reschedule();
}

bool AutoArmorModule::noteMoveAttempt(IssuedMove::Kind kind, const Candidate& candidate,
                                      const std::string& collection, int index) {
    bool repeated = m_lastFailed.kind == kind && m_lastFailed.collection == collection &&
                    m_lastFailed.index == index;
    if (!repeated && kind == IssuedMove::Kind::QuickMoveEquip && !candidate.name.empty() &&
        m_lastFailed.kind == kind && m_lastFailed.slot == candidate.slot &&
        m_lastFailed.name == candidate.name) {
        // The quick-move may shuffle the piece around without equipping it; the
        // same piece failing for the same armor slot is a repeat wherever the
        // game left it.
        repeated = true;
        m_lastFailed.index = index;
        m_lastFailed.collection = collection;
    }
    if (!repeated) {
        m_repeats = 0;
        return true;
    }
    if (++m_repeats < kMaxRepeats) return true;
    debug("AutoArmor: %s[%d] does not land on this screen", collection.c_str(), index);
    return false;
}

void AutoArmorModule::issueQuickEquip(const Candidate& candidate, const std::string& collection,
                                      int index) {
    if (!ContainerScreenController::available()) {
        debug("AutoArmor: the quick-move is not available in this build");
        m_stopped = true;
        setStatus("stopped", "this build has no quick-move");
        return;
    }
    if (!noteMoveAttempt(IssuedMove::Kind::QuickMoveEquip, candidate, collection, index)) {
        m_stopped = true;
        setStatus("stopped", "the move does not land");
        return;
    }
    if (!quickMove(m_controller, collection, index)) {
        debug("AutoArmor: the quick-move call failed");
        m_stopped = true;
        setStatus("stopped", "the quick-move call failed");
        return;
    }

    const std::size_t slotIndex = cheststealer::armorIndex(candidate.slot);
    const WornArmor worn = readWornArmor(localPlayer());
    m_issued.kind = IssuedMove::Kind::QuickMoveEquip;
    m_issued.slot = candidate.slot;
    m_issued.collection = collection;
    m_issued.index = index;
    m_issued.name = candidate.name;
    m_issued.stackIndex = candidate.stackIndex;
    m_issued.wornOccupied = worn.occupied[slotIndex];
    m_issued.wornKnown = worn.scored.known[slotIndex];
    m_issued.wornMeasuredCount = worn.measuredCount;
    m_issued.wornScore = worn.scored.score[slotIndex];
    ++m_moves;
    debug("AutoArmor: quick-moving %s[%d]%s", collection.c_str(), index,
          candidate.name.empty() ? "" : (" (" + candidate.name + ")").c_str());
    setStatus(m_statusState, "moving " + (candidate.name.empty() ? collection : candidate.name));
    reschedule();
}

void AutoArmorModule::issueQuickUnequip(const Candidate& candidate) {
    const std::string armor(kArmorCollection);
    const int index = static_cast<int>(cheststealer::armorIndex(candidate.slot));
    if (!armorSlotReady(m_controller, index, candidate.wornName)) {
        // The screen does not show the worn piece in that armor slot, so the
        // take-off is not issued: nothing is called on an assumption.
        debug("AutoArmor: the screen does not show the worn piece in armor_items[%d]", index);
        m_stopped = true;
        setStatus("stopped", "the screen does not show the armor slot");
        return;
    }
    if (!ContainerScreenController::available()) {
        m_stopped = true;
        setStatus("stopped", "this build has no quick-move");
        return;
    }
    if (!noteMoveAttempt(IssuedMove::Kind::QuickMoveUnequip, candidate, armor, index)) {
        m_stopped = true;
        setStatus("stopped", "taking the worn piece off does not work");
        return;
    }
    if (!quickMove(m_controller, armor, index)) {
        m_stopped = true;
        setStatus("stopped", "the quick-move call failed");
        return;
    }

    const std::size_t slotIndex = cheststealer::armorIndex(candidate.slot);
    const WornArmor worn = readWornArmor(localPlayer());
    m_issued.kind = IssuedMove::Kind::QuickMoveUnequip;
    m_issued.slot = candidate.slot;
    m_issued.collection = armor;
    m_issued.index = index;
    m_issued.wornOccupied = worn.occupied[slotIndex];
    m_issued.wornKnown = worn.scored.known[slotIndex];
    m_issued.wornMeasuredCount = worn.measuredCount;
    m_issued.wornScore = worn.scored.score[slotIndex];
    ++m_moves;
    debug("AutoArmor: quick-moving the worn piece out of arm.%d", static_cast<int>(slotIndex));
    setStatus(m_statusState, "taking the worn piece off");
    reschedule();
}

void AutoArmorModule::issueTake(const Candidate& candidate, const CursorPlan& destination) {
    const ScreenCalls& calls = screenCallsFor(m_controller);
    if (!calls.cursorRoute()) {
        m_route = Route::QuickMove;
        return;
    }

    const bool fromArmor = destination.sourceCollection == kArmorCollection;
    const std::string collection = destination.sourceCollection;
    const int index = destination.sourceIndex;
    if (!noteMoveAttempt(IssuedMove::Kind::TakeToCursor, candidate, collection, index)) {
        m_stopped = true;
        setStatus("stopped", "the piece cannot be picked up");
        return;
    }

    try {
        using TakeFunction = void (*)(void*, const void*, int);
        reinterpret_cast<TakeFunction>(calls.takeHalf)(m_controller, &collection, index);
    } catch (...) {
        m_stopped = true;
        setStatus("stopped", "picking the piece up failed");
        return;
    }

    m_issued.kind = IssuedMove::Kind::TakeToCursor;
    m_issued.slot = candidate.slot;
    m_issued.collection = collection;
    m_issued.index = index;
    m_issued.name = candidate.name;
    m_issued.stackIndex = fromArmor ? -1 : destination.sourceStackIndex;
    m_issued.fromArmorSlot = fromArmor;
    m_issued.destinationStackIndex = destination.destinationStackIndex;
    m_cursor = destination;
    ++m_moves;
    debug("AutoArmor: picking %s[%d] up onto the cursor", collection.c_str(), index);
    setStatus(std::string("working (cursor route, ") + calls.takeSource + ")", "picking the piece up");
    reschedule();
}

void AutoArmorModule::issuePlaceFromCursor() {
    const ScreenCalls& calls = screenCallsFor(m_controller);
    const std::string collection =
        m_cursor.toArmorSlot ? std::string(kArmorCollection) : m_cursor.destinationCollection;
    const int index = m_cursor.toArmorSlot ? static_cast<int>(cheststealer::armorIndex(m_cursor.slot))
                                           : m_cursor.destinationIndex;
    if (!calls.cursorRoute() || collection.empty() || index < 0) {
        m_route = Route::QuickMove;
        m_cursor = CursorPlan{};
        return;
    }
    if (!noteMoveAttempt(IssuedMove::Kind::PlaceFromCursor, Candidate{}, collection, index)) {
        m_stopped = true;
        setStatus("stopped", "the piece cannot be put down");
        return;
    }

    try {
        using PlaceFunction = void (*)(void*, const void*, int);
        reinterpret_cast<PlaceFunction>(calls.placeAll)(m_controller, &collection, index);
    } catch (...) {
        m_stopped = true;
        setStatus("stopped", "putting the piece down failed");
        return;
    }

    m_issued.kind = IssuedMove::Kind::PlaceFromCursor;
    m_issued.slot = m_cursor.slot;
    m_issued.collection = collection;
    m_issued.index = index;
    m_issued.name = m_cursor.name;
    m_issued.armorDestination = m_cursor.toArmorSlot;
    m_issued.destinationStackIndex = m_cursor.destinationStackIndex;
    m_issued.expected = m_cursor.expected;
    ++m_moves;
    debug("AutoArmor: putting the cursor stack into %s[%d]", collection.c_str(), index);
    setStatus(m_statusState, "putting the piece down");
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
    int armorKnown = 0;
    std::string sample;
    for (std::size_t index = 0; index < inventory.count && index < kInventorySlots; ++index) {
        const ReadStack stack = readStack(player, static_cast<int>(index));
        if (!stack.filled) continue;
        ++filled;
        if (!stack.name.empty()) ++named;
        if (cheststealer::isArmorSlot(cheststealer::armorSlotOf(stack.name)) ||
            isArmorItemClass(stack.itemClass)) {
            ++armorKnown;
        }
        if (sample.size() < 220) {
            if (!sample.empty()) sample += ", ";
            sample += stack.name.empty()
                          ? ("?" + (stack.itemClass.empty() ? std::string("(class unreadable)")
                                                            : stack.itemClass) +
                             "/" + std::to_string(stack.maxDamage))
                          : stack.name + (stack.maxDamage > 0
                                              ? "/" + std::to_string(stack.maxDamage - stack.damage) +
                                                    "of" + std::to_string(stack.maxDamage)
                                              : "");
        }
    }

    if (named == 0 && filled > 0) m_namesUnreadable = true;
    logLine(ANDROID_LOG_WARN,
            "AutoArmor: inventory %zu slots, %d filled, %d with an identifier, %d wearable [%s]",
            inventory.count, filled, named, armorKnown, sample.c_str());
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
    m_stopped = false;
    m_namesUnreadable = false;
    m_digestLogged = false;
    m_controller = nullptr;
    m_moves = 0;
    m_repeats = 0;
    m_routeSwitches = 0;
    m_cursor = CursorPlan{};
    resetMove();
    m_lastFailed = IssuedMove{};
    m_statusUntil = Clock::now() + std::chrono::milliseconds(kStatusHoldMs);
}

void AutoArmorModule::resetMove() {
    m_issued = IssuedMove{};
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

// Two lines of text under the mod menu's overlay: the state of the module and
// the last thing it did or could not do. It is the on-screen half of the log, so
// a build where the module does nothing says why without a logcat reader.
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
    float y = 6.0f;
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

    add("AutoArmor: " + m_statusState, 0xFFFFD24Du, y);
    if (!m_statusAction.empty()) add(m_statusAction, 0xFFFFFFFFu, y + 15.0f);

    pl::modmenu::submitDrawCommands(moduleId, std::span<const pl::modmenu::DrawCommand>(commands.data(), count));
    m_statusSubmitted = true;
}
