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

namespace {

using Clock = std::chrono::steady_clock;

namespace off = bedrocktools::sdk::offsets;

using bedrocktools::sdk::ContainerScreenController;
using bedrocktools::sdk::ItemStack;

// The tag the launcher's log overlay can be filtered by.
constexpr const char* kLogTag = "AutoTotem";

// The collections the game's UI properties name, the same names the screen
// controller resolves: the player's inventory grid and hotbar, the combined
// pocket-UI grid and the armor column.
constexpr const char* kInventoryCollection = "inventory_items";
constexpr const char* kHotbarCollection = "hotbar_items";
constexpr const char* kCombinedCollection = "hotbar_and_inventory_items";
constexpr const char* kArmorCollection = "armor_items";

constexpr int kMinDelayMs = 1;
constexpr int kMaxDelayMs = 1000;

// Time the screen is given to build itself before the first look at it.
constexpr int kOpenSettleMs = 500;
// Time the module stays quiet after the player taps a slot, so it never moves
// a totem while the player is moving one by hand.
constexpr int kTouchQuietMs = 1000;
// How often the same tap may not land before the module stops for this screen.
constexpr int kMaxRepeats = 3;
// How long the status line stays up after the inventory screen is closed.
constexpr int kStatusHoldMs = 8000;

// How far the controller's vtable is scanned for the tap notification, and how
// far before it the slot handlers may sit ("nothing below the slot handlers is
// ever called").
constexpr int kVtableScanLimit = 512;
constexpr int kVtableMinSelectIndex = 12;

// The status lines sit just below AutoArmor's own status line.
constexpr float kStatusFirstLineY = 36.0f;
constexpr float kStatusSecondLineY = 51.0f;

void logLine(int priority, const char* format, ...) {
    std::va_list args;
    va_start(args, format);
    __android_log_vprint(priority, kLogTag, format, args);
    va_end(args);
}

// ClientInstance::getLocalPlayer through the vtable, the same direct call the
// HUD modules and AutoArmor make.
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

// A candidate slot handler is only ever called when it is aligned code inside
// the game library.
bool alignedCodeInGame(const void* address) {
    if (!address) return false;
    if (reinterpret_cast<std::uintptr_t>(address) % 4 != 0) return false;
    return insideGameLibrary(address);
}

void** vtableOf(const void* object) {
    if (!object) return nullptr;
    return *reinterpret_cast<void***>(const_cast<void*>(object));
}

// The C++ class name of a live object, read from the type information the
// compiler puts in front of every vtable ("24CraftingScreenController", with
// the name's length first). A pure read: no game function is called.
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

// What the screen itself reports for one of its collection slots: whether it
// holds something and the identifier of what it holds. A screen that does not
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
// even when it is empty.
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
// is also the screen where a move would mean "put it into the container".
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

} // namespace

AutoTotemModule::AutoTotemModule()
    : Module("AutoTotem",
             "Keeps a Totem of Undying in your offhand while your inventory screen is open.") {}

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

    logLine(ANDROID_LOG_WARN, "AutoTotem: slot reads=%s",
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
    if (json.contains("delay")) m_delayMs = std::clamp(json["delay"].get<int>(), kMinDelayMs, kMaxDelayMs);
    if (json.contains("swapWornTotem")) m_swapWornTotem = json["swapWornTotem"].get<bool>();
    if (json.contains("clearOffhand")) m_clearOffhand = json["clearOffhand"].get<bool>();
    if (json.contains("debugLog")) m_debugLog = json["debugLog"].get<bool>();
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
        if (m_active && (event.controller == m_controller || !event.controller)) endSession();
        return;
    }

    // Another screen opening means the one this session belonged to is gone.
    if (m_active && event.controller != m_controller) endSession();
    if (!enabled || !event.controller) return;

    // The screen is looked at (and judged) on the next step, not here. A
    // storage screen is refused there, before anything is moved.
    beginSession(event.controller, kOpenSettleMs);
}

