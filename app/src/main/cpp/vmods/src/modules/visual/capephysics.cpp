#include "capephysics.hpp"

#include "../ModuleRegistry.hpp"
#include <bedrocktools/events/EventBus.hpp>
#include <pl/ModMenu.hpp>
#include <pl/ModMenuConfig.hpp>
#include <bedrocktools/sdk/Types.hpp>
#include <bedrocktools/sdk/world/Actor.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

// Writing into the game's cape vertex array is gated on a build flag so that a
// release APK cannot ship with an unverified memory-writer enabled: debug
// builds (and any build configured with -DVCLIENT_CAPE_PHYSICS_WRITES=ON)
// animate the cape, everything else runs the simulation and reports what it
// *would* write. See vmods/CMakeLists.txt.
#ifndef VCLIENT_CAPE_PHYSICS_WRITES
#define VCLIENT_CAPE_PHYSICS_WRITES 0
#endif

#ifdef __ANDROID__
#include <android/log.h>
#define CAPE_LOG(...) __android_log_print(ANDROID_LOG_INFO, "VClientCapePhysics", __VA_ARGS__)
#define CAPE_WARN(...) __android_log_print(ANDROID_LOG_WARN, "VClientCapePhysics", __VA_ARGS__)
#else
// do {} while (false) rather than an empty expansion: the host test build has no
// log, and `if (x) LOG(...)` would then be an empty statement.
#define CAPE_LOG(...) do {} while (false)
#define CAPE_WARN(...) do {} while (false)
#endif

namespace {

constexpr float kDefaultTickSeconds = 1.0f / 20.0f;
constexpr float kMinFrameTime = 1.0f / 240.0f;
constexpr float kMaxFrameTime = 1.0f / 8.0f;

// How many consecutive failed reads of a locked array are tolerated before the
// lock is dropped and the search starts over. Two frames of noise (a chunk
// unload, a mid-tick read while the game is writing) must not disable the
// module, but a genuinely stale array must not be written either.
constexpr int kMaxReadFailures = 3;

// The vertex array is searched again after this many ticks without a lock. The
// scan is a few hundred pointer validations, so it runs at 2 Hz rather than at
// the tick rate.
constexpr int kSearchIntervalTicks = 40;

// Frames without a world/model-space verdict before the geometric hint decides.
// While no verdict exists the cloth is simulated but nothing is written:
// guessing the gravity basis wrong would sag the cape sideways, and a cape that
// briefly looks vanilla is the better failure.
constexpr int kVerdictGraceTicks = 30;

// A cape may not move more than this, relative to its own shoulder line, in one
// update. Expressed relative to the anchor centroid on purpose: that stays true
// across teleports, elytra dives and dimension changes, where an absolute test
// would fire on normal play. Anything that breaks it is the array having been
// reused for something else, not the cape moving.
constexpr float kContinuityBaseBlocks = 1.0f;
constexpr float kContinuityPerSecond = 10.0f;

CapePhysicsModule* g_capeModule = nullptr;
bool g_capeTickSubscribed = false;

capephysics::Vec3 fromSdk(const bedrocktools::sdk::Vec3& value) {
    return {value.x, value.y, value.z};
}

// Menu entries are strings, and "%g" keeps 0.05 from being shown as 5.000000e-02.
std::string formatted(float value) {
    char text[32];
    std::snprintf(text, sizeof(text), "%g", value);
    return std::string(text);
}

} // namespace

CapePhysicsModule::CapePhysicsModule()
    : Module("Cape Physics",
             "Moves capes with a Verlet cloth simulation: gravity, air drag from your own motion, wind and gusts.") {
    showInMenu = true;
    hideInHudEditor = true;
    // Off by default: this is the one built-in module that writes to game
    // memory, so it should never be on for somebody who has not opted in.
    masterEnabled = false;
    g_capeModule = this;
}

void CapePhysicsModule::onInit() {
    if (g_capeTickSubscribed) return;
    g_capeTickSubscribed = true;
    // The local player tick is published after the game's own tick for that
    // actor has run, which is exactly the window in which the vanilla cape
    // vertices are freshest: read them, replace the free ones, and the renderer
    // tessellates our numbers instead.
    bedrocktools::events::bus().subscribe<bedrocktools::events::LocalPlayerTickEvent>([](auto& event) {
        if (g_capeModule && g_capeModule->enabled) g_capeModule->onTick(event.player);
    });
    bedrocktools::events::bus().subscribe<bedrocktools::events::FrameEvent>([](auto&) {
        if (g_capeModule && g_capeModule->enabled) g_capeModule->onFrame();
    });

#if !VCLIENT_CAPE_PHYSICS_WRITES
    CAPE_LOG("cape physics: built without vertex writes; module runs in preview mode");
#endif
}

