// Host check for the Cape Physics module.
//
// This is NOT part of the Gradle/CMake build -- it has a main() and is not in
// VMODS_SOURCES. It exists so the cape solver and the render path can be
// exercised on a workstation, without an Android device or the NDK.
//
// Build and run (needs a C++20 compiler and the nlohmann/json single header):
//
//   cd app/src/main/cpp
//   g++ -std=c++20 -O1 -Wall -Wextra -Wno-unused-parameter
//       -I vmods/include -I vmods/src -I preloader/include
//       -I /path/to/nlohmann-json/single_include
//       -o /tmp/cape_physics_check vmods/tests/cape_physics_check.cpp
//   /tmp/cape_physics_check        # exits non-zero when a check fails
//
// (The five g++ lines are one command; they are split here without
// continuations so the block stays a plain comment.)
//
// How it works: it unity-includes the real module translation unit, so the
// anonymous-namespace functions (updateCape / renderLevelHook) and the module's
// resolved function pointers can be driven directly. The only stubs are the
// signature resolver (returns 0, i.e. "nothing resolved") and the preloader
// hook entry points; everything else -- the solver, the config round-trip, the
// Tessellator calls -- is the shipped code. Actors, the ScreenContext and the
// LevelRenderer are plain byte buffers with pointers written at the offsets
// from include/bedrocktools/sdk/offsets, so a wrong offset fails loudly here
// rather than on a device.
//
// What it covers:
//   A. cape::Cloth solver: settling, pinned collar, rest lengths, determinism,
//      survival of a 2 s lag spike.
//   B. the render hook: geometry emitted, vertex count matching what was
//      declared to Tessellator::begin, double-sided quads, shoulder height,
//      cape length, first-person behaviour, nearby players, shading buckets.
//   C. motion response: the cape hangs behind the back, trails a sprint and
//      lifts, and never ends up inside the body cylinder.
//   D. settings: capeScale, the config JSON round-trip and clamping of
//      hand-edited values.
//   E. stability: free fall to terminal velocity, sprint, spinning in place, a
//      live change of the cloth resolution and both ends of the scale slider.
#include <bedrocktools/memory/Signatures.hpp>
#include <pl/memory/Hook.hpp>

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

// --- Stubs for the symbols the module resolves at run time -------------------
namespace bedrocktools::memory {
BEDROCKTOOLS_API bool resolveAll(std::string_view) { return true; }
BEDROCKTOOLS_API std::uintptr_t resolve(SignatureId) { return 0; }
} // namespace bedrocktools::memory

namespace bedrocktools::events {
class EventBus;
}

namespace pl::memory {
PL_EXPORT int hook(FuncPtr, FuncPtr, FuncPtr* original, HookPriority) {
    if (original) *original = nullptr;
    return 0;
}
PL_EXPORT bool unhook(FuncPtr, FuncPtr) { return true; }
} // namespace pl::memory

// --- The module under test ---------------------------------------------------
#include <bedrocktools/events/EventBus.hpp>
namespace bedrocktools::events {
BEDROCKTOOLS_API EventBus& bus() {
    static EventBus instance;
    return instance;
}
} // namespace bedrocktools::events

#include "modules/visual/capephysics.cpp"

namespace {

int g_failures = 0;
int g_checks = 0;

void check(bool condition, const std::string& what) {
    ++g_checks;
    std::printf("%s  %s\n", condition ? "PASS" : "FAIL", what.c_str());
    if (!condition) ++g_failures;
}

void checkNear(float actual, float expected, float tolerance, const std::string& what) {
    const bool ok = std::fabs(actual - expected) <= tolerance;
    ++g_checks;
    std::printf("%s  %s (got %.4f, expected %.4f +/- %.4f)\n", ok ? "PASS" : "FAIL", what.c_str(),
                actual, expected, tolerance);
    if (!ok) ++g_failures;
}

// --- Recording tessellator ---------------------------------------------------
struct Vertex {
    float x, y, z;
};
std::vector<Vertex> g_vertices;
std::vector<std::array<float, 4>> g_colors;
int g_declaredVertices = 0;
int g_flushes = 0;

void stubBegin(void*, void*, int, int vertexCount, int) { g_declaredVertices += vertexCount; }
void stubColor(void*, float r, float g, float b, float a) { g_colors.push_back({r, g, b, a}); }
void stubVertex(void*, float x, float y, float z) { g_vertices.push_back({x, y, z}); }
void stubRender(void*, void*, void*, char*) { ++g_flushes; }

// --- Fake game structures ----------------------------------------------------
struct FakeActor {
    std::vector<std::uint8_t> actor;
    std::vector<std::uint8_t> stateVector;
    std::vector<std::uint8_t> shape;
    std::vector<std::uint8_t> rotation;

