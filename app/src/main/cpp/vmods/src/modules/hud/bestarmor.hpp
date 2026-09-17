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
// the best stack of each type.
//
// The position of each frame comes from the game's own icon rendering:
// ItemRenderer::renderGuiItemNew - the function that draws every GUI item
// icon, already resolved for the launcher's HUD icon modules - is hooked,
// and whenever one of the published stacks is drawn, the icon's position and
// size are captured. The shared HudCameraRenderer::render pass provides the
// mapping between the game's UI coordinates and the launcher overlay's
// pixels (the same mapping the HUD icon modules paint through), so the
// captured rectangles convert exactly into overlay space - at any GUI scale
// and in every screen layout, with no hardcoded position math.
//
// The frames themselves are then submitted as launcher overlay draw commands
// (RectFilled bars, like the Crosshair module's shapes), which the Android
// HUD overlay composits ON TOP of the game - including the open screen -
// so the highlight is always visible. When any piece of the path is
// unavailable in a build - the icon renderer signature, the item name
// resolver, the HUD mapping - the module draws nothing and touches nobody
// (fail closed, like ChestStealer's availability probe).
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

    // Called from the shared HudCameraRenderer detour on the render thread:
    // refreshes the UI-coordinate -> overlay-pixel mapping used to place the
    // frames.
    void renderNative(void* context, void* client);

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
    // Diagnostic aid: while a screen is open, shows how many icons the
    // renderer hook captured this frame. "0" forever means the game build
    // does not route screen icons through the hooked function.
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