void CapePhysicsModule::onEnable() {
    resetTarget();
    mHaveLastTick = false;
    mLoggedResult = false;
    rebuildParams();
    CAPE_LOG("cape physics: enabled (preset=%s, writes=%s)", capePreset.c_str(),
             VCLIENT_CAPE_PHYSICS_WRITES ? "on" : "preview");
}

void CapePhysicsModule::onDisable() {
    // No restore is needed: the game keeps simulating the vertices it was last
    // handed, so the cape settles back into its own motion on its own.
    resetTarget();
    mHaveLastTick = false;
    submitDrawCommands(moduleId, {});
    mOverlayPublished = false;
    CAPE_LOG("cape physics: disabled after %d simulated ticks", mTarget.simulatedTicks);
}

void CapePhysicsModule::resetTarget() {
    mCandidates.clear();
    mTarget = Target{};
    mTarget.pinned.clear();
    mTarget.vertices.clear();
    mTarget.cloth.clear();
    mTarget.space.reset();
    mRelativeReference.clear();
    mContinuityStrikes = 0;
}

int CapePhysicsModule::capeStrideFilter() const {
    // The radio's own labels, so a hand-edited config with a nonsense value
    // just gets the default behaviour rather than a stride that matches nothing.
    if (capeStrideMode == "Position only") return 12;
    if (capeStrideMode == "Position + previous") return 24;
    if (capeStrideMode == "Position + previous + interpolated") return 32;
    return 0;
}

void CapePhysicsModule::rebuildParams() {
    capephysics::Params& params = mParams;
    params.gravity = capeGravity;
    params.airflow = capeAirflow;
    params.airDensity = capeAirDensity;
    params.wind = capeWind;
    const float radians = capeWindDirection * (3.14159265358979f / 180.0f);
    // 0 degrees = north, which in Minecraft is -Z; the direction is kept a unit
    // vector so the solver can use it as-is.
    params.windDirection = {std::sin(radians), 0.0f, -std::cos(radians)};
    params.turbulence = capeTurbulence;
    params.gustSpeed = capeGustSpeed;
    params.momentum = capeMomentum;
    params.stiffness = capeStiffness;
    params.maxStretch = capeMaxStretch;
    params.maxDeviation = capeMaxDeviation;
    params.collideWithBody = capeCollideWithBody;
    params.iterations = std::clamp(capeIterations, 1, 8);
    params.substep = 1.0f / std::clamp(static_cast<float>(capeSubstepHz), 20.0f, 480.0f);
    params.clampToSafeRanges();
}

// Locates (or re-locates) the vertex array for the current player and fills
// target.vertices with this tick's game-authored positions.
bool CapePhysicsModule::ensureLayout(Target& target, capephysics::Vec3 actorPosition) {
    capebridge::SearchLimits limits;
    limits.strideFilter = static_cast<std::uint32_t>(capeStrideFilter());

    std::vector<capephysics::Vec3> read;
    if (target.layout.valid() && capebridge::readVertices(target.layout, actorPosition, limits, read)) {
        target.vertices = std::move(read);
        target.failures = 0;
        return true;
    }

    if (target.layout.valid()) {
        if (++target.failures < kMaxReadFailures) return false;
        CAPE_WARN("cape physics: vertex array stopped validating, re-searching");
        target.layout = {};
        target.cloth.clear();
        target.pinned.clear();
        target.space.reset();
        mRelativeReference.clear();
    }

    // A player without a cape has no array to find, and the scan is the one
    // expensive thing this module does, so it backs off after a few attempts
    // instead of paying for it forever.
    const int interval = target.searchedTicks > 5 ? kSearchIntervalTicks * 5 : kSearchIntervalTicks;
    if (target.searchedTicks > 0 && ++target.ticksSinceSearch < interval) return false;
    target.ticksSinceSearch = 0;
    ++target.searchedTicks;

    capebridge::Layout found;
    int best = 0;
    std::size_t probes = 0;
    mCandidates.clear();
    const std::uintptr_t objectBase = reinterpret_cast<std::uintptr_t>(target.player);
    bool ok = false;
    if (capeVectorOffset > 0) {
        ok = capebridge::searchAt(objectBase, static_cast<std::size_t>(capeVectorOffset), actorPosition, limits, found);
        if (!ok) CAPE_WARN("cape physics: pinned offset 0x%X did not validate", static_cast<unsigned>(capeVectorOffset));
    } else {
        // A player object is large, but the cape belongs to the skin/cape
        // region of it, which sits well inside the first page or two after the
        // verified member offsets (Player::mName is at 2824).
        ok = capebridge::search(objectBase, limits.scanSize, actorPosition, limits, found, best, probes,
                                &mCandidates);
        if (ok && mCandidates.size() > 1) {
            // The runner-up is the thing a tester needs to see: if the cape
            // moves in half-steps, that second candidate was the right answer.
            std::string alternatives;
            for (const auto& candidate : mCandidates) {
                if (&candidate == &mCandidates.front()) continue;
                alternatives += " 0x" + [&] {
                    char hex[16];
                    std::snprintf(hex, sizeof(hex), "%zX/%u/%u", candidate.vectorOffset,
                                  static_cast<unsigned>(candidate.count), candidate.strideBytes);
                    return std::string(hex);
                }();
            }
            CAPE_LOG("cape physics: other plausible arrays (offset/count/stride):%s", alternatives.c_str());
        }
    }
    if (!ok) return false;

    if (!capebridge::readVertices(found, actorPosition, limits, read)) return false;
    target.layout = found;
    target.vertices = std::move(read);
    target.failures = 0;
    mRelativeReference.clear();
    CAPE_LOG("cape physics: locked vertex array at player+0x%X (base=%p count=%u stride=%u, score=%d probes=%zu)",
             static_cast<unsigned>(found.vectorOffset), reinterpret_cast<void*>(found.base), found.count,
             found.strideBytes, best, probes);
    return true;
}

