// V Client built-in native modules.
//
// Carries the Hitbox, Inventory HUD, Armor HUD, Crosshair, Command Hotkey
// and Comment modules originally developed in the BedrockToolsPlus project,
// bundled with the launcher and loaded by the in-tree preloader like any
// other native mod.
#include "core/Runtime.hpp"
#include <pl/Mod.hpp>

class VClientBuiltinMods {
public:
    static VClientBuiltinMods& instance() {
        static VClientBuiltinMods mod;
        return mod;
    }

    bool load(pl::mod::ModContext& context) { return bedrocktools::core::Runtime::get().load(context); }
    bool enable(pl::mod::ModContext& context) { return bedrocktools::core::Runtime::get().enable(context); }
    bool disable(pl::mod::ModContext& context) { return bedrocktools::core::Runtime::get().disable(context); }
    bool unload(pl::mod::ModContext& context) { return bedrocktools::core::Runtime::get().unload(context); }
};

PL_REGISTER_MOD(VClientBuiltinMods, VClientBuiltinMods::instance())