// A tap inside a screen is the player moving something by hand. The module does
// not call into the game here either - it only notes the time and the slot, and
// stays quiet for a moment afterwards. A tap in the player's own inventory also
// opens a session for builds whose open event does not cover the inventory
// screen; the screen is still verified on the next step, so a tap in the
// inventory grid of a chest screen cannot start a totem move into the chest.
void AutoTotemModule::onSlotSelected(const bedrocktools::events::ContainerSlotSelectedEvent& event) {
    if (m_issuing) return; // the module's own tap, not the player's
    if (!enabled || !event.controller || event.afterSelection) return;
    m_lastTouchAt = Clock::now();
    m_pendingTap.collection = event.collectionName;
    m_pendingTap.index = event.index;

    if (m_active && m_controller == event.controller) return;

    const bool ownCollection = event.collectionName == kInventoryCollection ||
                               event.collectionName == kHotbarCollection ||
                               event.collectionName == kCombinedCollection ||
                               event.collectionName == kArmorCollection ||
                               event.collectionName == "offhand_items";
    if (!ownCollection) return;

    if (m_active) endSession();
    beginSession(event.controller, kTouchQuietMs);
    logLine(ANDROID_LOG_WARN, "AutoTotem: inventory screen taken over from a tap (%s[%d])",
            event.collectionName.c_str(), event.index);
    setStatus("working", "looking at your inventory");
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
    // module acts on, and where the game's slot handlers sit. Everything here
    // is read-only. The screen gets a moment to build itself first.
    if (!m_screenVerified) {
        if (now < m_openSettleUntil) {
            reschedule();
            return;
        }
        if (!verifyInventoryScreen(player)) return;
        reschedule();
        return;
    }

    // A tap the player made teaches the offhand slot when it holds what the
    // offhand holds (a tap reports a collection the screen really binds).
    processPendingTap(player);

    const VisibleState state = readVisibleState(player);

    // A primitive that was issued is judged here, from the game's state only.
    if (m_flight.phase != Phase::None) {
        judgeLastPrimitive(state);
        m_lastState = state;
        reschedule();
        return;
    }

    // The game has to sit still for a whole step before anything is tapped: no
    // tap lands on top of another move, or on top of something the player just
    // did by hand.
    if (!sameState(state, m_lastState)) {
        m_lastState = state;
        debug("AutoTotem: the inventory changed; waiting for it to settle");
        reschedule();
        return;
    }
    m_lastState = state;

    // A totem counts as worn when either read says so: what the player's
    // offhand holds, or what the screen shows in the offhand slot.
    if (state.offhand.filled && isTotemName(state.offhand.name)) {
        const TotemPick freshest = freshestTotem(state);
        const bool swap = m_swapWornTotem && state.offhand.damage > 0 && freshest.found &&
                          freshest.damage < state.offhand.damage;
        if (!swap) {
            setStatus("ready", "totem equipped");
            reschedule();
            return;
        }
        // The worn totem comes out into the inventory first, then the fresher
        // one goes in - the same two-step AutoArmor makes for a worn piece.
        if (now - m_lastTouchAt < std::chrono::milliseconds(kTouchQuietMs)) {
            reschedule();
            return;
        }
        startSwapOut(state, "swapping the worn totem");
        return;
    }
    if (screenOffhandHoldsTotem()) {
        setStatus("ready", "totem equipped");
        reschedule();
        return;
    }

    // The player is moving something by hand: stay quiet for a moment, so the
    // module never fights the player over a slot.
    if (now - m_lastTouchAt < std::chrono::milliseconds(kTouchQuietMs)) {
        if (m_touchBlockedSince == TimePoint{}) m_touchBlockedSince = now;
        // A screen that reports slot selections over and over on its own would
        // otherwise keep the module quiet forever, so the wait is bounded.
        if (now - m_touchBlockedSince <= std::chrono::seconds(3)) {
            setStatus(m_statusState.empty() ? "working" : m_statusState, "waiting for you to stop tapping");
            reschedule();
            return;
        }
        if (!m_touchWarned) {
            m_touchWarned = true;
            logLine(ANDROID_LOG_WARN, "AutoTotem: the screen keeps reporting slot selections; carrying on");
        }
    } else {
        m_touchBlockedSince = TimePoint{};
        m_touchWarned = false;
    }

    if (!state.offhand.filled) {
        // The case that matters: a totem is used up when it saves the player.
        const TotemPick freshest = freshestTotem(state);
        if (!freshest.found) {
            noTotemReport(state);
            reschedule();
            return;
        }

        ScreenSlotAddress address;
        if (!locateTotemInScreen(freshest.slot, state.inventory[freshest.slot].name, address)) {
            debug("AutoTotem: the screen does not show the totem of inventory slot %d", freshest.slot);
            setStatus(m_statusState.empty() ? "working" : m_statusState,
                      freshest.slot < static_cast<int>(kHotbarSlots)
                          ? "hotbar totem: move it into your inventory"
                          : "the screen does not show that totem");
            reschedule();
            return;
        }

        issuePickup(address, false, freshest.slot, state.inventory[freshest.slot].name, Intent::Equip,
                    ScreenSlotAddress{}, -1, state);
        return;
    }

    // Anything else in the offhand - a shield, arrows, a map - is the player's,
    // so it stays and the module reports what is there, unless Clear Offhand is
    // on and moves it into the inventory first.
    if (!m_clearOffhand) {
        setStatus("offhand busy", "the offhand holds " + state.offhand.name);
        reschedule();
        return;
    }
    if (now - m_lastTouchAt < std::chrono::milliseconds(kTouchQuietMs)) {
        reschedule();
        return;
    }
    startSwapOut(state, "clearing the offhand");
}

// Is this screen the player's own inventory (or the crafting table, the same
// class)? A storage screen is refused here, because a move on it would put the
// totem into the container.
bool AutoTotemModule::verifyInventoryScreen(void* player) {
    const std::string className = shortClassName(objectClassName(m_controller));
    const bool classMatch = isInventoryScreenClass(className);
    const bool armorBound = armorCollectionBound(m_controller);
    if (!armorBound && !classMatch) {
        logLine(ANDROID_LOG_WARN, "AutoTotem: screen ignored (class=%s, armor-collection=%s)",
                className.empty() ? "unreadable" : className.c_str(), armorBound ? "bound" : "not-bound");
        setStatus("not the inventory screen",
                  className.empty() ? "this screen is not recognized" : className);
        endSession();
        return false;
    }

    // When a build does not let the module read item identifiers at all,
    // nothing can be told apart, so the module does nothing and says so.
    const VisibleState state = readVisibleState(player);
    int filled = 0;
    int named = 0;
    for (std::size_t index = 0; index < kInventorySlots; ++index) {
        if (!state.inventory[index].filled) continue;
        ++filled;
        if (!state.inventory[index].name.empty()) ++named;
    }
    m_namesUnreadable = filled > 0 && named == 0;
    if (m_namesUnreadable) {
        logLine(ANDROID_LOG_WARN,
                "AutoTotem: this build does not let the module read item identifiers; nothing can be "
                "told apart");
        setStatus("identifiers unreadable", "nothing can be told apart");
        endSession();
        return false;
    }

    if (!resolveSlotHandlers()) return false;

    // The offhand's own screen slot is learned, never assumed. The names builds
    // give that slot are written out when the screen opens, so a build that
    // names it differently is read off the log instead of guessed at.
    std::string candidatesLine;
    for (const auto& candidate : kOffhandCandidates) {
        const bool answers = screenSlotExists(m_controller, candidate.collection, candidate.index);
        const ScreenSlot slot =
                answers ? screenSlot(m_controller, candidate.collection, candidate.index) : ScreenSlot{};
        if (!candidatesLine.empty()) candidatesLine += ", ";
        candidatesLine += std::string(candidate.collection) + "[" + std::to_string(candidate.index) + "]=" +
                          (answers ? (slot.filled ? "answers (" + slot.name + ")" : "answers (empty)")
                                   : std::string("silent"));
        // A worn offhand item found by name teaches the slot.
        if (answers && state.offhand.filled && slot.filled && slot.name == state.offhand.name) {
            learnOffhandSlot("a worn item found by name",
                             ScreenSlotAddress{candidate.collection, candidate.index});
        }
    }
    logLine(ANDROID_LOG_WARN, "AutoTotem: offhand slot candidates on this screen: %s",
            candidatesLine.c_str());

    logLine(ANDROID_LOG_WARN,
            "AutoTotem: inventory screen taken over (class=%s, select-vtable-index=%d, "
            "tap=%s, press=%s)",
            className.empty() ? "unreadable" : className.c_str(), m_selectVtableIndex,
            m_selectAddress ? "resolved" : "missing", m_pressAddress ? "resolved" : "missing");
    setStatus("working", "looking at your inventory");
    return true;
}

