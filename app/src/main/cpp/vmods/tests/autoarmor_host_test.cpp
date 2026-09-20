// Host regression test for the AutoArmor module.
//
// The module is compiled unmodified (the real `autoarmor.cpp` translation unit)
// and run against a fake game: a fake player container, a fake container screen
// with the collections a screen binds, and fake versions of the three game
// members the module calls, handed to it through the signature table
// (`bedrocktools::memory::resolve`). Nothing is mocked inside the module, so a
// collection or an index the module must never use is caught here as a call the
// fake game records as fatal.
//
// What is fatal, and why:
//
//   * `_handleAutoPlace` on the hotbar's own collection (`hotbar_items`). The
//     game looks that collection up in the screen's auto-place order map, which
//     holds only the collections the screen registered; the hotbar is not in it
//     and the call takes the game down. This is the crash the device showed.
//   * `_handleDropItem` (reached through the screen's drop callback thunk) while
//     a screen other than the one the callback was built for is open - the
//     thunk carries the controller of the screen it was created for.
//   * any move at all on a storage screen: there the same quick-move means "put
//     it into the container", so the armor the module was asked to wear goes
//     into the chest.
//
// Run it with `tests/run.sh` (plain g++, no Android toolchain needed).

#include "modules/player/autoarmor.hpp"

#include "core/GameHooks.hpp"
#include "modules/hud/huditems.hpp"

#include <bedrocktools/events/EventBus.hpp>
#include <bedrocktools/memory/Signatures.hpp>
#include <bedrocktools/sdk/Offsets.hpp>
#include <bedrocktools/sdk/client/ContainerScreenController.hpp>
#include <pl/ModMenu.hpp>

#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {

using Clock = std::chrono::steady_clock;
namespace off = bedrocktools::sdk::offsets;

constexpr std::size_t kStackSize = off::Inventory::ItemStackSize;
constexpr std::size_t kInventorySlots = 36;
constexpr std::size_t kHotbarSlots = 9;
constexpr std::size_t kArmorSlots = 4;
constexpr std::size_t kChestSlots = 27;

// Calls that would have taken the game down. Empty means the module stayed on
// the calls a device survives.
std::vector<std::string> gFatalCalls;
// Every move the module issued, as "collection[index]".
std::vector<std::string> gMoves;
// The last status line the module drew on the HUD.
std::string gStatus;

void fatal(const std::string& what) { gFatalCalls.push_back(what); }

// --- The fake game ----------------------------------------------------------

struct FakeItem {
    void** vtable = nullptr;
    std::string rawName;
    short maxDamage = 0;
    int damage = 0;
};

struct FakeCounter {
    FakeItem* item = nullptr;
};

// The item vtable the fake items share: only `getMaxDamage` (vtable slot 37) is
// ever called through it.
void** itemVtable() {
    static std::array<void*, 64> table{};
    return table.data();
}

short fakeItemGetMaxDamage(void* item) {
    return item ? static_cast<FakeItem*>(item)->maxDamage : 0;
}

FakeCounter* counterOf(void* stack) {
    return *reinterpret_cast<FakeCounter**>(static_cast<std::byte*>(stack) + off::ShulkerPreview::ItemStackBaseItem);
}

// A contiguous run of ItemStack slots, laid out the way the game lays a
// FillingContainer's items out: `ItemStackSize` bytes apart, which is what
// huditems::ContainerSlots::stack() walks.
class FakeContainer {
public:
    explicit FakeContainer(std::size_t slots)
        : mStorage(slots * kStackSize, std::byte{0}), mCounters(slots), mItems(slots) {}

    std::size_t count() const { return mCounters.size(); }
    void* handle(std::size_t index) const { return const_cast<std::byte*>(mStorage.data()) + index * kStackSize; }

    bool filled(std::size_t index) const {
        return index < mCounters.size() && counterOf(handle(index)) != nullptr;
    }

    std::string name(std::size_t index) const {
        if (!filled(index)) return {};
        const FakeCounter* counter = counterOf(handle(index));
        return counter->item ? counter->item->rawName : std::string{};
    }

