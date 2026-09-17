#include "autoarmor.hpp"

#include "core/GameHooks.hpp"
#include "modules/hud/huditems.hpp"

#include <bedrocktools/events/EventBus.hpp>
#include <bedrocktools/sdk/Offsets.hpp>
#include <bedrocktools/sdk/client/ContainerScreenController.hpp>
#include <pl/memory/Vtable.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <string>

namespace {

using Clock = std::chrono::steady_clock;

namespace off = bedrocktools::sdk::offsets;

using bedrocktools::sdk::ContainerScreenController;
using bedrocktools::sdk::ItemStack;

constexpr int kMinDelayMs = 1;
constexpr int kMaxDelayMs = 1000;

// The player's inventory container holds 36 stacks: the nine hotbar slots first,
// the 27-slot grid behind them.
constexpr std::size_t kInventorySlots = 36;
constexpr std::size_t kHotbarSlots = 9;

// The collections the player's side of a container screen is bound as. The index
// inside a collection is a slot of that collection and not of the 36-stack
// container: the grid follows the hotbar.
constexpr const char* kHotbarCollection = "hotbar_items";
constexpr const char* kInventoryCollection = "inventory_items";

// The worn armor slots. The armor collection lists the four pieces in the same
// order as ArmorSlot (helmet, chestplate, leggings, boots).
constexpr const char* kArmorCollection = "armor_items";

// The screen that shows the armor slots next to the inventory: the player's own
// inventory screen, which the game builds from CraftingScreenController (the
// crafting table screen is the same class and the same container model, so it
// binds the armor slots as well). No storage screen binds them, and no storage
// screen may be acted on: a quick-move from the player's side there means "put
// it into the container".
constexpr const char* kInventoryScreenType = "24CraftingScreenController";
constexpr const char* kMinecraftLibrary = "libminecraftpe.so";

// The ContainerScreenController vtable slots of `tick()` and `onOpen()`. The
// destructor takes the first one or two entries, which does not matter here: a
// value is only ever compared against the one resolved for the very same slot of
// the very same class, so both layouts line up.
constexpr std::size_t kTickSlot = 2;
constexpr std::size_t kOnOpenSlot = 3;

// How often the same move may be the best one again with the armor slot it was
// meant to change unchanged before the module stops for this screen. Four looks
// at the default delay is about a second - more than one server round trip - and
// a move that works is seen the next time the armor is read.
constexpr int kMaxRepeats = 4;

// A set is four pieces and a full upgrade is at most two moves each; a few more
// are normal (the player drops something better in while the screen is open).
// Everything beyond this is a loop the module ends.
constexpr int kMaxSwapsPerScreen = 16;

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

// One quick-move through the screen controller.
//
// The game looks a collection up with a throwing map access, so a name the
// screen does not bind would take the game down. Every collection used here is
// bound by the inventory screen this module acts on, and the guard is the last
// resort for a game version that binds something else: the move counts as "did
// not land", which stops the module for that screen instead of the game.
bool quickMove(const ContainerScreenController& controller, const std::string& collection, int index) {
    try {
        return controller.autoPlace(collection, index);
    } catch (...) {
        return false;
    }
}

// The two functions the player's inventory screen puts into kTickSlot and
// kOnOpenSlot, resolved once: the lookup walks the library's read-only data, and
// a screen open should not pay for that. Zero means the class was not found in
// this build, and the screen is then not recognized at all.
const std::array<std::uintptr_t, 2>& inventoryScreenSlots() {
    static const std::array<std::uintptr_t, 2> slots = [] {
        return std::array<std::uintptr_t, 2>{
            pl::memory::resolveVtableFunction(kInventoryScreenType, kTickSlot, kMinecraftLibrary),
            pl::memory::resolveVtableFunction(kInventoryScreenType, kOnOpenSlot, kMinecraftLibrary),
        };
    }();
    return slots;
}

// Is the open container screen the player's own inventory screen?
//
// The class is recognized by the two ContainerScreenController functions it
// overrides - the chest, barrel and other storage screens inherit both - which
// answers the only question this module has: does a quick-move of a wearable
// item go into an armor slot, or into the container that was opened?
//
// A screen whose class cannot be resolved, and one that is merely a subclass of
// something else, is not acted on: the module fails closed, so an unknown screen
// is never handed a piece of armor that was meant to be equipped.
bool isInventoryScreen(void* controller) {
    if (!controller) return false;
    auto** vtable = *reinterpret_cast<void***>(controller);
    if (!vtable) return false;

    const std::array<std::uintptr_t, 2>& expected = inventoryScreenSlots();
    bool known = false;
    if (expected[0] != 0) {
        if (reinterpret_cast<std::uintptr_t>(vtable[kTickSlot]) != expected[0]) return false;
        known = true;
    }
    if (expected[1] != 0) {
        if (reinterpret_cast<std::uintptr_t>(vtable[kOnOpenSlot]) != expected[1]) return false;
        known = true;
    }
    return known;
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
    if (json.contains("delay")) {
        delay = std::clamp(json["delay"].get<int>(), kMinDelayMs, kMaxDelayMs);
    }
    if (json.contains("includeHotbar")) includeHotbar = json["includeHotbar"].get<bool>();
    if (json.contains("swapWorn")) swapWorn = json["swapWorn"].get<bool>();
    if (json.contains("keepElytra")) keepElytra = json["keepElytra"].get<bool>();

    if (delay != m_delayMs || includeHotbar != m_includeHotbar ||
        swapWorn != m_swapWorn || keepElytra != m_keepElytra) {
        // A move that was issued is judged against the settings it was issued
        // with, so the guard starts over instead of mixing two selections.
        resetProgressGuard();
    }
    m_delayMs = delay;
    m_includeHotbar = includeHotbar;
    m_swapWorn = swapWorn;
    m_keepElytra = keepElytra;
}

void AutoArmorModule::saveConfig(nlohmann::json& json) {
    Module::saveConfig(json);
    json["delay"] = clampedDelayMs();
    json["includeHotbar"] = m_includeHotbar;
    json["swapWorn"] = m_swapWorn;
    json["keepElytra"] = m_keepElytra;
}

int AutoArmorModule::clampedDelayMs() const {
    return std::clamp(m_delayMs, kMinDelayMs, kMaxDelayMs);
}

void AutoArmorModule::onScreenState(const bedrocktools::events::ScreenStateEvent& event) {
    using namespace bedrocktools::events;
    if (event.screen != ScreenKind::Container) return;

    if (event.phase == ScreenPhase::Closed) {
        // Ignore a screen that is not ours; its own close event ends nothing.
        if (m_active && (event.controller == m_controller || !event.controller)) endSession();
        return;
    }

    if (!enabled || !event.controller) return;
    if (!ContainerScreenController::available()) return;

    // Bind to the screen that was opened. A screen that is not the inventory one
    // is bound as well, so the module stays quiet on it instead of acting on a
    // controller that is already gone.
    m_controller = event.controller;
    m_active = true;
    m_inventoryScreen = isInventoryScreen(event.controller);
    m_stopped = false;
    m_swaps = 0;
    resetProgressGuard();
    m_nextStepAt = Clock::now();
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
        m_nextStepAt = Clock::now() + std::chrono::milliseconds(clampedDelayMs());
        return;
    }

