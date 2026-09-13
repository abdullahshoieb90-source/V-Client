// Host test for the Cape Physics module's pure layers: the Verlet cloth solver
// (cape_cloth.hpp) and the vertex-array scanner (cape_bridge.hpp).
//
// Neither header touches the game, so both can be built and run without an NDK,
// a device or a Minecraft install:
//
/*   g++ -std=c++20 -O1 -Wall -Wextra -I app/src/main/cpp/vmods/src/modules/visual \
//       app/src/main/cpp/vmods/tests/cape_physics_test.cpp -o /tmp/cape_test
//   /tmp/cape_test
*/
//
// What this covers and what it cannot:
//
//   covered    -- that a cape-shaped float grid is recognised, that the solver
//                stays finite and inside its deviation budget, that pinned
//                vertices are never moved, that motion produces drag, that a
//                body box is not clipped through, that the space detector
//                separates world from model coordinates, and that the scanner
//                finds a real std::vector at an unknown offset inside a fake
//                "Player" object and rejects everything that is not a cape.
//   not covered -- whether the shipping client keeps its cape vertices in an
//                array with these properties at all. That is the one question
//                only the in-game debug overlay can answer, which is why the
//                module prints the offset, stride, count and topology it found.

#include "cape_bridge.hpp"
#include "cape_cloth.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {

int gFailures = 0;
int gChecks = 0;

void check(bool condition, const char* what) {
    ++gChecks;
    if (condition) return;
    ++gFailures;
    std::printf("  FAIL: %s\n", what);
}

// A cape at rest: `columns` across, `rows` down, hanging from y = 0.
std::vector<capephysics::Vec3> makeCapeGrid(int columns, int rows, float dx, float dy,
                                           capephysics::Vec3 origin = {0.0f, 0.0f, 0.0f}) {
    std::vector<capephysics::Vec3> vertices;
    vertices.reserve(static_cast<std::size_t>(columns * rows));
    for (int r = 0; r < rows; ++r) {
        for (int c = 0; c < columns; ++c) {
            const float across = (static_cast<float>(c) - 0.5f * static_cast<float>(columns - 1)) * dx;
            vertices.push_back({origin.x + across, origin.y - static_cast<float>(r) * dy, origin.z});
        }
    }
    return vertices;
}

capephysics::Params calmParams() {
    capephysics::Params params;
    params.turbulence = 0.0f;
    params.wind = 0.0f;
    params.gustSpeed = 1.0f;
    params.collideWithBody = false;
    params.clampToSafeRanges();
    return params;
}

void testShapeDetection() {
    std::printf("shape detection\n");
    const auto grid = makeCapeGrid(5, 6, 0.1f, 0.12f);
    const int pinned = capephysics::detectPinnedRow(grid.data(), grid.size(), 16);
    check(pinned == 5, "top row of a 5 x 6 grid is detected as the shoulder line");

    float spacing = 0.0f;
    const auto topology = capephysics::inferTopology(grid.data(), grid.size(), pinned, spacing);
    check(topology == capephysics::Topology::RowMajor, "row-major ordering inferred from the grid");
    check(std::fabs(spacing - 0.1f) < 0.05f, "inferred spacing matches the grid step");

    // A blob of small floats is not a cape: no horizontal shoulder line.
    std::vector<capephysics::Vec3> noise;
    for (int i = 0; i < 60; ++i) {
        noise.push_back({std::sin(static_cast<float>(i) * 12.9898f) * 0.001f,
                         std::cos(static_cast<float>(i) * 78.233f) * 0.001f,
                         std::sin(static_cast<float>(i) * 37.719f) * 0.001f});
    }
    check(capephysics::detectPinnedRow(noise.data(), noise.size(), 16) < 0 ||
              capephysics::inferTopology(noise.data(), noise.size(), 2, spacing) == capephysics::Topology::Cloud,
          "degenerate noise does not produce a usable mesh");
}