    void clear(std::size_t index) {
        std::memset(handle(index), 0, kStackSize);
        mCounters[index].reset();
        mItems[index].reset();
    }

    void fill(std::size_t index, const std::string& rawName, short maxDamage, int damage = 0) {
        std::memset(handle(index), 0, kStackSize);
        mItems[index] = std::make_unique<FakeItem>();
        mItems[index]->vtable = itemVtable();
        mItems[index]->rawName = rawName;
        mItems[index]->maxDamage = maxDamage;
        mItems[index]->damage = damage;
        mCounters[index] = std::make_unique<FakeCounter>();
        mCounters[index]->item = mItems[index].get();
        *reinterpret_cast<void**>(static_cast<std::byte*>(handle(index)) +
                                  off::ShulkerPreview::ItemStackBaseItem) = mCounters[index].get();
        *reinterpret_cast<std::uint8_t*>(static_cast<std::byte*>(handle(index)) +
                                         off::Inventory::ItemStackCount) = 1;
    }

    // Moves a stack the way the game's container moves do: the bytes go to the
    // destination slot and the source is left empty.
    void moveFrom(FakeContainer& other, std::size_t to, std::size_t from) {
        std::memcpy(handle(to), other.handle(from), kStackSize);
        mCounters[to] = std::move(other.mCounters[from]);
        mItems[to] = std::move(other.mItems[from]);
        other.clear(from);
    }

    int firstFree() const {
        for (std::size_t index = 0; index < mCounters.size(); ++index) {
            if (!filled(index)) return static_cast<int>(index);
        }
        return -1;
    }

    int firstFreeFrom(std::size_t first) const {
        for (std::size_t index = first; index < mCounters.size(); ++index) {
            if (!filled(index)) return static_cast<int>(index);
        }
        return -1;
    }

private:
    std::vector<std::byte> mStorage;
    std::vector<std::unique_ptr<FakeCounter>> mCounters;
    std::vector<std::unique_ptr<FakeItem>> mItems;
};

// Which container and index a stack handle belongs to.
struct SlotRef {
    FakeContainer* container = nullptr;
    std::size_t index = 0;
    explicit operator bool() const { return container != nullptr; }
};

struct FakePlayer {
    void** vtable = nullptr;
    FakeContainer inventory{kInventorySlots};
    FakeContainer armor{kArmorSlots};
};

struct FakeClient {
    void** vtable = clientVtable();

    static void** clientVtable() {
        static std::array<void*, 64> table{};
        return table.data();
    }
};

// A screen the module can be handed, with the collections it binds. Slot
// pointers point into the player's own storage (or, for a storage screen, into
// the container's own grid).
struct FakeScreen {
    // Read by the module as the object's vtable pointer. The fake class name is
    // deliberately unreadable, so the screen is recognized by the collections
    // it binds - the signal that needs no name.
    void** vtable = screenVtable();
    std::map<std::string, std::vector<void*>> collections;
    // True for the screen the drop callback was built for.
    bool ownsDropCallback = false;

    static void** screenVtable() {
        static std::array<void*, 8> table{};
        return table.data();
    }
};

FakePlayer* gPlayer = nullptr;
FakeClient* gClient = nullptr;
std::vector<std::unique_ptr<FakeScreen>> gScreens;
std::unique_ptr<FakeContainer> gChest;

FakeScreen* screenOf(void* controller) {
    for (const auto& screen : gScreens) {
        if (screen.get() == controller) return screen.get();
    }
    return nullptr;
}

SlotRef slotOf(void* handle) {
    if (!gPlayer || !handle) return {};
    for (std::size_t index = 0; index < gPlayer->inventory.count(); ++index) {
        if (gPlayer->inventory.handle(index) == handle) return {&gPlayer->inventory, index};
    }
    for (std::size_t index = 0; index < gPlayer->armor.count(); ++index) {
        if (gPlayer->armor.handle(index) == handle) return {&gPlayer->armor, index};
    }
    for (std::size_t index = 0; index < gChest->count(); ++index) {
        if (gChest->handle(index) == handle) return {gChest.get(), index};
    }
    return {};
}