    const WornArmor worn = readWornArmor(player);

    Candidate candidate;
    const bool hasCandidate = findCandidate(player, worn, candidate);

    // Judge the move that was issued before, by looking at the armor slot it was
    // meant to change: taken off (the slot is empty now) or replaced (the slot
    // holds the new piece). A move that landed resets the guard by itself; only
    // the same move being the best one again with nothing changed means it did
    // not land.
    if (m_hasIssued) {
        const std::size_t slotIndex = cheststealer::armorIndex(m_issuedSlot);
        const bool landed = worn.occupied[slotIndex] != m_issuedWornPresent ||
                            worn.scored.known[slotIndex] != m_issuedWornKnown ||
                            (worn.scored.known[slotIndex] &&
                             !(worn.scored.score[slotIndex] == m_issuedWornScore));
        const bool sameMove = hasCandidate &&
                              candidate.kind == m_issuedKind &&
                              candidate.slot == m_issuedSlot &&
                              candidate.collection == m_issuedCollection &&
                              candidate.index == m_issuedIndex;
        if (landed) {
            m_issuedRepeats = 0;
        } else if (sameMove) {
            if (++m_issuedRepeats >= kMaxRepeats) {
                // Auto-placing this piece does not change the armor slot on this
                // screen or build, so give the screen up instead of moving the
                // same stack again and again. Reopening the inventory screen
                // starts over.
                m_stopped = true;
                return;
            }
        } else {
            m_issuedRepeats = 0;
        }
    }