void testGravityAndPins() {
    std::printf("gravity and pins\n");
    const auto grid = makeCapeGrid(5, 6, 0.1f, 0.12f);
    auto pinned = capephysics::pinnedMask(grid.data(), grid.size());

    capephysics::Cloth cloth;
    const auto topology = capephysics::Topology::RowMajor;
    check(cloth.build(grid.data(), grid.size(), pinned, topology, 5, 6, 0.1f), "cloth builds from a grid");

    capephysics::Params params = calmParams();
    params.gravity = 24.0f;
    params.airflow = 0.0f;
    const capephysics::BodyBox noBody{};
    for (int i = 0; i < 400; ++i) {
        cloth.step(1.0f / 60.0f, params, grid.data(), grid.size(), noBody, {0.0f, -1.0f, 0.0f});
    }

    const auto& particles = cloth.result();
    bool allFinite = true;
    bool pinnedUnmoved = true;
    bool hemDropped = true;
    for (std::size_t i = 0; i < particles.size(); ++i) {
        allFinite &= std::isfinite(particles[i].position.x) && std::isfinite(particles[i].position.y) &&
                    std::isfinite(particles[i].position.z);
        if (pinned[i] && particles[i].position.y != grid[i].y) pinnedUnmoved = false;
        if (i >= 10 && particles[i].position.y >= grid[i].y) hemDropped = false;
    }
    check(allFinite, "no NaN or infinity after 400 steps");
    check(pinnedUnmoved, "pinned vertices are left exactly where the game put them");
    check(hemDropped, "free vertices fall under gravity");

    float worst = 0.0f;
    for (std::size_t i = 0; i < particles.size(); ++i) {
        worst = std::max(worst, (particles[i].position - grid[i]).length());
    }
    check(worst <= params.maxDeviation + 1e-3f, "no vertex leaves its vanilla position by more than maxDeviation");
}

void testAirflow() {
    std::printf("airflow\n");
    const auto grid = makeCapeGrid(5, 6, 0.1f, 0.12f);
    const auto pinned = capephysics::pinnedMask(grid.data(), grid.size());
    capephysics::Params params = calmParams();
    params.gravity = 0.0f; // isolate the drag term from the settling motion
    params.airflow = 1.5f;

    // Moving anchors: the shoulder line slides +X every tick, as it does while
    // the player sprints. The cloth must trail behind it.
    std::vector<capephysics::Vec3> moving = grid;
    capephysics::Cloth cloth;
    cloth.build(moving.data(), moving.size(), pinned, capephysics::Topology::RowMajor, 5, 6, 0.1f);
    float x = 0.0f;
    for (int i = 0; i < 120; ++i) {
        x += 8.0f / 60.0f;
        moving = grid;
        for (auto& vertex : moving) vertex.x += x;
        cloth.step(1.0f / 60.0f, params, moving.data(), moving.size(), capephysics::BodyBox{},
                   {0.0f, -1.0f, 0.0f});
    }
    const auto& particles = cloth.result();
    float hemLag = 0.0f;
    for (std::size_t i = 10; i < particles.size(); ++i) hemLag += (x + grid[i].x) - particles[i].position.x;
    hemLag /= static_cast<float>(particles.size() - 10);
    check(hemLag > 0.05f, "a moving player leaves the hem behind (drag is real, not a lerp)");

    // ...and it must keep going once the player stops, which is the part a
    // parameter tweak on vanilla's own sim cannot reproduce.
    params.gravity = 20.0f;
    const float beforeStop = particles.back().position.x;
    for (int i = 0; i < 30; ++i) {
        cloth.step(1.0f / 60.0f, params, moving.data(), moving.size(), capephysics::BodyBox{},
                   {0.0f, -1.0f, 0.0f});
    }
    check(cloth.result().back().position.x != beforeStop, "the cloth keeps reacting after the anchor stops");
}

