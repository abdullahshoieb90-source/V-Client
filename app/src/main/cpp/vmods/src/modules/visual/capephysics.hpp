#pragma once

#include "../Module.hpp"
#include "cape_cloth.hpp"

#include <atomic>
#include <cstdint>
#include <string>

// Cape Physics: a cloth-simulated cape that hangs off every rendered player.
//
// The simulation itself lives in cape_cloth.hpp (a Verlet grid, no game
// symbols). This module owns the game side of it: it hooks LevelRenderer::
// renderLevel -- the same hook the Hitbox module uses, and the preloader chains
// detours on one target, so both see every frame -- and per frame it
//
//   1. collects the local player plus the nearby players,
//   2. rebuilds each cape's top edge from that player's feet position and yaw,
//   3. advances the cloth with the frame time, and
//   4. hands the resulting quads to the game's own Tessellator, so the cape is
//      transformed by the same matrices the level was drawn with and can never
//      slide off the player it belongs to.
//
// Nothing in the game is modified: the vanilla cape is left alone and the cloth
// is purely additive geometry.
//
// The render path deliberately reuses only what the shipped Hitbox module
// already proves on a device every frame: position-plus-vertex-color vertices
// with no texture coordinates, drawn through the "selection_box" material (or
// the LevelRendererPlayer's own overlay material when that name is missing).
// The UI materials are not used -- they belong to the UI pass and their vertex
// format is not something this module supplies.
class CapePhysicsModule final : public Module {
public:
    CapePhysicsModule();
    ~CapePhysicsModule() override;

    void onInit() override;
    void onEnable() override;
    void onDisable() override;
    void loadConfig(const nlohmann::json& j) override;
    void saveConfig(nlohmann::json& j) override;

    // --- Menu settings -----------------------------------------------------
    // Every key below is read back by the in-game mod menu through
    // saveConfig(), so the types double as the widget types (bool = toggle,
    // float = slider, "#RRGGBB" = color picker).

    // Nearby players other than the local one.
    bool showOnPlayers = true;
    // The local player's own cape. It sits behind the camera in first person,
    // so it is only worth drawing once the camera has pulled away.
    bool showLocal = true;
    // Also simulate and draw the local cape in first person. Off by default:
    // it is out of view unless the player turns the camera back over the
    // shoulder, and skipping it saves the simulation entirely.
    bool showFirstPerson = false;

    // Cloth tint, "#RRGGBB". Alpha comes from capeOpacity instead, matching how
    // the other modules handle their color pickers.
    std::string capeColor = "#FFD23F";
    // capeColor parsed, refreshed by loadConfig. The render thread reads only
    // this: the menu rewrites the std::string on the UI thread while the level
    // is rendering, and reading that string concurrently would be a data race.
    std::atomic<std::uint32_t> capeColorRgb{0xFFD23Fu};

    float capeOpacity = 0.95f;
    // Uniform size multiplier for width, length and the body radius.
    float capeScale = 1.0f;
    // Cells across the back; the grid is taller than it is wide, like a cape.
    int clothDetail = 6;

    // --- Simulation --------------------------------------------------------
    float gravity = 14.0f;
    // Air drag in 1/s. This is the setting that decides how much the cape
    // streams behind a sprinting player and how hard it flies up on a fall.
    float airDrag = 1.6f;
    float windStrength = 2.0f;
    int simIterations = 5;

    // Rendered cape dimensions in blocks, before capeScale. A vanilla cape is
    // 10x16 pixels, i.e. 0.625 x 1.0 blocks.
    static constexpr float kCapeWidth = 0.62f;
    static constexpr float kCapeLength = 1.0f;
    // Shoulder height, as a fraction of the actor's collision-box height
    // (1.8 for a player).
    static constexpr float kAttachHeight = 0.82f;
    // How far behind the body axis the cape hangs, in blocks before
    // capeScale. This is also the radius of the body cylinder the cloth
    // collides with, so the pinned top edge and the free rows below it agree
    // on where the back of the body is -- pin the cape closer than the
    // cylinder and the cloth kinks as the solver pushes it back out.
    static constexpr float kBackOffset = 0.26f;

    // Refreshes capeColorRgb from capeColor.
    void syncCachedColor();

private:
    bool mHookInstalled = false;
    void* mRenderLevelTarget = nullptr;
};