void CapePhysicsModule::onTick(void* player) {
    if (!player) return;

    const auto now = std::chrono::steady_clock::now();
    float dt = kDefaultTickSeconds;
    if (mHaveLastTick) dt = std::chrono::duration<float>(now - mLastTickAt).count();
    mLastTickAt = now;
    mHaveLastTick = true;
    dt = std::clamp(dt, kMinFrameTime, kMaxFrameTime);
    rebuildParams();

    auto* actor = static_cast<bedrocktools::sdk::Player*>(player);
    if (mTarget.player != player) {
        resetTarget();
        mTarget.player = player;
    }

    const capephysics::Vec3 actorPosition = fromSdk(actor->position());
    if (!ensureLayout(mTarget, actorPosition)) return;

    const std::size_t count = mTarget.vertices.size();

    // Continuity guard against the array having been handed to somebody else
    // since we locked it: compare each vertex *relative to the shoulder line*
    // with last tick, so movement of the whole cape (walking, teleporting,
    // flying) is invisible to the test and only a shape that jumps like a
    // different object counts as a strike.
    std::vector<capephysics::Vec3> relative(count);
    capephysics::Vec3 anchor{};
    int anchorCount = 0;
    for (std::size_t i = 0; i < count; ++i) {
        if (i < mTarget.pinned.size() && mTarget.pinned[i]) {
            anchor += mTarget.vertices[i];
            ++anchorCount;
        }
    }
    if (anchorCount == 0) {
        // First tick after locking: the pinned mask is derived from the same
        // values, so fall back to the array centroid.
        for (std::size_t i = 0; i < count; ++i) anchor += mTarget.vertices[i];
        anchorCount = static_cast<int>(count);
    }
    anchor = anchor * (1.0f / static_cast<float>(std::max(1, anchorCount)));
    for (std::size_t i = 0; i < count; ++i) relative[i] = mTarget.vertices[i] - anchor;

    if (!mRelativeReference.empty() && mRelativeReference.size() == count) {
        float worst = 0.0f;
        for (std::size_t i = 0; i < count; ++i) worst = std::max(worst, (relative[i] - mRelativeReference[i]).length());
        const float limit = kContinuityBaseBlocks + kContinuityPerSecond * dt;
        if (worst > limit) {
            if (++mContinuityStrikes >= 2) {
                CAPE_WARN("cape physics: shape jumped by %.2f blocks (limit %.2f), dropping lock", worst, limit);
                mTarget.layout = {};
                mTarget.cloth.clear();
                mTarget.pinned.clear();
                mTarget.space.reset();
                mRelativeReference.clear();
                mContinuityStrikes = 0;
            }
            return;
        }
        mContinuityStrikes = 0;
    }
    mRelativeReference = relative;

    // Derive the mesh once per lock. The pinned row, the grid ordering and the
    // rest lengths all come from the game's own at-rest shape, so a cape whose
    // layout differs from the one this module was tuned against degrades to a
    // softer mode instead of tearing.
    if (!mTarget.cloth.valid()) {
        const int columns = capephysics::detectPinnedRow(mTarget.vertices.data(), count, 16);
        if (columns < 0) return;
        mTarget.pinned = capephysics::pinnedMask(mTarget.vertices.data(), count);
        float spacing = 0.0f;
        const capephysics::Topology topology =
            capephysics::inferTopology(mTarget.vertices.data(), count, columns, spacing);
        const int rows = topology == capephysics::Topology::Cloud ? 1 : static_cast<int>(count) / columns;
        if (!mTarget.cloth.build(mTarget.vertices.data(), count, mTarget.pinned, topology, columns, rows, spacing)) {
            CAPE_WARN("cape physics: build failed (count=%zu columns=%d rows=%d)", count, columns, rows);
            return;
        }
        mTarget.cloth.setMaxDeviation(mParams.maxDeviation);
        CAPE_LOG("cape physics: cloth built - %u vertices, %d x %d grid, %s, spacing %.3f",
                 static_cast<unsigned>(count), columns, rows,
                 topology == capephysics::Topology::RowMajor ? "row-major"
                 : topology == capephysics::Topology::ColumnMajor ? "column-major"
                                                                   : "point cloud",
                 spacing);
    }

    // World or model space? See SpaceTracker: only the gravity vector depends
    // on the answer, and while it is unknown nothing is written.
    mTarget.space.update(anchor, actorPosition);
    capephysics::Space space = mTarget.space.space();
    if (space == capephysics::Space::Unknown) {
        if (++mTarget.ticksWithoutVerdict > kVerdictGraceTicks) {
            const float distanceToActor = (anchor - actorPosition).length();
            space = distanceToActor < 3.0f ? capephysics::Space::World : capephysics::Space::Model;
            mTarget.space.setSpace(space);
            CAPE_LOG("cape physics: no movement-based verdict, falling back to the geometric hint (%s)",
                     space == capephysics::Space::World ? "world" : "model");
        }
    } else {
        mTarget.ticksWithoutVerdict = 0;
    }

    const float yawDegrees = actor->rotation().y * (capeInvertLocalGravity ? -1.0f : 1.0f);
    const capephysics::Vec3 gravityDirection = capephysics::gravityDirection(space, yawDegrees);

    capephysics::BodyBox body;
    if (mParams.collideWithBody && space == capephysics::Space::World) {
        const bedrocktools::sdk::AABB bounds = actor->bounds();
        body.min = fromSdk(bounds.min);
        body.max = fromSdk(bounds.max);
    }

    mTarget.cloth.step(dt, mParams, mTarget.vertices.data(), count, body, gravityDirection);
    ++mTarget.simulatedTicks;

    if (!mLoggedResult) {
        mLoggedResult = true;
        CAPE_LOG("cape physics: simulating (%s space, %d world votes, %d model votes)",
                 space == capephysics::Space::World ? "world" : space == capephysics::Space::Model ? "model" : "unknown",
                 mTarget.space.worldVotes(), mTarget.space.modelVotes());
    }

    commitTarget();
}

