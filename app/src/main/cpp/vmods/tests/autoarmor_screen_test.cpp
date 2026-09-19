#include "../src/modules/player/autoarmor_screen.hpp"

#include <array>
#include <string_view>

using autoarmor::allowsQuickMove;

// Own inventory continues to work, but any exposed storage grid is a veto.
static_assert(allowsQuickMove("CraftingScreenController", false));
static_assert(allowsQuickMove("InventoryScreenController", false));
static_assert(!allowsQuickMove("CraftingScreenController", true));
static_assert(!allowsQuickMove("InventoryScreenController", true));

constexpr bool rejectsOtherScreens() {
    constexpr std::array<std::string_view, 10> names{
        "", // missing RTTI must not fall back to shared player collections
        "ContainerScreenController",
        "ChestScreenController",
        "LargeChestScreenController",
        "ShulkerBoxScreenController",
        "FurnaceScreenController",
        "UnknownScreenController",
        "CustomInventoryScreenController", // no substring matching
        "InventoryScreenControllerProxy",
        "CustomCraftingScreenController",
    };
    for (const auto name : names) {
        // Empty containers and failed slot probes must still be rejected.
        if (allowsQuickMove(name, false) || allowsQuickMove(name, true)) return false;
    }
    return true;
}
static_assert(rejectsOtherScreens());

int main() {}