// The slot handlers have no signature in the launcher's table, so they are
// found from the one that does: the game's class declares its slot handlers
// together, so the press half is the entry right after the resolved tap
// notification and the take/place family sits a fixed number of entries before
// it. Every entry is checked to be aligned code inside the game library before
// it is ever called.
bool AutoTotemModule::resolveSlotHandlers() {
    m_controllerVtable = vtableOf(m_controller);
    if (!m_controllerVtable) {
        m_stopped = true;
        setStatus("stopped", "the screen cannot be read");
        return false;
    }

    const auto selectAddress = bedrocktools::memory::resolve(
            bedrocktools::memory::SignatureId::ContainerScreenControllerOnContainerSlotSelected);
    int selectIndex = -1;
    if (selectAddress != 0) {
        for (int index = kVtableMinSelectIndex; index < kVtableScanLimit; ++index) {
            if (reinterpret_cast<void*>(selectAddress) == m_controllerVtable[index]) {
                selectIndex = index;
                break;
            }
        }
    }
    if (selectIndex < 0) {
        // The screen's class may override the notification; anchor on the item
        // getter instead, which sits a known number of entries below the tap in
        // both class layouts.
        const auto getItemStackAddress = bedrocktools::memory::resolve(
                bedrocktools::memory::SignatureId::ContainerScreenControllerGetItemStack);
        if (getItemStackAddress == 0) {
            m_stopped = true;
            setStatus("stopped", "the slot handlers cannot be found");
            logLine(ANDROID_LOG_WARN, "AutoTotem: neither the tap nor the item getter resolved");
            return false;
        }
        int itemStackIndex = -1;
        for (int index = 0; index < kVtableScanLimit; ++index) {
            if (reinterpret_cast<void*>(getItemStackAddress) == m_controllerVtable[index]) {
                itemStackIndex = index;
                break;
            }
        }
        for (const int delta : {7, 6, 5}) {
            const int candidate = itemStackIndex + delta;
            if (itemStackIndex < 0 || candidate < kVtableMinSelectIndex || candidate >= kVtableScanLimit) {
                continue;
            }
            m_selectVtableIndex = candidate;
            if (handlerAddress(0) && handlerAddress(1) && handlerAddress(-9) && handlerAddress(-10) &&
                handlerAddress(-11)) {
                selectIndex = candidate;
                break;
            }
            m_selectVtableIndex = -1;
        }
        if (selectIndex < 0) {
            m_stopped = true;
            setStatus("stopped", "the slot handlers cannot be found");
            logLine(ANDROID_LOG_WARN, "AutoTotem: the tap notification is not in this screen's vtable");
            return false;
        }
    }
    m_selectVtableIndex = selectIndex;
    m_selectAddress = handlerAddress(0);
    m_pressAddress = handlerAddress(1);
    if (!m_selectAddress || !m_pressAddress) {
        m_stopped = true;
        setStatus("stopped", "the slot handlers cannot be found");
        logLine(ANDROID_LOG_WARN, "AutoTotem: the tap pair cannot be reached on this screen");
        return false;
    }
    return true;
}

// A tap the player made is learned from here (not inside the tap event, where
// the game's own call is still running): when the tapped slot holds what the
// player's offhand holds, it is the offhand slot of this screen.
void AutoTotemModule::processPendingTap(void* player) {
    if (!m_pendingTap.valid() || !m_controller) {
        m_pendingTap = ScreenSlotAddress{};
        return;
    }
    const ScreenSlotAddress tapped = m_pendingTap;
    m_pendingTap = ScreenSlotAddress{};

    if (m_flight.phase != Phase::None) return;
    const VisibleState state = readVisibleState(player);
    if (!state.offhand.filled) return;

    const ScreenSlot slot = screenSlot(m_controller, tapped.collection, tapped.index);
    if (slot.filled && slot.name == state.offhand.name) {
        learnOffhandSlot("the player's own tap", tapped);
    }
}

void AutoTotemModule::learnOffhandSlot(const char* how, const ScreenSlotAddress& slot) {
    if (!slot.valid()) return;
    if (m_offhandSlotKnown && m_offhandSlot.sameAs(slot)) return;
    m_offhandSlotKnown = true;
    m_offhandSlot = slot;
    logLine(ANDROID_LOG_WARN, "AutoTotem: offhand slot learned from %s: %s[%d]", how,
            slot.collection.c_str(), slot.index);
}

// --- Reading the visible state ------------------------------------------------

bool AutoTotemModule::sameSlot(const SlotRead& a, const SlotRead& b) {
    return a.filled == b.filled && a.name == b.name && a.damage == b.damage && a.count == b.count;
}

bool AutoTotemModule::sameState(const VisibleState& a, const VisibleState& b) {
    if (!a.valid || !b.valid) return false;
    for (std::size_t index = 0; index < kInventorySlots; ++index) {
        if (!sameSlot(a.inventory[index], b.inventory[index])) return false;
    }
    if (!sameSlot(a.offhand, b.offhand)) return false;
    for (std::size_t index = 0; index < kArmorSlots; ++index) {
        if (!sameSlot(a.armor[index], b.armor[index])) return false;
    }
    return true;
}