    FakeActor(float minX, float minY, float minZ, float width, float height, float yaw,
              std::uint32_t categories)
        : actor(4096, 0), stateVector(64, 0), shape(64, 0), rotation(16, 0) {
        namespace o = bedrocktools::sdk::offsets;

        bedrocktools::sdk::AABB aabb{{minX, minY, minZ},
                                     {minX + width, minY + height, minZ + width}};
        std::memcpy(shape.data() + o::AABBShapeComponent::mAABB, &aabb, sizeof(aabb));

        const std::uintptr_t shapePtr = (std::uintptr_t)shape.data();
        std::memcpy(stateVector.data() + o::BuiltInActorComponents::mAABBShapeComponent, &shapePtr,
                    sizeof(shapePtr));

        const std::uintptr_t statePtr = (std::uintptr_t)stateVector.data();
        std::memcpy(actor.data() + o::Actor::mStateVectorComponent, &statePtr, sizeof(statePtr));

        const std::uintptr_t rotPtr = (std::uintptr_t)rotation.data();
        std::memcpy(actor.data() + o::Actor::mActorRotationComponent, &rotPtr, sizeof(rotPtr));

        const bedrocktools::sdk::Vec2 rot{0.0f, yaw};
        std::memcpy(rotation.data(), &rot, sizeof(rot));

        std::memcpy(actor.data() + o::Actor::mCategories, &categories, sizeof(categories));
    }

    void* ptr() const { return (void*)actor.data(); }
};

struct FakeFrame {
    std::vector<std::uint8_t> screenContext;
    std::vector<std::uint8_t> colorHolder;
    std::vector<std::uint8_t> tessellator;
    std::vector<std::uint8_t> levelRenderer;
    std::vector<std::uint8_t> levelRendererPlayer;
    std::vector<std::uint8_t> material;

    FakeFrame(float camX, float camY, float camZ)
        : screenContext(4096, 0), colorHolder(64, 0), tessellator(64, 0), levelRenderer(8192, 0),
          levelRendererPlayer(8192, 0), material(64, 0) {
        namespace o = bedrocktools::sdk::offsets;

        const float cam[3] = {camX, camY, camZ};
        std::memcpy(levelRendererPlayer.data() + o::LevelRendererPlayer::mCamPos, cam, sizeof(cam));

        const std::uintptr_t materialPtr = (std::uintptr_t)material.data();
        std::memcpy(levelRendererPlayer.data() + o::LevelRendererPlayer::mSelectionOverlayMaterial,
                    &materialPtr, sizeof(materialPtr));

        const std::uintptr_t lrpPtr = (std::uintptr_t)levelRendererPlayer.data();
        std::memcpy(levelRenderer.data() + o::LevelRenderer::mLevelRendererPlayer, &lrpPtr,
                    sizeof(lrpPtr));

        const std::uintptr_t tessPtr = (std::uintptr_t)tessellator.data();
        std::memcpy(screenContext.data() + o::ScreenContext::mTessellator, &tessPtr, sizeof(tessPtr));

        const std::uintptr_t colorPtr = (std::uintptr_t)colorHolder.data();
        std::memcpy(screenContext.data() + o::ScreenContext::mColorHolder, &colorPtr,
                    sizeof(colorPtr));
        float white[4] = {1.0f, 1.0f, 1.0f, 1.0f};
        std::memcpy(colorHolder.data(), white, sizeof(white));
    }

    void* context() const { return (void*)screenContext.data(); }
    void* renderer() const { return (void*)levelRenderer.data(); }
    const float* color() const { return (const float*)colorHolder.data(); }
};

} // namespace