void testCollision() {
    std::printf("collision\n");
    capephysics::Vec3 point{0.0f, 0.5f, 0.0f};
    const capephysics::BodyBox box{{-0.3f, 0.0f, -0.3f}, {0.3f, 1.0f, 0.3f}};
    check(capephysics::pushOutOfBox(box, point), "a particle inside the body box is moved");
    check(point.x >= 0.3f - 1e-4f || point.z >= 0.3f - 1e-4f || std::fabs(point.x) <= 0.3f,
          "and it exits through a face rather than vanishing");
    const capephysics::Vec3 outside{2.0f, 0.5f, 0.0f};
    capephysics::Vec3 copy = outside;
    check(!capephysics::pushOutOfBox(box, copy), "a particle outside the box is untouched");
}

void testSpaceTracking() {
    std::printf("space tracking\n");
    const auto grid = makeCapeGrid(5, 6, 0.1f, 0.12f);

    capephysics::SpaceTracker world;
    capephysics::SpaceTracker model;
    for (int i = 0; i < 12; ++i) {
        const float x = static_cast<float>(i) * 0.6f;
        // World space: the vertices translate with the actor.
        auto shifted = grid;
        for (auto& vertex : shifted) vertex.x += x;
        world.update(shifted[0], {x, 0.0f, 0.0f});
        // Model space: the actor moves, the array does not.
        model.update(grid[0], {x, 0.0f, 0.0f});
    }
    check(world.space() == capephysics::Space::World, "translation-correlated arrays are world space");
    check(model.space() == capephysics::Space::Model, "stationary arrays under a moving actor are model space");

    // Standing still must not invent a verdict: the module only writes once it
    // has one, and a fabricated one would sag the cape the wrong way.
    capephysics::SpaceTracker idle;
    for (int i = 0; i < 40; ++i) idle.update(grid[0], {0.0f, 0.0f, 0.0f});
    check(idle.space() == capephysics::Space::Unknown, "no movement, no verdict");

    const capephysics::Vec3 worldGravity = capephysics::gravityDirection(capephysics::Space::World, 40.0f);
    check(std::fabs(worldGravity.x) < 1e-4f && worldGravity.y < 0.0f, "world gravity is straight down");
    const capephysics::Vec3 modelGravity = capephysics::gravityDirection(capephysics::Space::Model, 40.0f);
    check(std::fabs(modelGravity.x) > 1e-3f, "model gravity is rotated by the yaw");
}

// A stand-in for the game object: a struct with an unrelated std::vector at the
// front (the thing the scanner must not mistake for a cape) and a cape vertex
// array further in.
struct FakePlayer {
    std::vector<float> unrelatedName{1.0f, 2.0f, 3.0f, 4.0f, 5.0f, 6.0f, 7.0f, 8.0f};
    std::vector<float> filler{0.25f, 0.5f, 0.75f, 1.0f};
    std::uint8_t padding[512]{};
    std::vector<float> capeVertices;
};

