#pragma once

#include <string_view>

namespace autoarmor {

// Fail closed: storage screens expose the player's collections too, and their
// quick-move sends armor INTO storage. An unreadable or unfamiliar controller
// must not be accepted based on armor_items, inventory_items, or a slot tap.
// CraftingScreenController is also used by the player's survival inventory.
constexpr bool allowsQuickMove(std::string_view className, bool hasContainerSlots) {
    return !hasContainerSlots &&
           (className == "CraftingScreenController" ||
            className == "InventoryScreenController");
}

} // namespace autoarmor