int main() {
    std::printf("== Cape Physics host harness ==\n\n");

    // ------------------------------------------------------------------
    // A. Solver unit behaviour
    // ------------------------------------------------------------------
    std::printf("-- cape::Cloth solver --\n");
    {
        cape::Cloth cloth;
        cloth.resize(6, 10, 0.62f, 1.0f);
        const bedrocktools::sdk::Vec3 left{-0.31f, 1.48f, 0.0f};
        const bedrocktools::sdk::Vec3 right{0.31f, 1.48f, 0.0f};
        check(!cloth.seeded(), "advance() before seeding does nothing");
        cloth.resetFromTopRow(left, right);
        check(cloth.seeded() && cloth.particleCount() == 60, "grid is 6x10 = 60 particles");

        cape::ClothFrame frame;
        frame.dt = 1.0f / 60.0f;
        frame.gravity = 14.0f;
        frame.iterations = 5;
        for (int i = 0; i < 180; ++i) cloth.advance(frame);

        float finite = 0.0f;
        float maxY = -1e30f;
        float minY = 1e30f;
        for (const auto& particle : cloth.particles()) {
            if (std::isfinite(particle.pos.x) && std::isfinite(particle.pos.y) &&
                std::isfinite(particle.pos.z)) {
                ++finite;
            }
            const float worldY = particle.pos.y + cloth.collar().y;
            maxY = std::max(maxY, worldY);
            minY = std::min(minY, worldY);
        }
        check(finite == 60.0f, "every particle stays finite after 3s of settling");
        checkNear(maxY, 1.48f, 0.001f, "top row stays pinned at the anchor height");
        checkNear(minY, 0.48f, 0.06f, "cloth hangs one cape length below the anchor");

        // Structural links must hold: neighbouring particles stay close to the
        // rest length even after the cloth has swung.
        float worst = 0.0f;
        for (int row = 0; row < cloth.rows(); ++row) {
            for (int column = 0; column < cloth.columns(); ++column) {
                if (column + 1 < cloth.columns()) {
                    const float d = cape::length(
                        cape::sub(cloth.worldAt(column + 1, row), cloth.worldAt(column, row)));
                    worst = std::max(worst, std::fabs(d - (0.62f / 5.0f)));
                }
                if (row + 1 < cloth.rows()) {
                    const float d =
                        cape::length(cape::sub(cloth.worldAt(column, row + 1), cloth.worldAt(column, row)));
                    worst = std::max(worst, std::fabs(d - (1.0f / 9.0f)));
                }
            }
        }
        check(worst < 0.02f, "rest lengths hold (worst deviation < 0.02 blocks)");

        // Determinism: the same inputs must give bit-identical output.
        cape::Cloth twin;
        twin.resize(6, 10, 0.62f, 1.0f);
        twin.resetFromTopRow(left, right);
        for (int i = 0; i < 180; ++i) twin.advance(frame);
        bool identical = true;
        for (std::size_t i = 0; i < cloth.particleCount(); ++i) {
            if (!(cloth.particles()[i].pos == twin.particles()[i].pos)) identical = false;
        }
        check(identical, "simulation is deterministic");

        // A 2 second freeze must not blow the solver up.
        cape::ClothFrame spike = frame;
        spike.dt = 2.0f;
        cloth.advance(spike);
        bool stillFinite = true;
        for (const auto& particle : cloth.particles()) {
            const bedrocktools::sdk::Vec3 world = cape::add(particle.pos, cloth.collar());
            if (!std::isfinite(world.x) || !std::isfinite(world.y) || !std::isfinite(world.z)) {
                stillFinite = false;
            }
        }
        check(stillFinite, "2s lag spike does not explode the cloth");
    }

    // ------------------------------------------------------------------
    // B. Module integration through the real render hook
    // ------------------------------------------------------------------
    std::printf("\n-- CapePhysicsModule via renderLevelHook --\n");

    CapePhysicsModule module;
    module.onInit();
    module.setMasterEnabled(true);
    check(module.enabled, "module enables");
    check(module.moduleId == "bedrocktoolsplus.Cape Physics", "module id is bedrocktoolsplus.Cape Physics");

    s_tessBegin = &stubBegin;
    s_tessColor = &stubColor;
    s_tessVertex = &stubVertex;
    s_renderMesh = &stubRender;

    // Player at the origin facing +Z (yaw 0 => forward (0,0,1), so the cape
    // hangs towards -Z).
    FakeActor local(-0.3f, 0.0f, -0.3f, 0.6f, 1.8f, 0.0f,
                    bedrocktools::sdk::offsets::ActorCategories::IsPlayer);
    FakeFrame frame(0.0f, 1.6f, 4.0f);

    // The render hook works from the tick thread's sample of the local player
    // and rejects a sample older than 0.5 s, so every driven frame is preceded
    // by a tick -- the real game ticks at 20 Hz and renders faster than that.
    auto renderFrame = [&](FakeFrame& target) {
        onLocalPlayerTick(local.ptr());
        renderLevelHook(target.renderer(), target.context(), nullptr);
    };

    // Let the cloth settle first; the counting assertions below describe a
    // single frame, so the recorders are cleared for the last one only. The
    // gusts are off so "flat" really is flat.
    module.windStrength = 0.0f;
    for (int i = 0; i < 119; ++i) renderFrame(frame);
    g_vertices.clear();
    g_declaredVertices = 0;
    g_colors.clear();
    g_flushes = 0;
    renderFrame(frame);

    check(!g_vertices.empty(), "hook emits cape geometry");
    check(g_flushes > 0, "mesh is flushed through MeshHelpers::renderMeshImmediately");
    check((int)g_vertices.size() == g_declaredVertices,
          "vertex count handed to Tessellator::begin matches the vertices emitted");
    check((int)g_vertices.size() % 8 == 0, "vertices come in double-sided quads (8 per cell)");
    check(g_vertices.size() == 5 * 9 * 8, "6x10 grid produces 5x9 cells = 360 vertices");
    check(g_flushes == 1, "the cape layer is one mesh flush");
    check(g_colors.size() >= 1 && g_colors.size() <= (std::size_t)kShadeSteps,
          "cloth is split into at most kShadeSteps brightness groups");
    // A cape that has settled is (almost) a flat sheet, so it needs one or two
    // brightness groups -- the middle column rests exactly on the body
    // cylinder, which keeps a hair of jitter alive.
    std::printf("      brightness groups while settled: %zu\n", g_colors.size());
    check(g_colors.size() <= 2, "a settled cape is drawn almost flat (<= 2 brightness groups)");
    module.windStrength = 2.0f;

    bool allFinite = true;
    float minY = 1e30f, maxY = -1e30f, minZ = 1e30f;
    for (const Vertex& v : g_vertices) {
        if (!std::isfinite(v.x) || !std::isfinite(v.y) || !std::isfinite(v.z)) allFinite = false;
        const float worldY = v.y + 1.6f;
        const float worldZ = v.z + 4.0f;
        minY = std::min(minY, worldY);
        maxY = std::max(maxY, worldY);
        minZ = std::min(minZ, worldZ);
    }
    check(allFinite, "no NaN/Inf in the emitted vertices");
    checkNear(maxY, 1.8f * CapePhysicsModule::kAttachHeight, 0.02f,
              "top edge sits at the shoulder height (1.8 * 0.82)");
    checkNear(minY, 1.8f * CapePhysicsModule::kAttachHeight - CapePhysicsModule::kCapeLength, 0.10f,
              "cape hangs its full length below the shoulders");
    check(minZ < -CapePhysicsModule::kBackOffset * 0.5f,
          "cape hangs behind the player (negative Z when facing +Z)");

    const float* colorAfter = frame.color();
    check(colorAfter[0] == 1.0f && colorAfter[3] == 1.0f, "screen color holder is restored");

    // A nearby player gets a cape too, via the fetchNearbyActors path.
    FakeActor other(5.0f - 0.3f, 0.0f, 5.0f - 0.3f, 0.6f, 1.8f, 90.0f,
                    bedrocktools::sdk::offsets::ActorCategories::IsPlayer);
    static DistanceSortedActor nearby[1];
    nearby[0] = DistanceSortedActor{other.ptr(), 7.0f, 0.0f};
    s_actorFetchNearby = [](void*, void*, int) -> ActorVec {
        return ActorVec{nearby, nearby + 1, nearby + 1};
    };

    g_vertices.clear();
    g_declaredVertices = 0;
    g_flushes = 0;
    renderFrame(frame);
    check(g_vertices.size() == 2 * 5 * 9 * 8, "local + one nearby player = two capes drawn");
    check(g_flushes == 1, "both capes share a single mesh flush");
    s_actorFetchNearby = nullptr;

    // First person hides the local cape unless the user asks for it.
    module.showFirstPerson = false;
    FakeFrame firstPerson(0.0f, 1.62f, 0.0f);
    g_vertices.clear();
    renderFrame(firstPerson);
    check(g_vertices.empty(), "local cape is skipped in first person by default");
    module.showFirstPerson = true;
    g_vertices.clear();
    renderFrame(firstPerson);
    check(!g_vertices.empty(), "showFirstPerson brings the local cape back");

    // A deformed cape has to come out with several brightness groups, or the
    // folds are invisible and the cloth reads as cardboard. Driven through
    // updateCape with a fixed step, because the render hook's own timing comes
    // from the wall clock and would make the assertion flaky.
    module.showFirstPerson = false;
    FakeActor walker(-0.3f, 0.0f, -0.3f, 0.6f, 1.8f, 0.0f,
                     bedrocktools::sdk::offsets::ActorCategories::IsPlayer);
    s_capes.clear();
    s_time = 0.0f;
    // The module desyncs each cape's gusts by deriving a phase from the actor
    // pointer, so on a host run that phase is a different heap address every
    // time -- which made the fold assertion below pass or fail on ASLR alone.
    // This check is about shading, so pin the phase instead of inheriting it.
    s_capes[walker.ptr()].gustPhase = 1.7f;
    for (int i = 1; i <= 120; ++i) {
        bedrocktools::sdk::AABB moved{{-0.3f, 0.0f, -0.3f + 0.08f * i},
                                      {0.3f, 1.8f, 0.3f + 0.08f * i}};
        std::memcpy(walker.shape.data() + bedrocktools::sdk::offsets::AABBShapeComponent::mAABB,
                    &moved, sizeof(moved));
        s_time += 1.0f / 60.0f;
        updateCape(walker.ptr(), snapshotSettings(module), 1.0f / 60.0f);
    }
    {
        const cape::Cloth& cloth = s_capes[walker.ptr()].cloth;
        float minFacing = 1e30f;
        float maxFacing = -1e30f;
        std::vector<bool> used(kShadeSteps, false);
        int cells = 0;
        for (int row = 0; row + 1 < cloth.rows(); ++row) {
            for (int column = 0; column + 1 < cloth.columns(); ++column) {
                const Vec3 a = cloth.worldAt(column, row);
                const Vec3 b = cloth.worldAt(column + 1, row);
                const Vec3 d = cloth.worldAt(column, row + 1);
                const Vec3 normal = cape::cross(cape::sub(b, a), cape::sub(d, a));
                const float len = cape::length(normal);
                if (len < 1e-6f) continue;
                const float facing = std::fabs(cape::dot(normal, kLightDir)) / len;
                minFacing = std::min(minFacing, facing);
                maxFacing = std::max(maxFacing, facing);
                used[std::clamp((int)(facing * kShadeSteps), 0, kShadeSteps - 1)] = true;
                ++cells;
            }
        }
        const int distinct = (int)std::count(used.begin(), used.end(), true);
        std::printf("      moving cape: %d cells, facing %.3f..%.3f, %d distinct brightness groups\n",
                    cells, minFacing, maxFacing, distinct);
        check(cells == 45, "every cell of the moving cape is drawable");
        check(maxFacing - minFacing > 0.05f, "the moving cape's cells face different directions (folds)");
        check(distinct >= 2, "the folds fall into more than one brightness group");
    }

    // ------------------------------------------------------------------
    // C. Physics response: a running player drags the cape behind them
    // ------------------------------------------------------------------
    std::printf("\n-- motion response (updateCape) --\n");
    module.showFirstPerson = false;
    FakeActor runner(-0.3f, 0.0f, -0.3f, 0.6f, 1.8f, 0.0f,
                     bedrocktools::sdk::offsets::ActorCategories::IsPlayer);
    s_capes.clear();
    s_time = 0.0f;

    auto bottomCenter = [&](void* actor) {
        const auto& state = s_capes[actor];
        const cape::Cloth& cloth = state.cloth;
        const int lastRow = cloth.rows() - 1;
        const int midColumn = cloth.columns() / 2;
        return cloth.worldAt(midColumn, lastRow);
    };

    for (int i = 0; i < 60; ++i) updateCape(runner.ptr(), snapshotSettings(module), 1.0f / 60.0f);
    const bedrocktools::sdk::Vec3 standing = bottomCenter(runner.ptr());
    // The tail rests against the body cylinder (radius kBackOffset) and the
    // flutter biases it a little further out, since the cylinder only ever
    // pushes outward. Both bounds matter: too close and the cape is inside the
    // body, too far and it floats off the player's back.
    check(standing.z < -CapePhysicsModule::kBackOffset * 0.85f &&
              standing.z > -CapePhysicsModule::kBackOffset * 1.8f,
          "standing cape hangs down just behind the back");
    std::printf("      standing tail z=%.3f (body cylinder radius %.2f)\n", standing.z,
                CapePhysicsModule::kBackOffset);

    // Move the player forward (+Z) at 5 m/s for a second, rewriting the AABB
    // each frame the way the game does.
    for (int i = 1; i <= 60; ++i) {
        bedrocktools::sdk::AABB moved{{-0.3f, 0.0f, -0.3f + 5.0f * (i / 60.0f)},
                                      {0.3f, 1.8f, 0.3f + 5.0f * (i / 60.0f)}};
        std::memcpy(runner.shape.data() + bedrocktools::sdk::offsets::AABBShapeComponent::mAABB,
                    &moved, sizeof(moved));
        updateCape(runner.ptr(), snapshotSettings(module), 1.0f / 60.0f);
    }
    const bedrocktools::sdk::Vec3 running = bottomCenter(runner.ptr());
    const float anchorZ = 5.0f - CapePhysicsModule::kBackOffset;
    check(running.z < anchorZ - 0.25f,
          "running forward drags the cape tail backwards (lag behind the anchor)");
    check(running.y > standing.y - 0.05f,
          "the dragged cape lifts instead of sinking through the legs");
    std::printf("      tail: standing z=%.3f, running z=%.3f (anchor z=%.3f), y=%.3f -> %.3f\n",
                standing.z, running.z, anchorZ, standing.y, running.y);

    // Body collision: nothing may end up inside the 0.26-block body cylinder.
    bool insideBody = false;
    const auto& state = s_capes[runner.ptr()];
    for (const auto& particle : state.cloth.particles()) {
        const bedrocktools::sdk::Vec3 world =
            cape::add(particle.pos, state.cloth.collar());
        const float radial = std::sqrt(world.x * world.x + world.z * world.z);
        if (world.y > 0.0f && world.y < 1.5f && radial < 0.20f) insideBody = true;
    }
    check(!insideBody, "no cloth particle ends up inside the body cylinder");

    // ------------------------------------------------------------------
    // D. Settings reach the simulation / config round-trip
    // ------------------------------------------------------------------
    std::printf("\n-- settings and config --\n");
    module.capeScale = 2.0f;
    s_capes.clear();
    updateCape(runner.ptr(), snapshotSettings(module), 1.0f / 60.0f);
    const auto& scaled = s_capes[runner.ptr()];
    checkNear(scaled.cloth.worldAt(0, 0).y, 1.8f * CapePhysicsModule::kAttachHeight * 2.0f, 0.02f,
              "capeScale raises the attachment point");
    checkNear(cape::length(cape::sub(scaled.cloth.worldAt(scaled.cloth.columns() - 1, 0),
                                     scaled.cloth.worldAt(0, 0))),
              CapePhysicsModule::kCapeWidth * 2.0f, 0.01f, "capeScale widens the top edge");

    module.capeScale = 1.0f;
    module.capeColor = "#3366FF";
    module.syncCachedColor();
    module.capeOpacity = 0.4f;
    module.clothDetail = 10;
    module.simIterations = 9;
    module.gravity = 22.0f;
    module.airDrag = 3.25f;
    module.windStrength = 7.0f;
    nlohmann::json saved;
    module.saveConfig(saved);
    check(saved["capeColor"] == "#3366FF", "capeColor is saved as #RRGGBB");
    check(saved["clothDetail"] == 10 && saved["simIterations"] == 9, "int settings are saved as ints");

    CapePhysicsModule restored;
    restored.loadConfig(saved);
    check(restored.capeColor == "#3366FF" && std::fabs(restored.capeOpacity - 0.4f) < 1e-5f &&
              restored.clothDetail == 10 && restored.simIterations == 9 &&
              std::fabs(restored.gravity - 22.0f) < 1e-4f &&
              std::fabs(restored.airDrag - 3.25f) < 1e-4f &&
              std::fabs(restored.windStrength - 7.0f) < 1e-4f,
          "config round-trips through JSON");

    // Out-of-range values coming from a hand-edited config are clamped.
    nlohmann::json hostile = {{"capeScale", 99.0f}, {"clothDetail", 999},
                              {"simIterations", -5}, {"gravity", 1e9f},
                              {"airDrag", 1e6f}, {"capeOpacity", 0.0f}};
    CapePhysicsModule clamped;
    clamped.loadConfig(hostile);
    check(clamped.capeScale <= 5.0f && clamped.clothDetail <= 14 && clamped.simIterations >= 1 &&
              clamped.gravity <= 40.0f && clamped.airDrag <= 5.0f && clamped.capeOpacity >= 0.05f,
          "hostile config values are clamped on load");

    // ------------------------------------------------------------------
    // E. Stability under the motions a player actually performs
    // ------------------------------------------------------------------
    std::printf("\n-- stability scenarios --\n");

    auto farthestFromCollar = [](const cape::Cloth& cloth) {
        float farthest = 0.0f;
        for (const auto& particle : cloth.particles()) {
            const bedrocktools::sdk::Vec3 world = cape::add(particle.pos, cloth.collar());
            farthest = std::max(farthest, cape::length(cape::sub(world, cloth.collar())));
        }
        return farthest;
    };
    auto particlesFinite = [](const cape::Cloth& cloth) {
        for (const auto& particle : cloth.particles()) {
            const bedrocktools::sdk::Vec3 world = cape::add(particle.pos, cloth.collar());
            if (!std::isfinite(world.x) || !std::isfinite(world.y) || !std::isfinite(world.z)) {
                return false;
            }
        }
        return true;
    };
    auto setBox = [](FakeActor& actor, float x, float y, float z) {
        bedrocktools::sdk::AABB box{{x - 0.3f, y, z - 0.3f}, {x + 0.3f, y + 1.8f, z + 0.3f}};
        std::memcpy(actor.shape.data() + bedrocktools::sdk::offsets::AABBShapeComponent::mAABB, &box,
                    sizeof(box));
    };
    auto setYaw = [](FakeActor& actor, float yaw) {
        bedrocktools::sdk::Vec2 rotation{0.0f, yaw};
        std::memcpy(actor.rotation.data(), &rotation, sizeof(rotation));
    };
    // The cloth must never stretch: a vanilla cape is 1.0 block long, so no
    // particle may end up further from the collar than that plus a little slack
    // for the solver's tolerance.
    auto scenario = [&](const char* label, FakeActor& actor, float limit) {
        const auto& cloth = s_capes[actor.ptr()].cloth;
        const float farthest = farthestFromCollar(cloth);
        check(particlesFinite(cloth) && farthest <= limit,
              std::string(label) + " keeps the cape attached");
        std::printf("      %-24s farthest particle %.3f blocks (limit %.2f)\n", label, farthest,
                    limit);
    };

    FakeActor stress(-0.3f, 0.0f, -0.3f, 0.6f, 1.8f, 0.0f,
                     bedrocktools::sdk::offsets::ActorCategories::IsPlayer);
    module.clothDetail = 6;
    module.capeScale = 1.0f;

    // Free fall for 4 s, accelerating to Bedrock's terminal velocity.
    s_capes.clear();
    {
        float y = 60.0f;
        float speed = 0.0f;
        for (int i = 0; i < 240; ++i) {
            speed = std::min(speed + 32.0f / 60.0f, 78.0f);
            y -= speed / 60.0f;
            setBox(stress, 0.0f, y, 0.0f);
            updateCape(stress.ptr(), snapshotSettings(module), 1.0f / 60.0f);
        }
    }
    scenario("free fall (4 s)", stress, 1.6f);

    // Sprint at 8 m/s for 3 s.
    s_capes.clear();
    for (int i = 0; i < 180; ++i) {
        setBox(stress, 0.0f, 0.0f, 8.0f * (i / 60.0f));
        updateCape(stress.ptr(), snapshotSettings(module), 1.0f / 60.0f);
    }
    scenario("sprint 8 m/s (3 s)", stress, 1.6f);

    // Spin in place at 360 deg/s for 2 s.
    s_capes.clear();
    for (int i = 0; i < 120; ++i) {
        setYaw(stress, 360.0f * (i / 60.0f));
        updateCape(stress.ptr(), snapshotSettings(module), 1.0f / 60.0f);
    }
    scenario("spin 360 deg/s (2 s)", stress, 2.0f);

    // The menu can change the grid resolution while the cape is in flight.
    module.clothDetail = 12;
    for (int i = 0; i < 60; ++i) updateCape(stress.ptr(), snapshotSettings(module), 1.0f / 60.0f);
    scenario("cloth detail 6 -> 12", stress, 2.0f);
    check(s_capes[stress.ptr()].cloth.particleCount() == 12u * 19u,
          "the rebuilt grid is 12x19");
    module.clothDetail = 6;

    // Both ends of the scale slider.
    for (float scale : {0.1f, 5.0f}) {
        module.capeScale = scale;
        s_capes.clear();
        for (int i = 0; i < 120; ++i) updateCape(stress.ptr(), snapshotSettings(module), 1.0f / 60.0f);
        scenario(scale < 1.0f ? "capeScale 0.1 (min)" : "capeScale 5.0 (max)", stress,
                 1.6f * scale + 0.4f);
    }
    module.capeScale = 1.0f;

    // onDisable runs on the menu thread, so it must not free cloth state the
    // render thread owns: it flags a reset that the next frame performs.
    // ------------------------------------------------------------------
    // F. Hostile input: the cases that take the game process down
    // ------------------------------------------------------------------
    // Section D constructed two throwaway CapePhysicsModule objects, and the
    // module publishes itself to the render hook from its constructor -- so
    // their destructors left the hook with no module at all. Point it back at
    // the instance under test, exactly as the module registry would.
    g_module = &module;
    std::printf("\n-- hostile input --\n");
    module.setMasterEnabled(true);
    s_resetRequested.store(false);
    s_capes.clear();

    auto countFrame = [&](FakeFrame& target) {
        g_vertices.clear();
        g_declaredVertices = 0;
        g_flushes = 0;
        renderFrame(target);
        return g_vertices.size();
    };
    // Same, but without ticking first -- the only way to prove that an
    // invalidated sample stays invalid instead of being refreshed on the spot.
    auto countFrameWithoutTick = [&](FakeFrame& target) {
        g_vertices.clear();
        g_declaredVertices = 0;
        g_flushes = 0;
        renderLevelHook(target.renderer(), target.context(), nullptr);
        return g_vertices.size();
    };

    // A null actor straight from the event bus.
    onLocalPlayerTick(nullptr);
    check(!s_havePlayer, "a null player pointer is not accepted as a sample");
    check(countFrameWithoutTick(frame) == 0, "no geometry is drawn for a null player");

    // An actor whose collision box is NaN -- what a recycled or half-written
    // actor reads as. It must never reach the solver or the vertex buffer.
    FakeActor corrupt(-0.3f, 0.0f, -0.3f, 0.6f, 1.8f, 0.0f,
                      bedrocktools::sdk::offsets::ActorCategories::IsPlayer);
    {
        const float nan = std::nanf("");
        bedrocktools::sdk::AABB bad{{nan, 0.0f, -0.3f}, {0.3f, 1.8f, 0.3f}};
        std::memcpy(corrupt.shape.data() + bedrocktools::sdk::offsets::AABBShapeComponent::mAABB,
                    &bad, sizeof(bad));
    }
    onLocalPlayerTick(corrupt.ptr());
    check(!s_havePlayer, "a NaN collision box is rejected at sample time");
    check(countFrameWithoutTick(frame) == 0, "no geometry is drawn from a NaN collision box");

    // An actor with no state vector component at all.
    std::vector<std::uint8_t> bare(4096, 0);
    {
        std::uint32_t cat = bedrocktools::sdk::offsets::ActorCategories::IsPlayer;
        std::memcpy(bare.data() + bedrocktools::sdk::offsets::Actor::mCategories, &cat, sizeof(cat));
    }
    onLocalPlayerTick((void*)bare.data());
    check(!s_havePlayer, "an actor without a state vector component is rejected");

    // A valid player, but a sample the world has already outlived.
    onLocalPlayerTick(local.ptr());
    check(s_havePlayer, "a healthy player is accepted again");
    {
        std::lock_guard<std::mutex> lock(s_stateMutex);
        s_lastTickTime = std::chrono::steady_clock::now() - std::chrono::seconds(2);
    }
    g_vertices.clear();
    g_flushes = 0;
    // Deliberately NOT re-ticking: this is the leave-world case, where the tick
    // stops and the actor pointer goes stale.
    renderLevelHook(frame.renderer(), frame.context(), nullptr);
    check(g_vertices.empty(), "a stale player sample is not dereferenced or drawn");

    onLocalPlayerTick(local.ptr());
    check(countFrame(frame) > 0, "the cape comes back once the player ticks again");

    module.setMasterEnabled(false);
    check(!s_capes.empty(), "disabling does not free the capes from the menu thread");
    renderFrame(frame);
    check(s_capes.empty(), "the next rendered frame drops every simulated cape");

    std::printf("\n%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