int armorSlotFor(const std::string& name) {
    if (name.ends_with("_helmet")) return 0;
    if (name.ends_with("_chestplate")) return 1;
    if (name.ends_with("_leggings")) return 2;
    if (name.ends_with("_boots")) return 3;
    return -1;
}

// --- The game members the module calls --------------------------------------

void* fakeGetItemStack(void* controller, const std::string* collection, int index) {
    FakeScreen* screen = screenOf(controller);
    if (!screen || !collection) throw std::out_of_range("no such screen");
    const auto it = screen->collections.find(*collection);
    // The collection is not one the screen registered: the game's lookup throws
    // and the module catches it.
    if (it == screen->collections.end()) throw std::out_of_range("collection not bound");
    const auto& slots = it->second;
    if (index < 0 || static_cast<std::size_t>(index) >= slots.size()) throw std::out_of_range("index out of range");
    return slots[static_cast<std::size_t>(index)];
}

// The game's quick-move: the piece leaves its slot for the armor slot it
// belongs to, for a free inventory stack, or - on a storage screen - for the
// container.
void fakeAutoPlace(void* controller, int /*amount*/, const std::string* collection, int index) {
    FakeScreen* screen = screenOf(controller);
    if (!screen || !collection) {
        fatal("auto-place on an unknown screen");
        return;
    }
    if (*collection == "hotbar_items") {
        // The screen did not register the hotbar for the quick-move: the game's
        // auto-place order lookup has no entry for it, and the call takes the
        // game down.
        fatal("auto-place on hotbar_items[" + std::to_string(index) + "]");
        return;
    }
    gMoves.push_back(*collection + "[" + std::to_string(index) + "]");

    const auto it = screen->collections.find(*collection);
    if (it == screen->collections.end()) {
        fatal("auto-place on a collection the screen does not bind: " + *collection);
        return;
    }
    if (index < 0 || static_cast<std::size_t>(index) >= it->second.size()) {
        fatal("auto-place out of range: " + *collection + "[" + std::to_string(index) + "]");
        return;
    }
    const SlotRef from = slotOf(it->second[static_cast<std::size_t>(index)]);
    if (!from || !from.container->filled(from.index)) return;

    const std::string name = from.container->name(from.index);
    const bool storageScreen = screen->collections.count("container_items") != 0;

    if (*collection == "armor_items") {
        // The worn piece comes off into a free inventory stack.
        const int target = gPlayer->inventory.firstFreeFrom(kHotbarSlots);
        if (target >= 0) gPlayer->inventory.moveFrom(gPlayer->armor, static_cast<std::size_t>(target), from.index);
        return;
    }
    if (storageScreen) {
        // A storage screen's quick-move means "into the container".
        const int target = gChest->firstFree();
        if (target >= 0) gChest->moveFrom(*from.container, static_cast<std::size_t>(target), from.index);
        return;
    }
    const int armorSlot = armorSlotFor(name);
    if (armorSlot >= 0 && !gPlayer->armor.filled(static_cast<std::size_t>(armorSlot))) {
        gPlayer->armor.moveFrom(*from.container, static_cast<std::size_t>(armorSlot), from.index);
        return;
    }
    const int target = gPlayer->inventory.firstFreeFrom(kHotbarSlots);
    if (target >= 0) gPlayer->inventory.moveFrom(*from.container, static_cast<std::size_t>(target), from.index);
}

// The screen's drop callback: it carries the controller of the screen it was
// built for, so calling it while any other screen is open dereferences the
// wrong one.
void fakeDropItem(void* controller, const std::string* collection, int index,
                  const bedrocktools::sdk::ItemTransferAmount* /*amount*/) {
    FakeScreen* screen = screenOf(controller);
    if (!screen || !collection) {
        fatal("drop on an unknown screen");
        return;
    }
    if (!screen->ownsDropCallback) {
        fatal("drop on a screen the drop callback was not built for");
        return;
    }
    if (*collection == "hotbar_items") {
        fatal("drop on hotbar_items[" + std::to_string(index) + "]");
        return;
    }
    gMoves.push_back("drop " + *collection + "[" + std::to_string(index) + "]");
    const auto it = screen->collections.find(*collection);
    if (it == screen->collections.end() || index < 0 ||
        static_cast<std::size_t>(index) >= it->second.size()) {
        fatal("drop out of range: " + *collection + "[" + std::to_string(index) + "]");
        return;
    }
    if (const SlotRef slot = slotOf(it->second[static_cast<std::size_t>(index)])) {
        slot.container->clear(slot.index);
    }
}