// Hands the simulated positions to the game. Called after the tick that produced
// them, and -- when the option is on -- again every frame, so that a build which
// refreshes the array during its render pass can still be overwritten by us.
void CapePhysicsModule::commitTarget() {
#if VCLIENT_CAPE_PHYSICS_WRITES
    if (mTarget.space.space() == capephysics::Space::Unknown || !mTarget.cloth.valid()) {
        mTarget.writtenVertices = 0;
        return;
    }
    mTarget.writtenVertices = capebridge::writeVertices(
        mTarget.layout, mTarget.cloth.result(), mTarget.pinned,
        capeWritePrevious && mTarget.layout.hasPrevious(), mTarget.vertices, mParams.maxDeviation);
#else
    mTarget.writtenVertices = 0;
#endif
}

void CapePhysicsModule::onFrame() {
    if (capeRecommitEachFrame) commitTarget();
    if (!capeDebugOverlay) {
        // Turning the overlay off mid-session has to take the old text away; the
        // draw-command list is otherwise kept until the module is disabled, which
        // leaves a frozen status readout on screen.
        if (mOverlayPublished) {
            mOverlayPublished = false;
            submitDrawCommands(moduleId, {});
        }
        return;
    }
    const auto now = std::chrono::steady_clock::now();
    if (now - mLastOverlayAt < std::chrono::milliseconds(250)) return;
    mLastOverlayAt = now;
    mOverlayPublished = true;
    publishOverlay();
}