// What changed between two states, written out ("hotbar[3]: (empty) -> totem x1")
// instead of guessed at.
std::string AutoTotemModule::describeChange(const VisibleState& a, const VisibleState& b) {
    auto label = [](std::size_t index) {
        if (index < kHotbarSlots) return "hotbar[" + std::to_string(index) + "]";
        return "inventory[" + std::to_string(index) + "]";
    };
    auto describe = [](const SlotRead& slot) {
        if (!slot.filled) return std::string("(empty)");
        return slot.name + " x" + std::to_string(slot.count);
    };

    std::string changes;
    auto add = [&](const std::string& place, const SlotRead& before, const SlotRead& after) {
        if (sameSlot(before, after)) return;
        if (changes.size() > 160) {
            if (changes.find("...") == std::string::npos) changes += ", ...";
            return;
        }
        if (!changes.empty()) changes += ", ";
        changes += place + ": " + describe(before) + " -> " + describe(after);
    };

    for (std::size_t index = 0; index < kInventorySlots; ++index) {
        add(label(index), a.inventory[index], b.inventory[index]);
    }
    add("offhand", a.offhand, b.offhand);
    for (std::size_t index = 0; index < kArmorSlots; ++index) {
        add("armor[" + std::to_string(index) + "]", a.armor[index], b.armor[index]);
    }
    return changes.empty() ? std::string("nothing") : changes;
}

bool AutoTotemModule::isTotemName(const std::string& name) {
    return !name.empty() && name.find("totem") != std::string::npos;
}

AutoTotemModule::VisibleState AutoTotemModule::readVisibleState(void* player) const {
    VisibleState state;
    state.valid = true;

    for (int index = 0; index < static_cast<int>(kInventorySlots); ++index) {
        SlotRead& slot = state.inventory[index];
        void* handle = inventoryStack(player, index);
        if (!handle) continue;
        const ItemStack stack(handle);
        if (stack.empty()) continue;
        slot.filled = true;
        slot.name = cheststealer::unqualifiedItemName(stack.rawNameId());
        slot.damage = stack.damage();
        slot.count = stack.count();
    }

    const bedrocktools::huditems::EquipmentStacks equipment =
            bedrocktools::huditems::getEquipmentStacks(player);
    const ItemStack offhand(equipment.offhand);
    if (!offhand.empty()) {
        state.offhand.filled = true;
        state.offhand.name = cheststealer::unqualifiedItemName(offhand.rawNameId());
        state.offhand.damage = offhand.damage();
        state.offhand.count = offhand.count();
    }
    for (std::size_t index = 0; index < kArmorSlots; ++index) {
        const ItemStack piece(equipment.armor[index]);
        if (piece.empty()) continue;
        state.armor[index].filled = true;
        state.armor[index].name = cheststealer::unqualifiedItemName(piece.rawNameId());
        state.armor[index].damage = piece.damage();
        state.armor[index].count = piece.count();
    }
    return state;
}

// The freshest totem the inventory holds (the least damage; of two equally
// fresh ones the earlier one, so the choice is stable).
AutoTotemModule::TotemPick AutoTotemModule::freshestTotem(const VisibleState& state) {
    TotemPick pick;
    for (int index = 0; index < static_cast<int>(kInventorySlots); ++index) {
        const SlotRead& slot = state.inventory[index];
        if (!slot.filled || !isTotemName(slot.name)) continue;
        if (!pick.found || slot.damage < pick.damage) {
            pick.found = true;
            pick.slot = index;
            pick.damage = slot.damage;
        }
    }
    return pick;
}

int AutoTotemModule::firstEmptySlot(const VisibleState& state) {
    for (int index = 0; index < static_cast<int>(kInventorySlots); ++index) {
        if (!state.inventory[index].filled) return index;
    }
    return -1;
}

// Where the screen shows the totem of one player-inventory slot. The screen's
// collections do not necessarily number the slots the way the player's
// inventory container does, so every candidate is read back and accepted only
// when that slot really holds that exact totem.
bool AutoTotemModule::locateTotemInScreen(int stackIndex, const std::string& name,
                                          ScreenSlotAddress& address) const {
    if (stackIndex < 0) return false;

    struct Location {
        const char* collection;
        int index;
    };
    Location candidates[4];
    int candidateCount = 0;

    if (stackIndex < static_cast<int>(kHotbarSlots)) {
        candidates[candidateCount++] = {kInventoryCollection, stackIndex};
        candidates[candidateCount++] = {kHotbarCollection, stackIndex};
        candidates[candidateCount++] = {kCombinedCollection, stackIndex};
        candidates[candidateCount++] = {kCombinedCollection,
                                        stackIndex + static_cast<int>(kInventorySlots - kHotbarSlots)};
    } else {
        candidates[candidateCount++] = {kInventoryCollection, stackIndex};
        candidates[candidateCount++] = {kInventoryCollection, stackIndex - static_cast<int>(kHotbarSlots)};
        candidates[candidateCount++] = {kCombinedCollection, stackIndex};
        candidates[candidateCount++] = {kCombinedCollection, stackIndex - static_cast<int>(kHotbarSlots)};
    }

    for (int choice = 0; choice < candidateCount; ++choice) {
        const Location& candidate = candidates[choice];
        if (candidate.index < 0) continue;
        const ScreenSlot slot = screenSlot(m_controller, candidate.collection, candidate.index);
        if (!slot.filled) continue;
        // Matched on the identifier, searched for the word "totem" the way the
        // Totem Counter matches it, so "totem_of_undying" and namespaced names
        // work too.
        if (!isTotemName(slot.name)) continue;
        if (!name.empty() && !slot.name.empty() && slot.name != name) continue;
        address.collection = candidate.collection;
        address.index = candidate.index;
        return true;
    }
    return false;
}