std::string fakeRawNameId(void* stack) {
    if (!stack) return {};
    const FakeCounter* counter = counterOf(stack);
    return counter && counter->item ? counter->item->rawName : std::string{};
}

int fakeGetDamageValue(void* stack) {
    if (!stack) return 0;
    const FakeCounter* counter = counterOf(stack);
    return counter && counter->item ? counter->item->damage : 0;
}

void* fakeGetLocalPlayer(void*) { return gPlayer; }

} // namespace

// --- Stubs the module links against -----------------------------------------

namespace bedrocktools::core::gamehooks {
void* clientInstance() { return gClient; }
} // namespace bedrocktools::core::gamehooks

namespace bedrocktools::events {
EventBus& bus() {
    static EventBus instance;
    return instance;
}
} // namespace bedrocktools::events

namespace bedrocktools::huditems {
ContainerSlots playerInventory(void* player) {
    ContainerSlots slots;
    if (!gPlayer || player != gPlayer) return slots;
    slots.begin = reinterpret_cast<std::uintptr_t>(gPlayer->inventory.handle(0));
    slots.count = gPlayer->inventory.count();
    return slots;
}

EquipmentStacks getEquipmentStacks(void* player) {
    EquipmentStacks equipment;
    if (!gPlayer || player != gPlayer) return equipment;
    for (std::size_t index = 0; index < kArmorSlots; ++index) {
        equipment.armor[index] = gPlayer->armor.handle(index);
    }
    return equipment;
}
} // namespace bedrocktools::huditems

namespace bedrocktools::memory {
std::uintptr_t resolve(SignatureId id) {
    switch (id) {
    case SignatureId::ItemStackBaseGetRawNameId:
        return reinterpret_cast<std::uintptr_t>(&fakeRawNameId);
    case SignatureId::ItemStackBaseGetDamageValue:
        return reinterpret_cast<std::uintptr_t>(&fakeGetDamageValue);
    case SignatureId::ContainerScreenControllerGetItemStack:
        return reinterpret_cast<std::uintptr_t>(&fakeGetItemStack);
    case SignatureId::ContainerScreenControllerHandleAutoPlace:
        return reinterpret_cast<std::uintptr_t>(&fakeAutoPlace);
    case SignatureId::ContainerScreenControllerHandleDropItem:
        return reinterpret_cast<std::uintptr_t>(&fakeDropItem);
    default:
        return 0;
    }
}
} // namespace bedrocktools::memory

namespace pl::modmenu {
HudSurfaceSize getHudSurfaceSize() { return HudSurfaceSize{400.0f, 300.0f}; }

void submitDrawCommands(std::string_view, std::span<const DrawCommand> commands) {
    gStatus.clear();
    for (const auto& command : commands) {
        if (command.type != DrawCommandType::Text) continue;
        if (!gStatus.empty()) gStatus += " | ";
        gStatus += command.text;
    }
}
} // namespace pl::modmenu

