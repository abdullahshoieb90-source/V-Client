#include "ModuleRegistry.hpp"
#include "visual/hitbox.hpp"
#include "visual/nametag.hpp"
#include "visual/fullbright.hpp"
#include "visual/nofog.hpp"
#include "visual/fogcolor.hpp"
#include "hud/inventoryhud.hpp"
#include "hud/armorhud.hpp"
#include "hud/crosshair.hpp"
#include "hud/keystrokes.hpp"
#include "hud/pingcounter.hpp"
#include "hud/arrowcounter.hpp"
#include "hud/totemcounter.hpp"
#include "hud/reachcounter.hpp"
#include "player/autosprint.hpp"
#include "player/cheststealer.hpp"
#include "player/autoarmor.hpp"
#include "player/inventorymanager.hpp"


ModuleRegistry& ModuleRegistry::get() {
    static ModuleRegistry registry;
    return registry;
}

Module* ModuleRegistry::find(std::string_view id) const {
    const auto it = mById.find(id);
    return it == mById.end() ? nullptr : it->second;
}

const std::vector<Module*>& ModuleRegistry::modules() const {
    return mView;
}

void ModuleRegistry::initialize() {
    if (mInitialized) return;
    for (auto* module : mView) module->onInit();
    mInitialized = true;
}

void ModuleRegistry::onFrame() {
    for (auto* module : mView) if (module->enabled) module->onFrame();
}

bool ModuleRegistry::onMouseEvent(int button, bool isDown) {
    bool consumed = false;
    for (auto* module : mView) if (module->onMouseEvent(button, isDown)) consumed = true;
    return consumed;
}

bool ModuleRegistry::onKeyEvent(int key, bool isDown) {
    bool consumed = false;
    for (auto* module : mView) if (module->onKeyEvent(key, isDown)) consumed = true;
    return consumed;
}

bool ModuleRegistry::onTouchEvent(float x, float y, bool isDown) {
    bool consumed = false;
    for (auto* module : mView) if (module->onTouchEvent(x, y, isDown)) consumed = true;
    return consumed;
}

void ModuleRegistry::setKeybindBlocked(bool blocked) {
    mKeybindBlocked = blocked;
}

bool ModuleRegistry::keybindBlocked() const {
    return mKeybindBlocked;
}

// V Client ships a curated subset of the BedrockToolsPlus module collection
// built directly into the launcher: Hitbox, Nametag, Fullbright, NoFog,
// Fog Color, Inventory HUD, Armor HUD, Crosshair, Keystrokes, Ping Counter,
// Arrow Counter, Totem Counter, Reach Counter, AutoSprint, ChestStealer,
// AutoArmor and InvHelper.
void registerAllModules() {
    auto& registry = ModuleRegistry::get();
    if (!registry.modules().empty()) return;
    registry.emplace<HitboxModule>();
    registry.emplace<NametagModule>();
    registry.emplace<FullbrightModule>();
    registry.emplace<NoFogModule>();
    registry.emplace<FogColorModule>();
    registry.emplace<InventoryHudModule>();
    registry.emplace<ArmorModule>();
    registry.emplace<CrosshairModule>();
    registry.emplace<KeystrokesModule>();
    registry.emplace<PingCounterModule>();
    registry.emplace<ArrowCounterModule>();
    registry.emplace<TotemCounterModule>();
    registry.emplace<ReachCounterModule>();
    registry.emplace<AutoSprintModule>();
    registry.emplace<ChestStealerModule>();
    registry.emplace<AutoArmorModule>();
    registry.emplace<InventoryManagerModule>();
}
