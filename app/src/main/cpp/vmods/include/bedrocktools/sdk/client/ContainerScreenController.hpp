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

// The amount a container move transfers, in the shape the game's handlers take
// it: a tagged union. Tag 0 is "a requested amount" whose payload is the count
// itself, 0x7FFFFFFF of which is the game's own "the whole stack" - the same
// value _handleAutoPlace's amount argument uses for "move the whole stack".
struct ItemTransferAmount {
    int tag = 0;          // 0 = a requested amount
    int amount = 0;       // 0x7FFFFFFF = the whole stack
    int8_t fromMax = 0;   // the game's third word; 0 for a requested amount
};

// The screen controller behind every open container screen (chest, barrel,
// shulker box, hopper, dispenser, ...). The launcher already hooks this class'
// open/close functions, so a module only needs a few of its members:
//
//   * the item stack of a slot of a bound collection, to find what to take,
//   * the game's own quick-move ("auto place"), which is exactly what a
//     shift-click runs: it merges the stack onto matching inventory stacks,
//     picks the destination slot itself and sends the matching inventory
//     transaction to the server. No packet is built by hand.
//
//   * the game's own drop handler, which is what the inventory screen's drop
//     button and the drop key run: the stack leaves its slot for the ground
//     and the matching inventory request goes to the server. Same story - the
//     game's own member, the game's own types, nothing built by hand.
//
// These are the members the game's own UI calls, with the game's own types:
//
//     ItemStack const& _getItemStack(std::string const& collectionName, int index) const;
//     void _handleAutoPlace(int amount, std::string const& collectionName, int index);
//     void _handleDropItem(std::string const& collectionName, int index, ItemTransferAmount const& amount);
//
// The collection is a plain std::string, and its names are the ones the game's
// UI properties use: "container_items" is the container's own grid, while
// "inventory_items" is the player's side of the same screen (the launcher's
// built-in mods call the same names "ItemSource"). The amount is what the game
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

    // True when this build exposes the drop handler at all. It is a separate
    // signature from the quick-move, so a build may have one without the
    // other - the caller degrades to "cannot drop" instead of guessing.
    static bool dropAvailable() {
        return signatureAddress(memory::SignatureId::ContainerScreenControllerHandleDropItem) != 0;
    }

    // Runs the game's own drop for one slot of a bound collection - what the
    // inventory screen's drop button runs for a whole stack. Returns false
    // when the build does not expose the handler, and a collection the screen
    // does not bind cannot take the game down the way an auto-place on it
    // might (the game's lookup throws and is caught here).
    //
    // The signature resolves the UI's drop callback thunk, not the handler
    // itself: it replaces X0 with the screen's own controller (baked into the
    // callback when the screen opened) and branches to the body that forwards
    // (collection, index, ItemTransferAmount) to _handleDropItem. So the
    // controller passed here is ignored, the amount is the address of a
    // whole-stack request - the way the game's own callers pass it - and the
    // call is only safe while this screen is the one the callback was built
    // for, which the modules check before calling.
    bool dropItem(const std::string& collection, int slot) const {
        using Function = void (*)(void*, const std::string*, int, const ItemTransferAmount*);
        const auto address = signatureAddress(memory::SignatureId::ContainerScreenControllerHandleDropItem);
        if (!m_controller || !address) return false;
        try {
            const ItemTransferAmount amount{0, WholeStack, 0};
            reinterpret_cast<Function>(address)(m_controller, &collection, slot, &amount);
            return true;
        } catch (...) {
            return false;
        }
    }

private:
    static std::uintptr_t signatureAddress(memory::SignatureId id) {
        return memory::resolve(id);
    }

    void* m_controller = nullptr;
};

}