// Where the screen shows one free player-inventory slot: an item is only ever
// put into a slot the screen has just said is empty.
bool AutoTotemModule::locateEmptyInScreen(int stackIndex, ScreenSlotAddress& address) const {
    if (stackIndex < 0) return false;

    struct Location {
        const char* collection;
        int index;
    };
    Location candidates[4];
    int candidateCount = 0;

    if (stackIndex < static_cast<int>(kHotbarSlots)) {
        candidates[candidateCount++] = {kInventoryCollection, stackIndex};
        candidates[candidateCount++] = {kHotbarCollection, stackIndex};
        candidates[candidateCount++] = {kCombinedCollection, stackIndex};
        candidates[candidateCount++] = {kCombinedCollection,
                                        stackIndex + static_cast<int>(kInventorySlots - kHotbarSlots)};
    } else {
        candidates[candidateCount++] = {kInventoryCollection, stackIndex};
        candidates[candidateCount++] = {kInventoryCollection, stackIndex - static_cast<int>(kHotbarSlots)};
        candidates[candidateCount++] = {kCombinedCollection, stackIndex};
        candidates[candidateCount++] = {kCombinedCollection, stackIndex - static_cast<int>(kHotbarSlots)};
    }

    for (int choice = 0; choice < candidateCount; ++choice) {
        const Location& candidate = candidates[choice];
        if (candidate.index < 0) continue;
        if (!screenSlotExists(m_controller, candidate.collection, candidate.index)) continue;
        if (screenSlot(m_controller, candidate.collection, candidate.index).filled) continue;
        address.collection = candidate.collection;
        address.index = candidate.index;
        return true;
    }
    return false;
}

// What the screen shows in the offhand slot (when it is already learned).
bool AutoTotemModule::screenOffhandHoldsTotem() const {
    if (!m_offhandSlotKnown || !m_controller) return false;
    const ScreenSlot slot = screenSlot(m_controller, m_offhandSlot.collection, m_offhandSlot.index);
    return slot.filled && isTotemName(slot.name);
}

// --- The candidates -----------------------------------------------------------

int AutoTotemModule::offhandCandidateCount() const {
    int count = m_offhandSlotKnown ? 1 : 0;
    for (const auto& candidate : kOffhandCandidates) {
        if (m_offhandSlotKnown && m_offhandSlot.collection == candidate.collection &&
            m_offhandSlot.index == candidate.index) {
            continue;
        }
        ++count;
    }
    return count;
}

AutoTotemModule::ScreenSlotAddress AutoTotemModule::offhandCandidate(int candidate) const {
    int position = 0;
    if (m_offhandSlotKnown) {
        if (candidate == position) return m_offhandSlot;
        ++position;
    }
    for (const auto& base : kOffhandCandidates) {
        if (m_offhandSlotKnown && m_offhandSlot.collection == base.collection &&
            m_offhandSlot.index == base.index) {
            continue;
        }
        if (candidate == position) return ScreenSlotAddress{base.collection, base.index};
        ++position;
    }
    return ScreenSlotAddress{};
}

int AutoTotemModule::putDownCandidateCount() const {
    int count = m_workingPutDownKnown ? 1 : 0;
    for (const auto& candidate : kPutDownCandidates) {
        if (m_workingPutDownKnown && candidate.vtableOffset == m_workingPutDown.vtableOffset &&
            candidate.allItems == m_workingPutDown.allItems &&
            candidate.placeShaped == m_workingPutDown.placeShaped) {
            continue;
        }
        ++count;
    }
    return count;
}

AutoTotemModule::PutDownHandler AutoTotemModule::putDownCandidate(int candidate) const {
    int position = 0;
    if (m_workingPutDownKnown) {
        if (candidate == position) return m_workingPutDown;
        ++position;
    }
    for (const auto& base : kPutDownCandidates) {
        if (m_workingPutDownKnown && base.vtableOffset == m_workingPutDown.vtableOffset &&
            base.allItems == m_workingPutDown.allItems &&
            base.placeShaped == m_workingPutDown.placeShaped) {
            continue;
        }
        if (candidate == position) return base;
        ++position;
    }
    return PutDownHandler{};
}

void* AutoTotemModule::handlerAddress(int vtableOffset) const {
    if (!m_controllerVtable || m_selectVtableIndex < 0) return nullptr;
    const int entry = m_selectVtableIndex + vtableOffset;
    if (entry < 0 || entry >= kVtableScanLimit) return nullptr;
    void* address = m_controllerVtable[entry];
    return alignedCodeInGame(address) ? address : nullptr;
}

// --- Moving an item -----------------------------------------------------------

// A tap is the select half, then the press half. The select half is the
// notification the launcher already hooks, so the module's own call runs
// through the hook and must not be taken for the player's tap; the guard in
// onSlotSelected takes care of that. With an empty cursor the pair takes the
// slot's item up, and with the cursor holding the item it puts it down.
bool AutoTotemModule::issueTapPair(const ScreenSlotAddress& slot) {
    if (!slot.valid() || !m_controller || !m_selectAddress || !m_pressAddress) return false;
    using HalfFn = std::uint32_t (*)(void*, const std::string*, int);
    m_issuing = true;
    try {
        reinterpret_cast<HalfFn>(m_selectAddress)(m_controller, &slot.collection, slot.index);
        reinterpret_cast<HalfFn>(m_pressAddress)(m_controller, &slot.collection, slot.index);
    } catch (...) {
        m_issuing = false;
        return false;
    }
    m_issuing = false;
    return true;
}

// Takes the item of one slot up, to put it down on a later step.
void AutoTotemModule::issuePickup(const ScreenSlotAddress& source, bool sourceIsOffhand,
                                  int sourceInventorySlot, const std::string& itemName, Intent intent,
                                  const ScreenSlotAddress& swapDest, int swapDestInventorySlot,
                                  const VisibleState& before) {
    if (!issueTapPair(source)) {
        m_stopped = true;
        setStatus("stopped", "the tap call failed");
        logLine(ANDROID_LOG_WARN, "AutoTotem: the tap pair cannot be issued on %s[%d]",
                source.collection.c_str(), source.index);
        return;
    }

    m_flight = InFlight{};
    m_flight.phase = Phase::AwaitPickup;
    m_flight.intent = intent;
    m_flight.source = source;
    m_flight.sourceIsOffhand = sourceIsOffhand;
    m_flight.sourceInventorySlot = sourceInventorySlot;
    m_flight.itemName = itemName;
    m_flight.swapDest = swapDest;
    m_flight.swapDestInventorySlot = swapDestInventorySlot;
    m_flight.before = before;
    debug("AutoTotem: tapping %s[%d]%s", source.collection.c_str(), source.index,
          itemName.empty() ? "" : (" (" + itemName + ")").c_str());
    setStatus("working", intent == Intent::Equip ? "picking the totem up" : "moving the offhand item out");
    reschedule();
}

