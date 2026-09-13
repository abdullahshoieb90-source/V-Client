#pragma once

#include "../Module.hpp"
#include "cape_bridge.hpp"
#include "cape_cloth.hpp"

#include <chrono>
#include <string>
#include <string_view>
#include <vector>

// Cape Physics: replaces Bedrock's own cape motion with a Verlet cloth
// simulation, by taking over the vertex array the game renders the cape from.
//
// The module deliberately owns no rendering and patches no code: it reads the
// cape vertices the game just computed for this tick, steps the cloth in
// cape_cloth.hpp, and writes the free (non-sewn) vertices back. Everything
// game-specific -- which array belongs to the cape, how big the mesh is, which
// row is pinned to the shoulders, whether the numbers are world or model
// space -- is inferred at runtime and re-validated every tick, so the failure
// mode of a game update is "cape physics silently stops and the cape goes back
// to vanilla", never "the game crashes".
class CapePhysicsModule : public Module {
public:
    CapePhysicsModule();

    void onInit() override;
    void onEnable() override;
    void onDisable() override;
    void onFrame() override;

    // Called for every local-player tick while the module is enabled. Public
    // because the event subscription in onInit() is a free lambda, matching how
    // the Hitbox module reaches its module instance.
    void onTick(void* player);

    // The preset and the vertex-layout selector are Choice controls in the
    // launcher's config screen. The legacy menu can only offer them as a
    // free-text field, and a mistyped preset name is a settings screen that
    // looks broken, so they are registered with the modern one only.
    bool showInLegacyMenu(std::string_view key) const override {
        return key != "capePreset" && key != "capeStrideMode";
    }

    void loadConfig(const nlohmann::json& j) override;
    void saveConfig(nlohmann::json& j) override;
    bool onMenuConfigChanged(std::string_view key, std::string_view value) override;

    // The launcher's config screen is built from this schema, so every value
    // here also documents itself in the menu. Sliders carry the same ranges the
    // solver clamps to (Params::clampToSafeRanges), because a slider that can
    // reach past what the module honours is a slider that lies.
    void onMenuRegistered() override;

    // Preset selector. Everything except "Custom" rewrites the sliders below,
    // which is why the sliders are the source of truth and the preset is only a
    // starting point (same model the game's own video options use).
    std::string capePreset = "Flowing";

    float capeGravity = 22.0f;
    float capeAirflow = 1.0f;
    float capeAirDensity = 1.4f;
    float capeWind = 0.0f;
    float capeWindDirection = 0.0f; // degrees, 0 = north (-Z), 90 = east (+X)
    float capeTurbulence = 0.45f;
    float capeGustSpeed = 1.3f;
    float capeMomentum = 0.92f;
    float capeStiffness = 0.85f;
    float capeMaxStretch = 1.30f;
    float capeMaxDeviation = 1.6f;
    int capeIterations = 3;
    int capeSubstepHz = 120;

    bool capeCollideWithBody = true;
    // Escape hatch for a build whose model transform rotates the opposite way:
    // mirrors the gravity vector inside model-local space.
    bool capeInvertLocalGravity = false;

    // 0 = locate the vertex array by shape scan (default). A nonzero value pins
    // the libc++ std::vector header offset found inside the Player object, which
    // the debug overlay prints once the scan succeeds; testers use it to confirm
    // a found offset is stable across sessions before it is documented.
    int capeVectorOffset = 0;

    // Which vertex layout to accept when several fit. "Auto" prefers
    // {position, previous} (24 bytes per vertex) and falls back to position-only
    // (12); pinning one is the other half of the verification loop, because a
    // single frame of floats cannot always tell the two apart (see
    // cape_bridge.hpp). A cape that only updates in steps, or that jumps every
    // other vertex, is the scan having chosen the other one.
    std::string capeStrideMode = "Auto";

    // Also write the "previous" slot of a stride-24 array. Off by default: it
    // makes the game interpolate our motion smoothly, but on a build whose
    // array is really position-only that extra 12 bytes belongs to the next
    // vertex, so it is the kind of thing to turn on once the overlay has been
    // checked against the game, not before.
    bool capeWritePrevious = false;

    // Bedrock updates the cape in its own tick, which is when this module writes.
    // If a build turns out to refresh the array during the render pass instead,
    // the game would overwrite us before it draws, and re-committing once per
    // frame is what a tester needs to know that. Costs one array copy per frame;
    // off by default.
    bool capeRecommitEachFrame = false;

    // Verification HUD: which space the array was classified as, the vertex
    // count, and how many vertices were written this tick. Off by default.
    bool capeDebugOverlay = false;

private:
    struct Target {
        void* player = nullptr;
        capebridge::Layout layout;
        capephysics::Cloth cloth;
        capephysics::SpaceTracker space;
        std::vector<char> pinned;
        std::vector<capephysics::Vec3> vertices;
        int failures = 0;
        int ticksSinceSearch = 0;
        int ticksWithoutVerdict = 0;
        int writtenVertices = 0;
        int simulatedTicks = 0;
        int searchedTicks = 0;
    };

    int capeStrideFilter() const;

    void commitTarget();
    void resetTarget();
    void rebuildParams();
    bool ensureLayout(Target& target, capephysics::Vec3 actorPosition);
    void publishOverlay();

    capephysics::Params mParams;
    Target mTarget;
    // Shape of the cloth relative to its own shoulder line on the previous tick.
    // Translation-invariant on purpose, see the continuity note in the .cpp.
    std::vector<capephysics::Vec3> mRelativeReference;
    int mContinuityStrikes = 0;
    std::chrono::steady_clock::time_point mLastTickAt{};
    bool mHaveLastTick = false;
    std::chrono::steady_clock::time_point mLastOverlayAt{};
    bool mOverlayPublished = false;
    // What the scan considered before it picked, for the overlay and logcat.
    std::vector<capebridge::Candidate> mCandidates;
    bool mLoggedResult = false;
};