void CapePhysicsModule::publishOverlay() {
    std::vector<PLModMenu_DrawCommand> commands;
    char line[192];

    const bool locked = mTarget.layout.valid();
    const auto& cloth = mTarget.cloth;
    std::snprintf(line, sizeof(line), "Cape Physics  %s", locked ? "locked" : "searching...");
    auto append = [&](const char* text, uint32_t color) {
        PLModMenu_DrawCommand command{};
        command.type = PL_DRAW_TEXT;
        command.x = 12.0f;
        command.y = 30.0f + 17.0f * static_cast<float>(commands.size());
        command.size = 15.0f;
        command.color = color;
        command.text = text;
        commands.push_back(std::move(command));
    };
    append(line, locked ? 0xFF7BE38B : 0xFFFFD166);

    std::snprintf(line, sizeof(line), "array  player+0x%X  %u verts  stride %u  prev %s",
                  static_cast<unsigned>(mTarget.layout.vectorOffset), mTarget.layout.count,
                  mTarget.layout.strideBytes, mTarget.layout.hasPrevious() ? "yes" : "no");
    append(line, 0xFFE6E6E6);

    const capephysics::Space space = mTarget.space.space();
    std::snprintf(line, sizeof(line), "space  %s  (%d/%d votes)  gravity %s",
                  space == capephysics::Space::World ? "world" : space == capephysics::Space::Model ? "model" : "unknown",
                  mTarget.space.worldVotes(), mTarget.space.modelVotes(),
                  space == capephysics::Space::Model ? "model-yaw" : "world -Y");
    append(line, 0xFFE6E6E6);

    std::snprintf(line, sizeof(line), "scan   %zu plausible array%s  (%u searches)", mCandidates.size(),
                  mCandidates.size() == 1 ? "" : "s", static_cast<unsigned>(mTarget.searchedTicks));
    append(line, 0xFFE6E6E6);

    std::snprintf(line, sizeof(line), "cloth  %d x %d  %s  rest %.3f",
                  cloth.columns(), cloth.rows(),
                  cloth.topology() == capephysics::Topology::RowMajor ? "row-major"
                  : cloth.topology() == capephysics::Topology::ColumnMajor ? "column-major"
                  : cloth.topology() == capephysics::Topology::Cloud ? "point cloud" : "none",
                  cloth.spacing());
    append(line, 0xFFE6E6E6);

#if VCLIENT_CAPE_PHYSICS_WRITES
    std::snprintf(line, sizeof(line), "writes %d/%u verts  (%d ticks, %d failed reads)", mTarget.writtenVertices,
                  mTarget.layout.count, mTarget.simulatedTicks, mTarget.failures);
    append(line, 0xFF8FC7FF);
#else
    std::snprintf(line, sizeof(line), "preview only (build without -DVCLIENT_CAPE_PHYSICS_WRITES)  %d ticks",
                  mTarget.simulatedTicks);
    append(line, 0xFFFFA94E);
#endif

    submitDrawCommands(moduleId, commands);
}