// Runs the game's take/place call on one slot: it takes the slot's item when
// the screen's cursor is empty and puts the cursor's item into the slot when it
// is not, with the button's own all-items argument (called with anything else
// the handler is told a button it did not expect and puts nothing down).
bool AutoTotemModule::issuePutDown(const ScreenSlotAddress& dest, const PutDownHandler& handler,
                                   const VisibleState& before) {
    void* address = handlerAddress(handler.vtableOffset);
    if (!address || !dest.valid() || !m_controller) return false;
    try {
        if (handler.placeShaped) {
            using PlaceFn = void (*)(void*, const std::string*, int);
            reinterpret_cast<PlaceFn>(address)(m_controller, &dest.collection, dest.index);
        } else {
            using TakePlaceFn = int (*)(void*, const std::string*, int, bool);
            reinterpret_cast<TakePlaceFn>(address)(m_controller, &dest.collection, dest.index,
                                                   handler.allItems);
        }
    } catch (...) {
        return false;
    }
    m_flight.phase = Phase::AwaitPlace;
    m_flight.dest = dest;
    m_flight.currentHandler = handler;
    m_flight.before = before;
    m_flight.waited = false;
    debug("AutoTotem: put-down vtable[%+d] on %s[%d]", handler.vtableOffset, dest.collection.c_str(),
          dest.index);
    return true;
}

// The next (offhand slot, put-down handler) pair. An item is only ever put into
// a slot the screen has just said is empty or holds the same item, a slot
// handler is never called with a collection this screen does not bind, and an
// attempt that does nothing moves on to the next handler or candidate slot.
void AutoTotemModule::advancePutDown(const VisibleState& state) {
    const int destCount = offhandCandidateCount();
    while (m_flight.destCandidate < destCount) {
        const ScreenSlotAddress dest = offhandCandidate(m_flight.destCandidate);
        // A slot handler is never called with a collection this screen does not
        // bind, and an item is only ever put into a slot the screen has just
        // said is empty or holds the same item.
        if (dest.valid() && screenSlotExists(m_controller, dest.collection, dest.index)) {
            const ScreenSlot slot = screenSlot(m_controller, dest.collection, dest.index);
            if (!slot.filled || slot.name == m_flight.itemName) {
                while (m_flight.handlerCandidate < putDownCandidateCount()) {
                    const PutDownHandler handler = putDownCandidate(m_flight.handlerCandidate);
                    ++m_flight.handlerCandidate;
                    if (issuePutDown(dest, handler, state)) {
                        setStatus("working", "equipping the totem");
                        reschedule();
                        return;
                    }
                }
            }
        }
        ++m_flight.destCandidate;
        m_flight.handlerCandidate = 0;
    }

    // No destination took the item: tap the source slot again, which puts the
    // item back, then say so.
    issuePutBack(state);
}

// The same for a swap-out: one fixed free slot, the handlers in turn.
void AutoTotemModule::advanceSwapPutDown(const VisibleState& state) {
    while (m_flight.handlerCandidate < putDownCandidateCount()) {
        const PutDownHandler handler = putDownCandidate(m_flight.handlerCandidate);
        ++m_flight.handlerCandidate;
        if (issuePutDown(m_flight.swapDest, handler, state)) {
            setStatus("working", "putting the item down");
            reschedule();
            return;
        }
    }
    issuePutBack(state);
}

void AutoTotemModule::issuePutBack(const VisibleState& state) {
    if (!issueTapPair(m_flight.source)) {
        m_stopped = true;
        setStatus("stopped", "the item is on the screen's cursor");
        logLine(ANDROID_LOG_WARN,
                "AutoTotem: no destination took the item and the put-back tap failed - the item is on "
                "the screen's cursor");
        return;
    }
    m_flight.phase = Phase::AwaitPutBack;
    m_flight.before = state;
    m_flight.waited = false;
    debug("AutoTotem: tapping %s[%d] again to put the item back", m_flight.source.collection.c_str(),
          m_flight.source.index);
    setStatus("working", "putting the item back");
    reschedule();
}

// The offhand's item comes out into a free inventory slot first (a worn totem,
// or Clear Offhand), so the totem can go in afterwards.
void AutoTotemModule::startSwapOut(const VisibleState& state, const char* action) {
    if (!m_offhandSlotKnown) {
        setStatus("offhand busy", "the offhand slot is not known on this screen");
        reschedule();
        return;
    }
    // The offhand's own slot must hold what the player's offhand read says,
    // or the pick-up would take something else.
    const ScreenSlot onOffhand = screenSlot(m_controller, m_offhandSlot.collection, m_offhandSlot.index);
    if (!onOffhand.filled || onOffhand.name != state.offhand.name) {
        setStatus("offhand busy", "the screen does not show the offhand item");
        reschedule();
        return;
    }

    const int emptySlot = firstEmptySlot(state);
    if (emptySlot == -1) {
        setStatus("offhand busy", "inventory full: cannot move the item out");
        reschedule();
        return;
    }
    ScreenSlotAddress emptyAddress;
    if (!locateEmptyInScreen(emptySlot, emptyAddress)) {
        setStatus("offhand busy", "the screen does not show a free slot");
        reschedule();
        return;
    }

    issuePickup(m_offhandSlot, true, -1, state.offhand.name, Intent::SwapOut, emptyAddress, emptySlot,
                state);
    if (m_flight.phase == Phase::AwaitPickup) setStatus("working", action);
}

// --- Judging a primitive ------------------------------------------------------

void AutoTotemModule::judgeLastPrimitive(const VisibleState& state) {
    switch (m_flight.phase) {
        case Phase::AwaitPickup:
            judgePickup(state);
            break;
        case Phase::AwaitPlace:
            judgePlace(state);
            break;
        case Phase::AwaitPutBack:
            judgePutBack(state);
            break;
        case Phase::None:
            break;
    }
}

