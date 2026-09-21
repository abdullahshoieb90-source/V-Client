#pragma once

#include <bedrocktools/memory/Signatures.hpp>
#include <bedrocktools/sdk/Memory.hpp>
#include <bedrocktools/sdk/Offsets.hpp>

#include <cstddef>
#include <cstdint>
#include <string>

namespace bedrocktools::sdk {

// One ItemStack of a container screen slot. It exposes the shared item counter
// at 0x8 (which is how InventoryAccess and the HUD item modules tell an empty
// slot from a filled one), the backing block pointer, the stack count, and the
// small amount of item metadata ChestStealer needs for category filtering.
class ItemStack {
public:
    explicit ItemStack(void* stack = nullptr) : m_stack(stack) {}

    void* handle() const { return m_stack; }
    explicit operator bool() const { return m_stack != nullptr; }

    void* item() const {
        if (!m_stack) return nullptr;
        auto* counter = field<void*>(m_stack, offsets::ShulkerPreview::ItemStackBaseItem);
        return counter ? field<void*>(counter, offsets::ShulkerPreview::SharedCounterPointer) : nullptr;
    }

    // ItemStackBase keeps the resolved block beside its item/user-data
    // pointers. Unlike an identifier allowlist, this also recognizes blocks
    // added by future game versions and behavior packs.
    bool isBlock() const {
        return m_stack && field<const void*>(m_stack, offsets::Inventory::ItemStackBlock) != nullptr;
    }

    // The raw identifier (for example "diamond_helmet"). An empty result means
    // the function is not available in this game build; category filters then
    // fail closed instead of moving an item they cannot identify.
    std::string rawNameId() const {
        using Function = std::string (*)(void*);
        const auto address = memory::resolve(memory::SignatureId::ItemStackBaseGetRawNameId);
        if (!m_stack || !address) return {};
        return reinterpret_cast<Function>(address)(m_stack);
    }

    // Damageable non-armor items cover Minecraft's tools and weapons, including
    // newly added ones. The same Item::getMaxDamage vtable member is already
    // used by the inventory/armor HUD.
    int maxDamage() const {
        void* value = item();
        if (!value) return 0;
        auto** vtable = *reinterpret_cast<void***>(value);
        if (!vtable || !vtable[offsets::VTable::ItemGetMaxDamage]) return 0;
        const short damage = reinterpret_cast<short (*)(void*)>(
            vtable[offsets::VTable::ItemGetMaxDamage])(value);
        return damage > 0 ? static_cast<int>(damage) : 0;
    }

    // How much damage the stack has taken (0 for a pristine one). Read through
    // the same ItemStackBase::getDamageValue member the HUD modules use, and 0
    // when that function is not available in this build, so a caller that only
    // compares two pieces stays on the safe side.
    int damage() const {
        using Function = int (*)(void*);
        const auto address = memory::resolve(memory::SignatureId::ItemStackBaseGetDamageValue);
        if (!m_stack || !address) return 0;
        const int value = reinterpret_cast<Function>(address)(m_stack);
        return value > 0 ? value : 0;
    }

    std::uint8_t count() const {
        return m_stack ? field<std::uint8_t>(m_stack, offsets::Inventory::ItemStackCount) : 0;
    }

    // A slot counts as empty when it holds no item. The count is only used to
    // report progress, so a stack of zero never turns a filled slot into an
    // empty one - an auto-place that moved nothing stays visible that way.
    bool empty() const { return item() == nullptr; }

private:
    void* m_stack = nullptr;
};

// The screen controller behind every open container screen (chest, barrel,
// shulker box, hopper, dispenser, ...) and the player's own inventory screen.
// The launcher already hooks this class' open/close functions, so a module only
// needs three of its members:
//
//   * the item stack of a slot of a bound collection, to find what to take,
//   * the game's own quick-move ("auto place"), which is exactly what a
//     shift-click runs: it merges the stack onto matching inventory stacks,
//     picks the destination slot itself and sends the matching inventory
//     transaction to the server. No packet is built by hand.
//   * the game's own slot tap ("on container slot selected"), which is exactly
//     what a finger on a slot runs: it picks a stack up onto the screen's
//     cursor or puts the cursor's stack down into the slot, merging, swapping
//     and sending the matching transaction the way the game always does. It is
//     the only route to a chosen destination slot - the quick-move picks the
//     destination itself - so it is what an inventory that has to be arranged
//     is arranged with.
//
// All three are the members the game's own UI calls, with the game's own types:
//
//     ItemStack const& _getItemStack(std::string const& collectionName, int index) const;
//     void _handleAutoPlace(int amount, std::string const& collectionName, int index);
//     std::uint32_t onContainerSlotSelected(std::string const& collectionName, int index);
//
// The collection is a plain std::string, and its names are the ones the game's
// UI properties use: "container_items" is the container's own grid, while
// "inventory_items" is the player's side of the same screen (the launcher's
// built-in mods call the same names "ItemSource"). The player's own inventory
// screen additionally binds "hotbar_items" and "armor_items", and which of them
// holds which slot differs between builds - so a module that moves something in
// the player's own inventory asks the screen for every slot it touches instead
// of assuming a layout. The amount is what the game
// passes for "move the whole stack".
class ContainerScreenController {
public:
    // The collection that holds the container's own slots (the chest grid).
    static constexpr const char* ContainerCollection = "container_items";