void CapePhysicsModule::onMenuRegistered() {
    using namespace pl::modmenu;

    ConfigSchemaBuilder schema;
    schema.defaultCategory("motion")
        .category("motion", "Motion", "How the cape falls, and how your own movement drags it")
        .category("wind", "Wind", "Air that moves on its own, independent of the player")
        .category("fabric", "Fabric", "How the sheet is sewn together, and how far it may be taken")
        .category("verification", "Verification",
                  "For confirming on a device that the module found the right vertex array");

    auto option = [](const char* value, const char* label, const char* description) {
        ConfigOptionV2 entry;
        entry.value = value;
        entry.label = label;
        entry.description = description;
        return entry;
    };
    auto node = [](const char* key, const char* title, const char* category, ConfigControlTypeV2 type) {
        ConfigNodeV2 value;
        value.id = key;
        value.key = key;
        value.title = title;
        value.category = category;
        value.type = type;
        return value;
    };
    auto section = [&](const char* id, const char* title, const char* category) {
        auto value = node(id, title, category, ConfigControlTypeV2::Section);
        value.key.clear();
        schema.node(std::move(value));
    };
    auto decimal = [&](const char* key, const char* title, const char* category, const char* sectionId,
                       float value, float minValue, float maxValue, float step, const char* unit,
                       const char* description) {
        auto entry = node(key, title, category, ConfigControlTypeV2::SliderFloat);
        entry.section = sectionId;
        entry.minValue = formatted(minValue);
        entry.maxValue = formatted(maxValue);
        entry.step = formatted(step);
        entry.defaultValue = formatted(value);
        entry.unit = unit;
        entry.description = description;
        schema.node(std::move(entry));
    };
    auto integer = [&](const char* key, const char* title, const char* category, const char* sectionId,
                       int value, int minValue, int maxValue, const char* unit, const char* description) {
        auto entry = node(key, title, category, ConfigControlTypeV2::SliderInt);
        entry.section = sectionId;
        entry.minValue = std::to_string(minValue);
        entry.maxValue = std::to_string(maxValue);
        entry.defaultValue = std::to_string(value);
        entry.step = "1";
        entry.unit = unit;
        entry.description = description;
        schema.node(std::move(entry));
    };
    auto toggle = [&](const char* key, const char* title, const char* category, const char* sectionId,
                      bool value, const char* description) {
        auto entry = node(key, title, category, ConfigControlTypeV2::Toggle);
        entry.section = sectionId;
        entry.defaultValue = value ? "true" : "false";
        entry.description = description;
        schema.node(std::move(entry));
    };

    section("motion_forces", "Forces", "motion");
    {
        auto preset = node("capePreset", "Motion Preset", "motion", ConfigControlTypeV2::Choice);
        preset.section = "motion_forces";
        preset.choiceStyle = ConfigChoiceStyleV2::Segmented;
        preset.defaultValue = capePreset;
        preset.description =
            "Picks a starting point for the sliders below. Choosing one replaces their values; moving any slider "
            "afterwards leaves the result as custom.";
        preset.options = {
            option("Custom", "Custom", "Leave the sliders alone"),
            option("Calm", "Calm", "Heavy cloth, barely moved by running"),
            option("Flowing", "Flowing", "The default: reads as cloth, not as a curtain"),
            option("Windy", "Windy", "Strong steady air"),
            option("Stormy", "Stormy", "Light cloth in gale-force wind"),
        };
        schema.node(std::move(preset));
    }
    decimal("capeGravity", "Gravity", "motion", "motion_forces", capeGravity, 0.0f, 60.0f, 0.5f, " b/s\u00b2",
            "How hard the cloth is pulled down. Minecraft's own entity gravity is 32; a cape looks right a little "
            "under that because air drag holds part of its weight.");
    decimal("capeAirflow", "Airflow From Movement", "motion", "motion_forces", capeAirflow, 0.0f, 3.0f, 0.05f, "",
            "How strongly your own velocity pushes the cloth. This is what flings the cape back on a sprint and "
            "lifts it on a jump; at 0 the cape only ever falls.");
    decimal("capeAirDensity", "Air Density", "motion", "motion_forces", capeAirDensity, 0.0f, 4.0f, 0.05f, "",
            "How much bite the air has on the cloth. Low values flutter and ring; high values settle at once.");
    decimal("capeMomentum", "Momentum", "motion", "motion_forces", capeMomentum, 0.5f, 1.0f, 0.01f, "",
            "How much of last tick's motion is kept. Above about 0.98 a cape swings for a long time after you stop.");

    section("wind_air", "Steady Air", "wind");
    decimal("capeWind", "Wind Strength", "wind", "wind_air", capeWind, 0.0f, 20.0f, 0.1f, " b/s",
            "Speed of the ambient air along the direction below, as an air velocity rather than a force: the cape "
            "leans into it and stays there instead of accelerating.");
    decimal("capeWindDirection", "Wind Direction", "wind", "wind_air", capeWindDirection, 0.0f, 360.0f, 5.0f,
            "\u00b0", "0 faces north (-Z), 90 faces east (+X). Fixed in world space, so turning around changes "
            "which way your cape blows.");
    decimal("capeTurbulence", "Gust Strength", "wind", "wind_air", capeTurbulence, 0.0f, 2.0f, 0.05f, "",
            "Travelling ripples across the sheet. Without it a cape moves as one piece, which is the giveaway of a "
            "fake cape sim.");
    decimal("capeGustSpeed", "Gust Speed", "wind", "wind_air", capeGustSpeed, 0.1f, 5.0f, 0.05f, " Hz",
            "How fast the gust field scrolls across the cloth.");

    section("fabric_solver", "Cloth Solver", "fabric");
    decimal("capeStiffness", "Stiffness", "fabric", "fabric_solver", capeStiffness, 0.2f, 1.0f, 0.01f, "",
            "How hard the sewn distances are enforced. 1 is a rigid sheet, low values let it stretch and droop.");
    integer("capeIterations", "Constraint Iterations", "fabric", "fabric_solver", capeIterations, 1, 8, "",
            "Relaxation passes per substep. More is more stable and more expensive; 3 is the point where a cape "
            "stops visibly stretching.");
    decimal("capeMaxStretch", "Max Stretch", "fabric", "fabric_solver", capeMaxStretch, 1.0f, 3.0f, 0.01f, " x",
            "Hard cap on how far two sewn vertices may separate, as a multiple of their rest distance. The limit "
            "that keeps a fast fall from turning the cape into a spike.");
    decimal("capeMaxDeviation", "Max Deviation", "fabric", "fabric_solver", capeMaxDeviation, 0.1f, 5.0f, 0.05f,
            " blocks", "How far a vertex may end up from where the game itself put it. The safety net: if this "
            "module ever disagrees with the game about where a cape belongs, the cape stays within this much of "
            "vanilla instead of exploding.");
    toggle("capeCollideWithBody", "Collide With Body", "fabric", "fabric_solver", capeCollideWithBody,
           "Pushes the cloth out of the player's box so a billowing cape does not pass through their back.");
    integer("capeSubstepHz", "Simulation Rate", "fabric", "fabric_solver", capeSubstepHz, 20, 240, " Hz",
            "Physics steps per second. The cape is handed to the game once per tick, but it is integrated this many "
            "times, which is what makes the motion read as continuous.");

    section("verify_array", "Vertex Array", "verification");
    {
        auto help = node("verification_help", "Vertex Array", "verification", ConfigControlTypeV2::Info);
        help.key.clear();
        help.description =
            "Cape Physics does not patch the game: it finds the vertex array the cape is rendered from, and writes "
            "the simulated positions into it. The Debug Overlay reports what was found. If it never says 'locked', "
            "this build's cape data does not match what the module looks for, and nothing is written.";
        schema.node(std::move(help));
    }
    integer("capeVectorOffset", "Array Offset Override", "verification", "verify_array", capeVectorOffset, 0, 4096,
            "", "0 searches for the array every few seconds. A value here (the offset the overlay printed) pins it, "
            "which is how you check that a found array is stable across sessions before it is documented.");
    {
        auto stride = node("capeStrideMode", "Vertex Layout", "verification", ConfigControlTypeV2::Choice);
        stride.section = "verify_array";
        stride.choiceStyle = ConfigChoiceStyleV2::Segmented;
        stride.defaultValue = capeStrideMode;
        stride.description =
            "How many floats one cape vertex occupies. Auto prefers position + previous. Pick 'Position only' if the "
            "cape updates in visible steps or every other row looks frozen: those are the two layouts trading places.";
        stride.options = {
            option("Auto", "Auto", "Try each layout, prefer position + previous"),
            option("Position only", "Position only", "12 bytes per vertex"),
            option("Position + previous", "Position + previous", "24 bytes per vertex"),
            option("Position + previous + interpolated", "+ interpolated", "32 bytes per vertex"),
        };
        schema.node(std::move(stride));
    }
    toggle("capeWritePrevious", "Write Previous Positions", "verification", "verify_array", capeWritePrevious,
           "With a 24-byte layout, also writes each vertex's previous position, so the game interpolates the cape "
           "instead of snapping it once per tick. Leave off until the overlay has confirmed the layout: on a "
           "position-only array those bytes belong to the next vertex.");
    toggle("capeInvertLocalGravity", "Invert Gravity In Model Space", "verification", "verify_array",
           capeInvertLocalGravity,
           "Flips the gravity direction used when the array turns out to be model-local. Only a cape that sags "
           "sideways while standing still needs this.");
    toggle("capeRecommitEachFrame", "Re-Commit Every Frame", "verification", "verify_array",
           capeRecommitEachFrame,
           "Writes the last simulated positions again once per frame, not only after the tick that produced them. "
           "Only useful if the cape ignores the module, which would mean this build refreshes the array during "
           "rendering instead.");
    toggle("capeDebugOverlay", "Debug Overlay", "verification", "verify_array", capeDebugOverlay,
           "Shows the locked array, the vertex count and layout, the coordinate-space verdict and how many vertices "
           "were written, top-left. Harmless to leave on while testing.");

    pl::modmenu::setConfigSchemaJson(moduleId, schema.toJson());
}