// A pick-up must have emptied exactly its own slot and changed nothing else.
void AutoTotemModule::judgePickup(const VisibleState& state) {
    const VisibleState& before = m_flight.before;

    bool sourceCleared = false;
    std::size_t changedOthers = 0;
    auto note = [&](bool changed) {
        if (changed) ++changedOthers;
    };

    for (std::size_t index = 0; index < kInventorySlots; ++index) {
        const bool changed = !sameSlot(before.inventory[index], state.inventory[index]);
        if (!changed) continue;
        if (!m_flight.sourceIsOffhand && static_cast<int>(index) == m_flight.sourceInventorySlot &&
            !state.inventory[index].filled) {
            sourceCleared = true;
        } else {
            ++changedOthers;
        }
    }
    const bool offhandChanged = !sameSlot(before.offhand, state.offhand);
    if (offhandChanged) {
        if (m_flight.sourceIsOffhand && !state.offhand.filled) {
            sourceCleared = true;
        } else {
            ++changedOthers;
        }
    }
    for (std::size_t index = 0; index < kArmorSlots; ++index) {
        note(!sameSlot(before.armor[index], state.armor[index]));
    }

    if (sourceCleared && changedOthers == 0) {
        // The item is on the screen's cursor now; nothing is ever put down
        // before it has actually been picked up.
        debug("AutoTotem: the item was picked up");
        m_flight.before = state;
        m_flight.waited = false;
        m_flight.repeats = 0;
        if (m_flight.intent == Intent::Equip) {
            advancePutDown(state);
        } else {
            m_flight.handlerCandidate = 0;
            advanceSwapPutDown(state);
        }
        return;
    }

    if (changedOthers > 0) {
        // Anything else stops the sequence with the change written out rather
        // than guessing.
        m_stopped = true;
        setStatus("stopped", sourceCleared ? "the inventory changed unexpectedly"
                                           : "the inventory changed; the item may be on the cursor");
        logLine(ANDROID_LOG_WARN, "AutoTotem: the pick-up on %s[%d] changed more than its own slot: %s",
                m_flight.source.collection.c_str(), m_flight.source.index,
                describeChange(before, state).c_str());
        return;
    }

    // Nothing changed. Give the game one extra step before the verdict is
    // acted on, then retry the tap a few times.
    if (!m_flight.waited) {
        m_flight.waited = true;
        debug("AutoTotem: the pick-up did not land yet");
        reschedule();
        return;
    }
    if (++m_flight.repeats >= kMaxRepeats) {
        m_stopped = true;
        setStatus("stopped", "the game does not take the item up");
        logLine(ANDROID_LOG_WARN, "AutoTotem: giving up - the tap on %s[%d] takes nothing up",
                m_flight.source.collection.c_str(), m_flight.source.index);
        return;
    }
    m_flight.waited = false;
    m_flight.before = state;
    debug("AutoTotem: tapping %s[%d] again (time %d)", m_flight.source.collection.c_str(),
          m_flight.source.index, m_flight.repeats + 1);
    if (!issueTapPair(m_flight.source)) {
        m_stopped = true;
        setStatus("stopped", "the tap call failed");
    }
}

// A put-down must have put the item exactly where it belongs. A totem counts as
// worn when either read says so: what the player's offhand holds, or what the
// screen shows in the slot the totem was put into - the screen is where a
// placement shows up first, so a build whose offhand read lags a step behind
// cannot turn a totem that went in into one that "did not move".
void AutoTotemModule::judgePlace(const VisibleState& state) {
    const VisibleState& before = m_flight.before;
    const bool intoOffhand = m_flight.intent == Intent::Equip;

    bool landed = false;
    if (intoOffhand) {
        landed = (state.offhand.filled && state.offhand.name == m_flight.itemName);
        if (!landed && m_flight.dest.valid()) {
            const ScreenSlot slot = screenSlot(m_controller, m_flight.dest.collection, m_flight.dest.index);
            landed = slot.filled && slot.name == m_flight.itemName;
        }
    } else {
        const int slot = m_flight.swapDestInventorySlot;
        landed = slot >= 0 && state.inventory[slot].filled &&
                 state.inventory[slot].name == m_flight.itemName;
        if (!landed && m_flight.swapDest.valid()) {
            const ScreenSlot onScreen = screenSlot(m_controller, m_flight.swapDest.collection,
                                                   m_flight.swapDest.index);
            landed = onScreen.filled && onScreen.name == m_flight.itemName;
        }
    }

    // Did anything change besides the destination?
    std::size_t changedOthers = 0;
    for (std::size_t index = 0; index < kInventorySlots; ++index) {
        if (sameSlot(before.inventory[index], state.inventory[index])) continue;
        if (!intoOffhand && static_cast<int>(index) == m_flight.swapDestInventorySlot) continue;
        ++changedOthers;
    }
    const bool offhandChanged = !sameSlot(before.offhand, state.offhand);
    if (offhandChanged && !intoOffhand) ++changedOthers;
    for (std::size_t index = 0; index < kArmorSlots; ++index) {
        if (!sameSlot(before.armor[index], state.armor[index])) ++changedOthers;
    }

    if (landed && changedOthers == 0) {
        // The call that worked is remembered for the rest of the session, with
        // the argument it worked with.
        m_workingPutDownKnown = true;
        m_workingPutDown = m_flight.currentHandler;
        if (intoOffhand) learnOffhandSlot("a successful put-down", m_flight.dest);
        m_flight = InFlight{};
        if (intoOffhand) {
            debug("AutoTotem: the totem landed in the offhand");
            setStatus("ready", "totem equipped");
            logLine(ANDROID_LOG_WARN,
                    "AutoTotem: totem equipped (put-down vtable[%+d], all-items=%s, offhand=%s[%d])",
                    m_workingPutDown.vtableOffset, m_workingPutDown.allItems ? "yes" : "no",
                    m_offhandSlot.collection.c_str(), m_offhandSlot.index);
        } else {
            debug("AutoTotem: the offhand item was moved out");
            setStatus("working", "the offhand is clear");
        }
        return;
    }

    if (changedOthers > 0) {
        m_stopped = true;
        setStatus("stopped", "the item went somewhere else");
        logLine(ANDROID_LOG_WARN, "AutoTotem: the put-down on %s[%d] changed more than it should: %s",
                m_flight.dest.collection.c_str(), m_flight.dest.index,
                describeChange(before, state).c_str());
        return;
    }

    // Nothing changed: give the game one extra step, then move on to the next
    // handler or candidate slot.
    if (!m_flight.waited) {
        m_flight.waited = true;
        debug("AutoTotem: the put-down did not land yet");
        reschedule();
        return;
    }
    m_flight.waited = false;
    if (intoOffhand) {
        advancePutDown(state);
    } else {
        advanceSwapPutDown(state);
    }
}