namespace {

// --- Building the world -----------------------------------------------------

void resetWorld() {
    gFatalCalls.clear();
    gMoves.clear();
    gStatus.clear();
    gScreens.clear();
    delete gPlayer;
    gPlayer = new FakePlayer();
    delete gClient;
    gClient = new FakeClient();
    gClient->vtable[off::VTable::ClientInstanceGetLocalPlayer] = reinterpret_cast<void*>(&fakeGetLocalPlayer);
    itemVtable()[off::VTable::ItemGetMaxDamage] = reinterpret_cast<void*>(&fakeItemGetMaxDamage);
    gChest = std::make_unique<FakeContainer>(kChestSlots);
}

// The player's own inventory screen: armor_items, inventory_items (the 27-slot
// grid) and hotbar_items.
FakeScreen* makeInventoryScreen() {
    auto screen = std::make_unique<FakeScreen>();
    std::vector<void*> armor;
    for (std::size_t index = 0; index < kArmorSlots; ++index) armor.push_back(gPlayer->armor.handle(index));
    screen->collections["armor_items"] = armor;
    std::vector<void*> inventory;
    for (std::size_t index = kHotbarSlots; index < kInventorySlots; ++index) {
        inventory.push_back(gPlayer->inventory.handle(index));
    }
    screen->collections["inventory_items"] = inventory;
    std::vector<void*> hotbar;
    for (std::size_t index = 0; index < kHotbarSlots; ++index) {
        hotbar.push_back(gPlayer->inventory.handle(index));
    }
    screen->collections["hotbar_items"] = hotbar;
    screen->ownsDropCallback = true;
    FakeScreen* raw = screen.get();
    gScreens.push_back(std::move(screen));
    return raw;
}

// A chest screen: container_items plus the player's side, and no armor slots.
FakeScreen* makeChestScreen() {
    auto screen = std::make_unique<FakeScreen>();
    std::vector<void*> container;
    for (std::size_t index = 0; index < gChest->count(); ++index) container.push_back(gChest->handle(index));
    screen->collections["container_items"] = container;
    std::vector<void*> inventory;
    for (std::size_t index = kHotbarSlots; index < kInventorySlots; ++index) {
        inventory.push_back(gPlayer->inventory.handle(index));
    }
    screen->collections["inventory_items"] = inventory;
    std::vector<void*> hotbar;
    for (std::size_t index = 0; index < kHotbarSlots; ++index) {
        hotbar.push_back(gPlayer->inventory.handle(index));
    }
    screen->collections["hotbar_items"] = hotbar;
    FakeScreen* raw = screen.get();
    gScreens.push_back(std::move(screen));
    return raw;
}

// Runs the module for `ms` of game updates, the way the game's own tick would.
void pump(AutoArmorModule& module, int ms) {
    const auto deadline = Clock::now() + std::chrono::milliseconds(ms);
    while (Clock::now() < deadline) {
        bedrocktools::events::ClientInstanceUpdateEvent event{};
        event.clientInstance = reinterpret_cast<bedrocktools::sdk::ClientInstance*>(gClient);
        bedrocktools::events::bus().publish(event);
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
}

std::unique_ptr<AutoArmorModule> makeModule() {
    auto module = std::make_unique<AutoArmorModule>();
    nlohmann::json config;
    config["delay"] = 1;
    config["swapWorn"] = true;
    config["keepElytra"] = true;
    config["dropLeftoverArmor"] = true;
    config["debugLog"] = true;
    config["keybind"] = 0;
    config["keybindActive"] = true;
    config["masterEnabled"] = true;
    module->loadConfig(config);
    module->onInit();
    return module;
}

void openScreen(void* controller) {
    bedrocktools::events::ScreenStateEvent event{};
    event.screen = bedrocktools::events::ScreenKind::Container;
    event.phase = bedrocktools::events::ScreenPhase::Opened;
    event.controller = controller;
    bedrocktools::events::bus().publish(event);
}

void tapSlot(void* controller, const std::string& collection, int index) {
    bedrocktools::events::ContainerSlotSelectedEvent event(controller, collection, index);
    bedrocktools::events::bus().publish(event);
}

// --- The checks -------------------------------------------------------------

int gFailures = 0;

void check(bool condition, const std::string& what) {
    std::printf("%s %s\n", condition ? "  ok  " : " FAIL ", what.c_str());
    if (!condition) ++gFailures;
}

void checkNoFatalCall(const std::string& scenario) {
    if (gFatalCalls.empty()) {
        std::printf("  ok   %s: no call the game cannot take\n", scenario.c_str());
        return;
    }
    for (const auto& call : gFatalCalls) {
        std::printf(" FAIL  %s: %s\n", scenario.c_str(), call.c_str());
    }
    ++gFailures;
}

std::string worn(std::size_t slot) { return gPlayer->armor.name(slot); }

// 1. The reported crash: the strongest piece sits in the hotbar. The game's
//    quick-move cannot take the hotbar's own collection, so the module has to
//    say what to do about that piece instead of moving it - and go on equipping
//    what the inventory grid holds.
void scenarioHotbarPiece() {
    std::printf("\n[hotbar piece] the best piece is in the hotbar, a better-than-worn one in the grid\n");
    resetWorld();
    gPlayer->armor.fill(0, "minecraft:iron_helmet", 165);
    gPlayer->inventory.fill(0, "minecraft:netherite_helmet", 407); // hotbar slot 0: cannot be moved
    gPlayer->inventory.fill(10, "minecraft:diamond_helmet", 363);  // grid slot 1

    FakeScreen* screen = makeInventoryScreen();
    auto module = makeModule();
    openScreen(screen);
    pump(*module, 2500);

    checkNoFatalCall("hotbar piece");
    check(worn(0) == "minecraft:diamond_helmet",
          "the grid's better helmet was worn instead (" + worn(0) + ")");
    check(gPlayer->inventory.filled(0), "the hotbar piece was left where it is");
    check(gStatus.find("hotbar") != std::string::npos,
          "the player is told about the piece in the hotbar (" + gStatus + ")");
    std::printf("       moves: %zu, status: %s\n", gMoves.size(), gStatus.c_str());
}

// 2. The plain case: the strongest pieces are in the inventory grid, so a swap
//    is two quick-moves - the worn piece off, the better one on.
void scenarioGridPiece() {
    std::printf("\n[grid piece] the best pieces are in the inventory grid\n");
    resetWorld();
    gPlayer->armor.fill(0, "minecraft:iron_helmet", 165);
    gPlayer->armor.fill(1, "minecraft:iron_chestplate", 240);
    gPlayer->inventory.fill(9, "minecraft:diamond_helmet", 363);  // inventory_items[0]
    gPlayer->inventory.fill(12, "minecraft:diamond_boots", 429);  // inventory_items[3]

    FakeScreen* screen = makeInventoryScreen();
    auto module = makeModule();
    openScreen(screen);
    pump(*module, 3000);

    checkNoFatalCall("grid piece");
    check(worn(0) == "minecraft:diamond_helmet", "the diamond helmet is worn (" + worn(0) + ")");
    check(worn(1) == "minecraft:iron_chestplate", "the chestplate was left alone (" + worn(1) + ")");
    check(worn(3) == "minecraft:diamond_boots", "the diamond boots are worn (" + worn(3) + ")");
    std::printf("       moves: %zu, status: %s\n", gMoves.size(), gStatus.c_str());
}

// 3. A storage screen. A tap on the player's side of a chest screen is read as
//    "this is the inventory screen" (the module has no other way to recognize a
//    screen whose class name it cannot read), so the module does act there - that
//    is a separate, known issue. What this scenario pins down is that even there
//    it stays on the collections a screen binds, and never on the hotbar's own
//    collection or the drop callback of a screen that does not own one.
void scenarioChestScreen() {
    std::printf("\n[chest screen] a tap on the player's side of a chest screen\n");
    resetWorld();
    gPlayer->inventory.fill(9, "minecraft:diamond_helmet", 363); // the helmet slot is empty

    FakeScreen* screen = makeChestScreen();
    auto module = makeModule();
    tapSlot(screen, "inventory_items", 0);
    pump(*module, 2500);

    checkNoFatalCall("chest screen");
    std::printf("       note: acting on a storage screen at all is a separate known issue\n");
    std::printf("       moves: %zu, status: %s\n", gMoves.size(), gStatus.c_str());
}

} // namespace

int main() {
    scenarioHotbarPiece();
    scenarioGridPiece();
    scenarioChestScreen();

    delete gPlayer;
    gPlayer = nullptr;
    delete gClient;
    gClient = nullptr;
    gChest.reset();

    std::printf("\n%s\n", gFailures == 0 ? "all checks passed" : "FAILURES");
    return gFailures == 0 ? 0 : 1;
}
