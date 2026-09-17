#pragma once

#include "../Module.hpp"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <string>

namespace bedrocktools::events {
struct ClientInstanceUpdateEvent;
struct ScreenStateEvent;
struct ContainerSlotSelectedEvent;
}

// Frames the strongest armor while an inventory or container screen is open.
//
// Opening the inventory with a pile of armor makes "which piece should I
// keep / wear" a reading exercise; this module answers it at a glance: the
// strongest helmet, chestplate, leggings and boots each get a green frame
// around their icon on the open inventory / container screen.
//
// While a container screen is open the module scans, on the game thread, the
// slots that screen shows - the player's inventory grid, the worn armor and,
// for chests and other storage, the container side - ranks every piece
// (material first, condition second, see bestarmor_layout.hpp) and publishes
// the best item of each type.
//
// The frames are drawn INSIDE the game's own UI rendering, on top of the
// open screen - the Android HUD overlay cannot be used because the launcher
// hides it while a game screen is open:
//
//   * ItemRenderer::renderGuiItemNew - the function that draws GUI item
//     icons - is hooked to record where one of the best pieces was drawn,
//     in the game's own UI coordinates (no scale/layout math at all).
//     Matching is by item pointer plus damage value, so the copies a screen
//     renders from still match the scanned stacks.
//   * MinecraftUIRenderContext::flushImages - the game's own "submit the
//     pending UI images" call - is hooked; right after the game flushed a
//     batch, the recorded frames are submitted through
//     MinecraftUIRenderContext::fillRectangle and flushed again. The frame
//     therefore renders on top of everything drawn so far, exactly like the
//     HUD icon modules' fills (IconPainter uses the same
//     fill-then-flushImages flow).
//
// A Debug setting draws small colored indicator bars inside the screen (in
// the same flush pass) that show which part of the chain is alive on a
// given build. When any piece of the path is unavailable - the icon renderer
// signature, the item name resolver, the flush vtable - the module draws
// nothing and touches nobody (fail closed, like ChestStealer's probe).
class BestArmorModule final : public Module {
public:
    BestArmorModule();
    ~BestArmorModule() override;

    void onInit() override;
    void onEnable() override;
    void onDisable() override;
    void onFrame() override;
    void onMenuRegistered() override;
    void loadConfig(const nlohmann::json& json) override;
    void saveConfig(nlohmann::json& json) override;

private:
    using Clock = std::chrono::steady_clock;

    void onClientUpdate(const bedrocktools::events::ClientInstanceUpdateEvent& event);
    void onScreenState(const bedrocktools::events::ScreenStateEvent& event);
    void scan();

    // --- Settings -----------------------------------------------------------

    // Frame look. Color/opacity speak for themselves; thickness and padding
    // are in game UI units, where an item icon is 16 units wide, so they mean
    // the same thing at every GUI scale.
    std::string m_color = "#3CE03C";
    float m_opacity = 1.0f;
    float m_thickness = 1.5f;
    float m_padding = 1.0f;

    // The armor currently worn takes part in the comparison; when it is the
    // strongest, its slot in the inventory screen is the one framed.
    bool m_includeEquipped = true;
    // Only frame a type when there are at least two pieces of it to choose
    // from; off by default so the best piece is always marked.
    bool m_onlyWhenMultiple = false;
    // Also rank the contents of opened storage containers (chest, barrel,
    // shulker box, ...), not just the player's own inventory screen.
    bool m_containers = true;
    // Diagnostic aid: draws small colored bars inside the screen showing
    // which part of the render chain is alive (screen tracked / icons seen /
    // best matched / frames drawn).
    bool m_debug = false;

    // --- Session state (game thread) -----------------------------------------

    // How many container screens are open (they do not nest in practice; the
    // counter only guards against unbalanced events). Mirrored to the render
    // thread as the "a screen is open" flag of the icon detour.
    int m_depth = 0;
    // The controller of the open container screen, for reading its slots.
    void* m_controller = nullptr;
    // The client instance of the last update event, for reaching the player.
    void* m_client = nullptr;

    // Rescan bookkeeping: a timed catch-all plus an immediate rescan whenever
    // a slot in the open screen was pressed.
    Clock::time_point m_nextScanAt{};
    bool m_forceScan = false;
};