// The put-back must have returned the item to its own slot.
void AutoTotemModule::judgePutBack(const VisibleState& state) {
    const VisibleState& before = m_flight.before;

    bool sourceRefilled = false;
    std::size_t changedOthers = 0;
    for (std::size_t index = 0; index < kInventorySlots; ++index) {
        if (sameSlot(before.inventory[index], state.inventory[index])) continue;
        if (!m_flight.sourceIsOffhand && static_cast<int>(index) == m_flight.sourceInventorySlot &&
            state.inventory[index].filled) {
            sourceRefilled = true;
        } else {
            ++changedOthers;
        }
    }
    if (!sameSlot(before.offhand, state.offhand)) {
        if (m_flight.sourceIsOffhand && state.offhand.filled) {
            sourceRefilled = true;
        } else {
            ++changedOthers;
        }
    }
    for (std::size_t index = 0; index < kArmorSlots; ++index) {
        if (!sameSlot(before.armor[index], state.armor[index])) ++changedOthers;
    }

    if (sourceRefilled && changedOthers == 0) {
        logLine(ANDROID_LOG_WARN, "AutoTotem: no destination took the item; it was put back");
        m_stopped = true;
        setStatus("stopped",
                  m_flight.intent == Intent::Equip ? "no offhand slot took the totem"
                                                   : "no free slot took the item");
        m_flight = InFlight{};
        return;
    }

    if (changedOthers > 0) {
        m_stopped = true;
        setStatus("stopped", "the item is on the screen's cursor");
        logLine(ANDROID_LOG_WARN, "AutoTotem: the put-back changed more than it should: %s",
                describeChange(before, state).c_str());
        return;
    }

    if (!m_flight.waited) {
        m_flight.waited = true;
        reschedule();
        return;
    }
    m_stopped = true;
    setStatus("stopped", "the item is on the screen's cursor");
    logLine(ANDROID_LOG_WARN,
            "AutoTotem: giving up - the item could not be put back and is on the screen's cursor");
}

// What the inventory holds, in one line, so a "no totem" report draws what the
// module can see instead of leaving the player to guess.
void AutoTotemModule::noTotemReport(const VisibleState& state) {
    if (m_digestLogged) {
        setStatus("no totem", "no totem found in inventory");
        return;
    }
    m_digestLogged = true;

    std::string seen;
    for (std::size_t index = 0; index < kInventorySlots && seen.size() < 60; ++index) {
        if (!state.inventory[index].filled) continue;
        if (!seen.empty()) seen += ", ";
        seen += state.inventory[index].name.empty() ? std::string("(no identifier)")
                                                    : state.inventory[index].name;
    }
    setStatus("no totem", seen.empty() ? "no totem found in inventory" : "sees: " + seen);
    logLine(ANDROID_LOG_WARN, "AutoTotem: no totem found in inventory%s",
            seen.empty() ? "" : ("; sees: " + seen).c_str());
}

// --- Session -------------------------------------------------------------------

void AutoTotemModule::beginSession(void* controller, int settleMs) {
    m_controller = controller;
    m_active = true;
    m_stopped = false;
    m_screenVerified = false;
    m_namesUnreadable = false;
    m_digestLogged = false;
    m_controllerVtable = nullptr;
    m_selectVtableIndex = -1;
    m_selectAddress = nullptr;
    m_pressAddress = nullptr;
    m_offhandSlot = ScreenSlotAddress{};
    m_offhandSlotKnown = false;
    m_workingPutDown = PutDownHandler{};
    m_workingPutDownKnown = false;
    m_lastState = VisibleState{};
    m_flight = InFlight{};
    m_touchBlockedSince = TimePoint{};
    m_touchWarned = false;
    m_openSettleUntil = Clock::now() + std::chrono::milliseconds(settleMs);
    reschedule();
}

void AutoTotemModule::endSession() {
    m_active = false;
    m_stopped = false;
    m_screenVerified = false;
    m_controller = nullptr;
    m_controllerVtable = nullptr;
    m_selectVtableIndex = -1;
    m_selectAddress = nullptr;
    m_pressAddress = nullptr;
    m_offhandSlot = ScreenSlotAddress{};
    m_offhandSlotKnown = false;
    m_workingPutDown = PutDownHandler{};
    m_workingPutDownKnown = false;
    m_lastState = VisibleState{};
    m_flight = InFlight{};
    m_pendingTap = ScreenSlotAddress{};
    m_touchBlockedSince = TimePoint{};
    m_touchWarned = false;
    m_statusUntil = Clock::now() + std::chrono::milliseconds(kStatusHoldMs);
}

void AutoTotemModule::reschedule() {
    m_nextStepAt = Clock::now() + std::chrono::milliseconds(clampedDelayMs());
}

void AutoTotemModule::setStatus(const std::string& state, const std::string& action) {
    m_statusState = state;
    m_statusAction = action;
    m_statusUntil = Clock::now() + std::chrono::milliseconds(kStatusHoldMs);
    m_statusSubmitted = false;
}

// Two lines of text under the mod menu's overlay, just below AutoArmor's own
// status line: the state of the module and the last thing it did or could not
// do. It is the on-screen half of the log, so a build where the module does
// nothing says why without a logcat reader.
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

    add("AutoTotem: " + m_statusState, 0xFFFFD24Du, kStatusFirstLineY);
    if (!m_statusAction.empty()) add(m_statusAction, 0xFFFFFFFFu, kStatusSecondLineY);

    pl::modmenu::submitDrawCommands(moduleId,
                                    std::span<const pl::modmenu::DrawCommand>(commands.data(), count));
    m_statusSubmitted = true;
}