    if (!hasCandidate) {
        // Everything the player carries and can wear is already worn, or what is
        // worn is not something the module replaces. Look again after the delay,
        // so a piece that arrives while the screen is open - a container module
        // just filled the inventory, the player moved a stack - is equipped too.
        m_nextStepAt = Clock::now() + std::chrono::milliseconds(clampedDelayMs());
        return;
    }

    const ContainerScreenController controller(m_controller);
    if (!quickMove(controller, candidate.collection, candidate.index)) {
        // The quick-move is not resolvable in this build: stop instead of
        // spinning on the same piece.
        m_stopped = true;
        return;
    }

    const std::size_t slotIndex = cheststealer::armorIndex(candidate.slot);
    m_hasIssued = true;
    m_issuedKind = candidate.kind;
    m_issuedSlot = candidate.slot;
    m_issuedCollection = candidate.collection;
    m_issuedIndex = candidate.index;
    m_issuedWornPresent = worn.occupied[slotIndex];
    m_issuedWornKnown = worn.scored.known[slotIndex];
    m_issuedWornScore = worn.scored.score[slotIndex];
    if (++m_swaps >= kMaxSwapsPerScreen) m_stopped = true;

    m_nextStepAt = Clock::now() + std::chrono::milliseconds(clampedDelayMs());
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

// The strongest piece the inventory holds that is worth putting on: the piece of
// the four slots that beats the piece worn in the same slot (a slot with nothing
// or with something unmeasurable in it counts as weaker than anything).
//
// The scan only reads, and it stops at the first index past the 36 stacks of the
// inventory container, so a container that reports more slots than the player
// has cannot be walked into.
bool AutoArmorModule::findCandidate(void* player,
                                    const WornArmor& worn,
                                    Candidate& candidate) const {
    const bedrocktools::huditems::ContainerSlots inventory =
        bedrocktools::huditems::playerInventory(player);
    if (!inventory) return false;

    // A worn piece that comes off needs a free stack in the inventory to land
    // on: armor does not stack, so without one the game would refuse the move.
    // The piece that is being equipped still occupies its own slot at that
    // point, which is why the inventory is looked at here.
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
        Candidate::Kind kind = Candidate::Kind::Equip;
        if (worn.occupied[slotIndex]) {
            // The slot is not free, so the piece that is in it has to come off
            // first - but only when the module can measure it and knows the new
            // piece is better (or when it is an elytra the player asked to
            // replace). A carved pumpkin or an addon item that does not look
            // like armor stays where the player put it.
            const bool measured = worn.scored.known[slotIndex];
            const bool elytra = slot == cheststealer::ArmorSlot::Chestplate && worn.elytra;
            if ((!measured && !elytra) || !m_swapWorn || !hasFreeSlot) continue;
            kind = Candidate::Kind::Unequip;
        }

        // A piece that goes on without anything coming off first is preferred -
        // it is a single move and it never leaves the player without a piece -
        // and within one kind the stronger piece wins.
        const bool better = !found ||
                            (candidate.kind == Candidate::Kind::Unequip && kind == Candidate::Kind::Equip) ||
                            (kind == candidate.kind && score.betterThan(candidate.score));
        if (!better) continue;

        candidate.kind = kind;
        candidate.slot = slot;
        candidate.score = score;
        if (kind == Candidate::Kind::Unequip) {
            // The armor collection lists the four slots in the order of
            // ArmorSlot, so the index is the slot itself.
            candidate.collection = kArmorCollection;
            candidate.index = static_cast<int>(slotIndex);
        } else if (index < kHotbarSlots) {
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

void AutoArmorModule::resetProgressGuard() {
    m_hasIssued = false;
    m_issuedKind = Candidate::Kind::Equip;
    m_issuedSlot = cheststealer::ArmorSlot::None;
    m_issuedCollection.clear();
    m_issuedIndex = -1;
    m_issuedWornPresent = false;
    m_issuedWornKnown = false;
    m_issuedWornScore = {};
    m_issuedRepeats = 0;
}

void AutoArmorModule::endSession() {
    m_active = false;
    m_inventoryScreen = false;
    m_stopped = false;
    m_controller = nullptr;
    m_swaps = 0;
    resetProgressGuard();
}