bool CapePhysicsModule::onMenuConfigChanged(std::string_view key, std::string_view value) {
    if (key != "capePreset") return false;
    capePreset = std::string(value);
    const capephysics::Preset* preset = capephysics::findPreset(capePreset);
    if (!preset) return false; // "Custom": keep whatever the sliders hold

    // The menu persists whatever saveConfig() reports after this returns, so
    // applying the preset here is also what stores it. The slider positions in
    // an already-open menu are not rewritten in place; reopening the screen
    // shows the new values.
    capeGravity = preset->gravity;
    capeAirflow = preset->airflow;
    capeAirDensity = preset->airDensity;
    capeWind = preset->wind;
    capeTurbulence = preset->turbulence;
    capeStiffness = preset->stiffness;
    capeMomentum = preset->momentum;
    rebuildParams();
    resetTarget();
    return true;
}

void CapePhysicsModule::loadConfig(const nlohmann::json& j) {
    Module::loadConfig(j);
    auto number = [&j](const char* key, float& out) {
        if (!j.contains(key)) return;
        try {
            const float value = j[key].get<float>();
            if (std::isfinite(value)) out = value;
        } catch (...) {}
    };
    auto integer = [&j](const char* key, int& out) {
        if (!j.contains(key)) return;
        try {
            out = j[key].get<int>();
        } catch (...) {}
    };
    auto boolean = [&j](const char* key, bool& out) {
        if (!j.contains(key)) return;
        try {
            out = j[key].get<bool>();
        } catch (...) {}
    };

    if (j.contains("capePreset") && j["capePreset"].is_string()) capePreset = j["capePreset"].get<std::string>();
    number("capeGravity", capeGravity);
    number("capeAirflow", capeAirflow);
    number("capeAirDensity", capeAirDensity);
    number("capeWind", capeWind);
    number("capeWindDirection", capeWindDirection);
    number("capeTurbulence", capeTurbulence);
    number("capeGustSpeed", capeGustSpeed);
    number("capeMomentum", capeMomentum);
    number("capeStiffness", capeStiffness);
    number("capeMaxStretch", capeMaxStretch);
    number("capeMaxDeviation", capeMaxDeviation);
    boolean("capeWritePrevious", capeWritePrevious);
    integer("capeIterations", capeIterations);
    integer("capeSubstepHz", capeSubstepHz);
    integer("capeVectorOffset", capeVectorOffset);
    if (j.contains("capeStrideMode") && j["capeStrideMode"].is_string()) {
        capeStrideMode = j["capeStrideMode"].get<std::string>();
    }
    boolean("capeCollideWithBody", capeCollideWithBody);
    boolean("capeInvertLocalGravity", capeInvertLocalGravity);
    boolean("capeDebugOverlay", capeDebugOverlay);
    boolean("capeRecommitEachFrame", capeRecommitEachFrame);

    rebuildParams();
    // Clamped values must land back in the members, otherwise the menu shows a
    // slider range the module quietly ignores.
    capeGravity = mParams.gravity;
    capeAirflow = mParams.airflow;
    capeAirDensity = mParams.airDensity;
    capeWind = mParams.wind;
    capeTurbulence = mParams.turbulence;
    capeGustSpeed = mParams.gustSpeed;
    capeMomentum = mParams.momentum;
    capeStiffness = mParams.stiffness;
    capeMaxStretch = mParams.maxStretch;
    capeMaxDeviation = mParams.maxDeviation;
    capeIterations = mParams.iterations;
    resetTarget();
}