    // What the game's own UI passes for "take the whole stack".
    static constexpr int WholeStack = 0x7FFFFFFF;

    // A double chest is the largest collection the module ever walks; every
    // other storage block has fewer slots, so this is a safe upper bound.
    static constexpr int MaxContainerSlots = 54;

    explicit ContainerScreenController(void* controller = nullptr) : m_controller(controller) {}

    void* handle() const { return m_controller; }
    explicit operator bool() const { return m_controller != nullptr; }

    // False when this build does not expose the two functions below, which is
    // the only way the module can fail: nothing is called, nobody is touched.
    static bool available() {
        return signatureAddress(memory::SignatureId::ContainerScreenControllerGetItemStack) != 0 &&
               signatureAddress(memory::SignatureId::ContainerScreenControllerHandleAutoPlace) != 0;
    }

    // False when this build does not expose the slot read below, so a caller
    // cannot even tell what a slot holds.
    static bool stacksReadable() {
        return signatureAddress(memory::SignatureId::ContainerScreenControllerGetItemStack) != 0;
    }

    // False when this build does not expose the tap below.
    static bool tapAvailable() {
        return signatureAddress(
                   memory::SignatureId::ContainerScreenControllerOnContainerSlotSelected) != 0;
    }

    // The stack of one slot of a bound collection. Null for an empty slot, for
    // an index outside the collection, or when the screen does not bind that
    // collection at all.
    void* itemStack(const std::string& collection, int slot) const {
        using Function = void* (*)(void*, const std::string*, int);
        const auto address = signatureAddress(memory::SignatureId::ContainerScreenControllerGetItemStack);
        if (!m_controller || !address) return nullptr;
        return reinterpret_cast<Function>(address)(m_controller, &collection, slot);
    }

    ItemStack stack(const std::string& collection, int slot) const {
        return ItemStack(itemStack(collection, slot));
    }

    // Runs the game's quick-move for one slot. Returns false when the function
    // is unavailable in this build, so callers can stop instead of spinning.
    bool autoPlace(const std::string& collection, int slot, int amount = WholeStack) const {
        using Function = void (*)(void*, int, const std::string*, int);
        const auto address = signatureAddress(memory::SignatureId::ContainerScreenControllerHandleAutoPlace);
        if (!m_controller || !address) return false;
        reinterpret_cast<Function>(address)(m_controller, amount, &collection, slot);
        return true;
    }

    // Taps one slot the way the player's own finger does:
    //
    //     std::uint32_t onContainerSlotSelected(std::string const& collectionName, int index);
    //
    // This is the member the launcher already hooks to publish
    // ContainerSlotSelectedEvent, so the argument list is not a guess: the game
    // calls the detour with exactly these arguments, every time a slot is
    // tapped on a device. A module that calls the resolved address runs the same
    // call the game's own UI runs, hook chain included - other modules see the
    // tap as if the player had made it.
    //
    // What the game does with the tap is its own business and depends on the
    // state of its cursor: an empty cursor picks the stack up, a filled one
    // puts down what it holds (merging into a matching stack, swapping with a
    // different one). A caller therefore cannot assume an outcome - it has to
    // read the slots back and judge what happened, and it must never leave the
    // cursor holding a stack it did not put down again.
    //
    // Returns false when the member is unavailable in this build or the screen
    // does not bind that collection, so callers can stop instead of spinning.
    bool selectSlot(const std::string& collection, int slot) const {
        // Same argument list the launcher's own hook uses
        // (GameHooks.cpp: ContainerSlotSelectedFn). On ARM64 a const std::string&
        // is a pointer, so this is also how the game's UI calls the member.
        using Function = std::uint32_t (*)(void*, const std::string&, int);
        const auto address =
            signatureAddress(memory::SignatureId::ContainerScreenControllerOnContainerSlotSelected);
        if (!m_controller || !address) return false;
        reinterpret_cast<Function>(address)(m_controller, collection, slot);
        return true;
    }

private:
    static std::uintptr_t signatureAddress(memory::SignatureId id) {
        return memory::resolve(id);
    }

    void* m_controller = nullptr;
};

}