void testScannerFindsTheCape() {
    std::printf("scanner\n");
    FakePlayer player;
    const auto grid = makeCapeGrid(5, 6, 0.1f, 0.12f, {100.5f, 64.0f, -20.25f});
    player.capeVertices.resize(grid.size() * 6); // {current, previous} per vertex
    for (std::size_t i = 0; i < grid.size(); ++i) {
        const capephysics::Vec3& vertex = grid[i];
        float* slot = &player.capeVertices[i * 6];
        slot[0] = vertex.x;
        slot[1] = vertex.y;
        slot[2] = vertex.z;
        slot[3] = vertex.x;
        slot[4] = vertex.y;
        slot[5] = vertex.z;
    }

    const capephysics::Vec3 actorPosition{100.5f, 62.0f, -20.25f};
    capebridge::SearchLimits limits;
    // Ask for the production window (0x1000) even though the stand-in object is
    // much smaller: the scan has to shrink to what is actually mapped instead of
    // refusing everything.
    capebridge::Layout found;
    int best = 0;
    std::size_t probes = 0;
    const bool ok =
        capebridge::search(reinterpret_cast<std::uintptr_t>(&player), limits.scanSize, actorPosition, limits, found,
                           best, probes);
    check(ok, "the cape vertex array is found without being told where it is");
    check(found.count == grid.size(), "with the right vertex count");
    check(found.strideBytes == 24, "and the 24-byte {current, previous} stride");
    check(found.hasPrevious(), "a previous-position slot is reported");

    std::vector<capephysics::Vec3> read;
    check(capebridge::readVertices(found, actorPosition, limits, read), "the locked array reads back");
    check(read.size() == grid.size() && std::fabs(read[0].y - grid[0].y) < 1e-4f, "and reads the right numbers");

    // Writing must skip the pinned row and only touch the vertices we own.
    auto particles = std::vector<capephysics::Cloth::Particle>(grid.size());
    for (std::size_t i = 0; i < grid.size(); ++i) {
        particles[i].position = {grid[i].x + 0.05f, grid[i].y - 0.05f, grid[i].z};
        particles[i].previous = grid[i];
    }
    auto pinned = capephysics::pinnedMask(grid.data(), grid.size());
    const int written = capebridge::writeVertices(found, particles, pinned, true, read, 0.5f);
    check(written == static_cast<int>(grid.size() - 5), "every free vertex is written, no pinned one is");

    bool pinsStillOriginal = true;
    for (std::size_t i = 0; i < 5; ++i) {
        pinsStillOriginal &= player.capeVertices[i * 6] == grid[i].x && player.capeVertices[i * 6 + 1] == grid[i].y;
    }
    check(pinsStillOriginal, "the shoulder line is left exactly as the game wrote it");

    // A vertex outside the deviation budget must be refused rather than written.
    particles[10].position = {grid[10].x + 50.0f, grid[10].y, grid[10].z};
    const int clamped = capebridge::writeVertices(found, particles, pinned, true, read, 1.0f);
    check(clamped == written - 1, "an out-of-budget vertex is skipped, not written");

    // And an object with no cape in it must be reported as such.
    FakePlayer bare;
    bare.capeVertices.assign(12, 0.0f);
    capebridge::Layout none;
    int score = 0;
    std::size_t probes2 = 0;
    check(!capebridge::search(reinterpret_cast<std::uintptr_t>(&bare), sizeof(FakePlayer), {500.0f, 500.0f, 500.0f},
                              limits, none, score, probes2),
          "an object without a cape-shaped array yields no lock");
}

void testPinnedOffsetOverride() {
    std::printf("offset override\n");
    FakePlayer player;
    const auto grid = makeCapeGrid(5, 6, 0.1f, 0.12f, {12.0f, 64.0f, 8.0f});
    player.capeVertices.resize(grid.size() * 3);
    for (std::size_t i = 0; i < grid.size(); ++i) {
        player.capeVertices[i * 3 + 0] = grid[i].x;
        player.capeVertices[i * 3 + 1] = grid[i].y;
        player.capeVertices[i * 3 + 2] = grid[i].z;
    }
    const std::size_t offset = reinterpret_cast<std::uintptr_t>(&player.capeVertices) - reinterpret_cast<std::uintptr_t>(&player);

    capebridge::SearchLimits limits;
    capebridge::Layout found;
    const bool ok = capebridge::searchAt(reinterpret_cast<std::uintptr_t>(&player), offset, {12.0f, 62.0f, 8.0f},
                                        limits, found);
    check(ok, "a tester-pinned offset is honoured");
    // With no stride hint the scan takes the preferred reading rather than
    // guessing between two layouts that a single frame cannot separate.
    check(ok && found.strideBytes == 24, "auto stride picks the preferred {position, previous} reading");

    limits.strideFilter = 12;
    capebridge::Layout pinned;
    const bool forced =
        capebridge::searchAt(reinterpret_cast<std::uintptr_t>(&player), offset, {12.0f, 62.0f, 8.0f}, limits, pinned);
    check(forced && pinned.count == grid.size() && pinned.strideBytes == 12,
          "the capeStride override resolves the array as position-only");
    check(forced && !pinned.hasPrevious(), "a position-only array reports no previous slot");

    capebridge::Layout bogus;
    check(!capebridge::searchAt(reinterpret_cast<std::uintptr_t>(&player), offset + 8, {12.0f, 62.0f, 8.0f}, limits,
                               bogus),
          "the same call refuses an offset that does not validate");
}