void CapePhysicsModule::saveConfig(nlohmann::json& j) {
    Module::saveConfig(j);
    j["capePreset"] = capePreset;
    j["capeGravity"] = capeGravity;
    j["capeAirflow"] = capeAirflow;
    j["capeAirDensity"] = capeAirDensity;
    j["capeWind"] = capeWind;
    j["capeWindDirection"] = capeWindDirection;
    j["capeTurbulence"] = capeTurbulence;
    j["capeGustSpeed"] = capeGustSpeed;
    j["capeMomentum"] = capeMomentum;
    j["capeStiffness"] = capeStiffness;
    j["capeMaxStretch"] = capeMaxStretch;
    j["capeMaxDeviation"] = capeMaxDeviation;
    j["capeIterations"] = capeIterations;
    j["capeSubstepHz"] = capeSubstepHz;
    j["capeCollideWithBody"] = capeCollideWithBody;
    j["capeInvertLocalGravity"] = capeInvertLocalGravity;
    j["capeVectorOffset"] = capeVectorOffset;
    j["capeStrideMode"] = capeStrideMode;
    j["capeWritePrevious"] = capeWritePrevious;
    j["capeDebugOverlay"] = capeDebugOverlay;
    j["capeRecommitEachFrame"] = capeRecommitEachFrame;
}
