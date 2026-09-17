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
        if (!m_stack) return {};

        using Function = std::string (*)(void*);
        const auto address = memory::resolve(memory::SignatureId::ItemStackBaseGetRawNameId);
        if (address) {
            const std::string name = reinterpret_cast<Function>(address)(m_stack);
            if (!name.empty()) return name;
        }

        // 26.50 changed the ItemStackBase helper's machine code. Keep the
        // helper above as the preferred path, but use the Item description id
        // as a compatibility fallback when that signature is absent or does
        // not resolve a name. InventoryAccess already uses this stable Item
        // vtable member for the same identifier lookup.
        void* value = item();
        if (!value) return {};
        auto** vtable = *reinterpret_cast<void***>(value);
        const auto index = offsets::Inventory::ItemGetDescriptionIdVtableIndex;
        if (!vtable || !vtable[index]) return {};
        using GetDescriptionId = const std::string& (*)(const void*);
        const std::string& name = reinterpret_cast<GetDescriptionId>(vtable[index])(value);
        return name.size() <= 128 ? name : std::string{};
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
// shulker box, hopper, dispenser, ...). The launcher already hooks this class'
// open/close functions, so a module only needs two of its members:
//
//   * the item stack of a slot of a bound collection, to find what to take,
//   * the game's own quick-move ("auto place"), which is exactly what a
//     shift-click runs: it merges the stack onto matching inventory stacks,
//     picks the destination slot itself and sends the matching inventory
//     transaction to the server. No packet is built by hand.
//
// Both are the members the game's own UI calls, with the game's own types:
//
//     ItemStack const& _getItemStack(std::string const& collectionName, int index) const;
//     void _handleAutoPlace(int amount, std::string const& collectionName, int index);
//
// The collection is a plain std::string, and its names are the ones the game's
// UI properties use: "container_items" is the container's own grid,
// "inventory_items" is the main-inventory side of the same screen, and
// "hotbar_items" is the player's nine hotbar slots. The amount is what the
// game passes for "move the whole stack".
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

private:
    static std::uintptr_t signatureAddress(memory::SignatureId id) {
        return memory::resolve(id);
    }

    void* m_controller = nullptr;
};

}