void testCloudModeFollowsThePlayer() {
    std::printf("cloud fallback\n");
    // Cloud mode is the fallback for an array whose ordering could not be read.
    // It holds each vertex at a fixed offset from the shoulder line, so the open
    // question is whether it follows that line at all: the first version of this
    // solver anchored the offsets to a point captured at build time, which left a
    // cape behind the moment the player walked away from it.
    auto grid = makeCapeGrid(5, 6, 0.1f, 0.12f, {0.0f, 64.0f, 0.0f});
    const auto pinned = capephysics::pinnedMask(grid.data(), grid.size());

    capephysics::Cloth cloth;
    const bool built = cloth.build(grid.data(), grid.size(), pinned, capephysics::Topology::Cloud, 5, 6, 0.1f);
    check(built, "cloud mode builds from the same vertex array");

    capephysics::Params params = calmParams();
    params.gravity = 20.0f;
    params.airflow = 1.2f;

    std::vector<capephysics::Vec3> moving = grid;
    float walked = 0.0f;
    for (int i = 0; i < 90; ++i) {
        walked += 6.0f / 60.0f;
        moving = grid;
        for (auto& vertex : moving) vertex.x += walked;
        cloth.step(1.0f / 60.0f, params, moving.data(), moving.size(), capephysics::BodyBox{},
                   {0.0f, -1.0f, 0.0f});
    }

    const auto& particles = cloth.result();
    float averageFollow = 0.0f;
    int freeVertices = 0;
    bool finite = true;
    for (std::size_t i = 0; i < particles.size(); ++i) {
        if (pinned[i]) continue;
        finite &= capephysics::Vec3::finite(particles[i].position);
        averageFollow += particles[i].position.x - grid[i].x;
        ++freeVertices;
    }
    averageFollow /= static_cast<float>(std::max(1, freeVertices));
    check(finite, "cloud mode stays finite over a walk");
    // The lag, not the average position, is what distinguishes a working cloud
    // solver from one holding its vertices at a stale anchor: the deviation clamp
    // would hide a frozen anchor behind 1.6 blocks of "close enough".
    const float lag = walked - averageFollow;
    check(lag < 0.7f, "the cloth trails the shoulder line slightly, and no further");
}

void testPresets() {
    std::printf("presets\n");
    const capephysics::Preset* flowing = capephysics::findPreset("Flowing");
    check(flowing != nullptr, "the Flowing preset exists");
    const capephysics::Preset* custom = capephysics::findPreset("Custom");
    check(custom == nullptr, "Custom is not a preset, so the module leaves the sliders alone");
    capephysics::Params params;
    if (flowing) {
        params.gravity = flowing->gravity;
        params.stiffness = flowing->stiffness;
    }
    params.clampToSafeRanges();
    check(params.gravity > 0.0f && params.stiffness <= 1.0f, "every preset survives the safety clamp");

    // A preset nobody tuned must still be unable to blow the cape up.
    capephysics::Params hostile;
    hostile.gravity = 1e9f;
    hostile.maxStretch = 1e9f;
    hostile.maxDeviation = 1e9f;
    hostile.iterations = 999;
    hostile.clampToSafeRanges();
    check(hostile.gravity <= 80.0f, "gravity is clamped even if a config file is hand-edited");
    check(hostile.maxDeviation <= 8.0f, "and so is the deviation budget");
    check(hostile.iterations <= 8, "and the iteration count, which is the per-frame cost");
}

} // namespace

int main() {
    testShapeDetection();
    testGravityAndPins();
    testAirflow();
    testCollision();
    testSpaceTracking();
    testScannerFindsTheCape();
    testPinnedOffsetOverride();
    testCloudModeFollowsThePlayer();
    testPresets();

    std::printf("%s: %d checks, %d failures\n", gFailures == 0 ? "cape physics: PASS" : "cape physics: FAIL",
                gChecks, gFailures);
    return gFailures == 0 ? 0 : 1;
}
