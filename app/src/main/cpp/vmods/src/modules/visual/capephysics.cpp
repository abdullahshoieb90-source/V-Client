#include "capephysics.hpp"

#include "hitbox_camera.hpp"
#include "overlay_mesh.hpp"

#include "core/memory/Hooks.hpp"

#include <bedrocktools/events/EventBus.hpp>
#include <bedrocktools/memory/Signatures.hpp>
#include <bedrocktools/sdk/Memory.hpp>
#include <bedrocktools/sdk/Offsets.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

// ---------------------------------------------------------------------------
// Diagnostics
//
// The launcher's crash reporter does not always leave a tombstone for a fault
// raised inside the game process, which makes an unexplained crash on enable
// impossible to place. So the first frames of this module log the stage they
// reached: the last "CapePhysics" line before the crash is the call that
// faulted. The budget keeps a long session from spamming the log, and it is
// refilled every time the module is enabled so each attempt gets a full trace.
// ---------------------------------------------------------------------------
#if defined(__ANDROID__)
#include <android/log.h>
#define CAPE_LOG(...) __android_log_print(ANDROID_LOG_ERROR, "CapePhysics", __VA_ARGS__)
#else
// The host check unity-includes this file; it needs the macro to exist but not
// to print over the check output.
inline void capeLogDiscard(const char*, ...) {}
#define CAPE_LOG(...) capeLogDiscard(__VA_ARGS__)
#endif

namespace {

using bedrocktools::sdk::Vec2;
using bedrocktools::sdk::Vec3;
using cape::Cloth;
using cape::ClothFrame;

// Actor::fetchNearbyActorsSorted returns a plain vector of actor/distance
// pairs; only the actor pointer is used here.
struct DistanceSortedActor {
    void* mActor;
    float mDistance;
    float _pad;
};

struct ActorVec {
    DistanceSortedActor* begin;
    DistanceSortedActor* end;
    DistanceSortedActor* cap;
};

using ActorFetchNearbyFn = ActorVec (*)(void* actor, void* extent, int actorType);
using ActorPredicateFn = bool (*)(void* actor);

CapePhysicsModule* g_module = nullptr;

std::atomic_int s_diagBudget{0};

// Hands out one log line, or nothing once the budget for this enable is spent.
bool diagAllowed() {
    int left = s_diagBudget.load(std::memory_order_relaxed);
    while (left > 0) {
        if (s_diagBudget.compare_exchange_weak(left, left - 1, std::memory_order_relaxed)) {
            return true;
        }
    }
    return false;
}

#define CAPE_DIAG(...)          \
    do {                        \
        if (diagAllowed()) {    \
            CAPE_LOG(__VA_ARGS__); \
        }                       \
    } while (false)

overlay::Mesh::BeginFn s_tessBegin = nullptr;
overlay::Mesh::ColorFn s_tessColor = nullptr;
overlay::Mesh::VertexFn s_tessVertex = nullptr;
overlay::Mesh::RenderFn s_renderMesh = nullptr;

ActorPredicateFn s_actorIsPlayer = nullptr;
ActorPredicateFn s_actorIsInvisible = nullptr;
ActorFetchNearbyFn s_actorFetchNearby = nullptr;

std::uintptr_t s_renderMaterialGroup = 0;
overlay::MaterialPtr s_matFill;

void (*s_renderLevelOrig)(void*, void*, void*) = nullptr;

// ---------------------------------------------------------------------------
// Cross-thread state
//
// The local player is sampled on the TICK thread (LocalPlayerTickEvent) and
// consumed on the RENDER thread (the renderLevel detour), and the module can be
// switched off from the menu thread at any moment. Everything shared between
// those threads is either guarded by this mutex or an atomic -- the pattern the
// Wings module in the upstream tree uses for exactly the same hand-off.
// ---------------------------------------------------------------------------
std::mutex s_stateMutex;

struct PlayerSample {
    void* actor = nullptr;
    bedrocktools::sdk::AABB aabb{{0, 0, 0}, {0, 0, 0}};
    Vec2 rotation{0.0f, 0.0f};
};

PlayerSample s_player;
std::chrono::steady_clock::time_point s_lastTickTime{};
bool s_havePlayer = false;

// Set by onDisable (menu thread); the render thread drops the simulated capes
// on the next frame. Clearing the map from the menu thread instead would free
// cloth state the render thread is iterating.
std::atomic_bool s_resetRequested{false};

// One simulated cape per rendered player, keyed by the Actor pointer. Touched
// by the render thread only. A cape survives as long as its owner is seen, so a
// player who walks out of the fetch radius and back keeps the swing it had.
struct ActorCape {
    Cloth cloth;
    int columns = 0;
    int rows = 0;
    Vec3 attach{};
    float gustPhase = 0.0f;
    std::uint64_t lastSeen = 0;
};

std::unordered_map<void*, ActorCape> s_capes;

// Seconds since the cape layer started running. Only used to phase the gusts.
float s_time = 0.0f;
std::uint64_t s_frame = 0;
std::chrono::steady_clock::time_point s_lastFrame{};
bool s_haveLastFrame = false;

// Sun-ish key light, from above and slightly to the right. The cape is drawn
// double sided, so the dot product is taken with fabs() below.
const Vec3 kLightDir = [] {
    const Vec3 raw{0.36f, 0.72f, 0.59f};
    const float len = cape::length(raw);
    return cape::mul(raw, len > 0.0f ? 1.0f / len : 0.0f);
}();

// How many brightness levels the cloth is split into. Each level is one color
// group in the mesh flush, so this is also the number of times the Tessellator
// is handed a new color -- 6 reads as folds without costing 6 draw calls.
constexpr int kShadeSteps = 6;
constexpr float kMinShade = 0.55f;
constexpr float kMaxShade = 1.0f;

// Past this the cape is a few pixels wide and not worth a simulation.
constexpr float kMaxDrawDistance = 48.0f;
constexpr std::uint64_t kStaleFrames = 300;
constexpr float kTeleportDistance = 3.0f;
// Above this the collar's reported movement is treated as a teleport rather
// than as speed (~78 blocks/s is a falling player's terminal velocity).
constexpr float kMaxAnchorSpeed = 100.0f;
constexpr std::size_t kMaxTrackedCapes = 64;
// A tick sample older than this means the world went away (leave world, death
// screen, disconnect) and the actor pointer must not be dereferenced again.
constexpr float kMaxSampleAge = 0.5f;

// The module's settings, copied once per frame on the render thread. Reading
// the module object directly while the menu writes it is fine for scalars but
// not for capeColor, which is a std::string -- hence the cached integer.
struct CapeSettings {
    bool showOnPlayers = true;
    bool showLocal = true;
    bool showFirstPerson = false;
    float opacity = 0.95f;
    float scale = 1.0f;
    int detail = 6;
    float gravity = 14.0f;
    float drag = 1.6f;
    float wind = 2.0f;
    int iterations = 5;
    std::uint32_t color = 0xFFD23Fu;
};

float clampf(float value, float low, float high) { return value < low ? low : (value > high ? high : value); }

std::uint32_t parseHexColor(const std::string& text, std::uint32_t fallback) {
    if (text.empty()) return fallback;
    std::size_t start = 0;
    if (text[0] == '#') {
        start = 1;
    } else if (text.size() > 2 && text[0] == '0' && (text[1] == 'x' || text[1] == 'X')) {
        start = 2;
    }
    try {
        const unsigned long parsed = std::stoul(text.substr(start), nullptr, 16);
        return static_cast<std::uint32_t>(parsed) & 0xFFFFFFu;
    } catch (...) {
        return fallback;
    }
}

CapeSettings snapshotSettings(const CapePhysicsModule& module) {
    CapeSettings settings;
    settings.showOnPlayers = module.showOnPlayers;
    settings.showLocal = module.showLocal;
    settings.showFirstPerson = module.showFirstPerson;
    settings.opacity = module.capeOpacity;
    settings.scale = module.capeScale;
    settings.detail = module.clothDetail;
    settings.gravity = module.gravity;
    settings.drag = module.airDrag;
    settings.wind = module.windStrength;
    settings.iterations = module.simIterations;
    settings.color = module.capeColorRgb.load(std::memory_order_relaxed);
    return settings;
}

// A pointer the game handed us is only dereferenced after this. Actor pointers
// do not survive the world they came from, and a half-written or recycled
// pointer reads as plausible garbage rather than as null.
bool usablePointer(const void* pointer) {
    return pointer != nullptr && reinterpret_cast<std::uintptr_t>(pointer) >= 0x1000;
}

bool saneBox(const bedrocktools::sdk::AABB& box) {
    const float width = box.max.x - box.min.x;
    const float height = box.max.y - box.min.y;
    const float depth = box.max.z - box.min.z;
    return std::isfinite(box.min.x) && std::isfinite(box.min.y) && std::isfinite(box.min.z) &&
           std::isfinite(box.max.x) && std::isfinite(box.max.y) && std::isfinite(box.max.z) &&
           width > 0.05f && width < 16.0f && height > 0.1f && height < 16.0f && depth > 0.05f &&
           depth < 16.0f;
}

Vec2 actorRotation(void* actor) {
    Vec2 rotation{0.0f, 0.0f};
    if (!usablePointer(actor)) return rotation;
    const std::uintptr_t component =
        *reinterpret_cast<std::uintptr_t*>((std::uintptr_t)actor +
                                           bedrocktools::sdk::offsets::Actor::mActorRotationComponent);
    if (usablePointer(reinterpret_cast<void*>(component))) {
        rotation = *reinterpret_cast<const Vec2*>(component);
    }
    if (!std::isfinite(rotation.x) || !std::isfinite(rotation.y)) rotation = Vec2{0.0f, 0.0f};
    return rotation;
}

bedrocktools::sdk::AABB actorAABB(void* actor) {
    bedrocktools::sdk::AABB aabb{{0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f}};
    if (!usablePointer(actor)) return aabb;
    const std::uintptr_t stateVector =
        *reinterpret_cast<std::uintptr_t*>((std::uintptr_t)actor +
                                           bedrocktools::sdk::offsets::Actor::mStateVectorComponent);
    if (!usablePointer(reinterpret_cast<void*>(stateVector))) return aabb;
    const std::uintptr_t shape =
        *reinterpret_cast<std::uintptr_t*>(stateVector +
                                           bedrocktools::sdk::offsets::BuiltInActorComponents::mAABBShapeComponent);
    if (usablePointer(reinterpret_cast<void*>(shape))) {
        aabb = *reinterpret_cast<const bedrocktools::sdk::AABB*>(
            shape + bedrocktools::sdk::offsets::AABBShapeComponent::mAABB);
    }
    return aabb;
}

bool isPlayerActor(void* actor) {
    if (!usablePointer(actor)) return false;
    if (s_actorIsPlayer) return s_actorIsPlayer(actor);
    // Fallback for builds where the isPlayer signature did not resolve: the
    // player bit of the actor category flags says the same thing.
    const std::uint32_t categories =
        *reinterpret_cast<std::uint32_t*>((std::uintptr_t)actor +
                                          bedrocktools::sdk::offsets::Actor::mCategories);
    return (categories & bedrocktools::sdk::offsets::ActorCategories::IsPlayer) != 0;
}

// The materials every other world-space overlay in this tree draws with:
// "selection_box" is the block-highlight material (position plus vertex color,
// no texture coordinates) and the LevelRendererPlayer carries an instance of it
// for exactly this pass. The UI materials are deliberately not used.
void ensureMaterials() {
    if (!s_renderMaterialGroup) return;
    if (s_matFill) return;
    s_matFill = overlay::getMaterial(s_renderMaterialGroup, "selection_box");
}

void pruneStaleCapes() {
    if (s_capes.empty()) return;
    for (auto it = s_capes.begin(); it != s_capes.end();) {
        if (s_frame > it->second.lastSeen && s_frame - it->second.lastSeen > kStaleFrames) {
            it = s_capes.erase(it);
        } else {
            ++it;
        }
    }
    // A crowded server can hand out more actors than we want to simulate; the
    // oldest entries go first, and the closest ones are re-seeded on sight.
    while (s_capes.size() > kMaxTrackedCapes) {
        auto oldest = s_capes.begin();
        for (auto it = s_capes.begin(); it != s_capes.end(); ++it) {
            if (it->second.lastSeen < oldest->second.lastSeen) oldest = it;
        }
        s_capes.erase(oldest);
    }
}

// Every cape drawn this frame shares one material, so their cells are collected
// into one set of brightness buckets and flushed as a single mesh instead of one
// draw call per player.
struct CapeMesh {
    std::array<std::vector<overlay::Quad>, kShadeSteps> buckets;
    std::size_t cells = 0;

    void add(const Cloth& cloth) {
        for (int row = 0; row + 1 < cloth.rows(); ++row) {
            for (int column = 0; column + 1 < cloth.columns(); ++column) {
                const Vec3 a = cloth.worldAt(column, row);
                const Vec3 b = cloth.worldAt(column + 1, row);
                const Vec3 c = cloth.worldAt(column + 1, row + 1);
                const Vec3 d = cloth.worldAt(column, row + 1);

                // A non-finite or degenerate cell would put NaN into the vertex
                // buffer, which is how a renderer turns a bad frame into a dead
                // process. Skip it instead.
                if (!std::isfinite(a.x) || !std::isfinite(a.y) || !std::isfinite(a.z) ||
                    !std::isfinite(c.x) || !std::isfinite(c.y) || !std::isfinite(c.z)) {
                    continue;
                }

                const Vec3 normal = cape::cross(cape::sub(b, a), cape::sub(d, a));
                const float normalLength = cape::length(normal);
                if (normalLength < 1.0e-6f) continue;

                // Quantize the facing term itself rather than the shaded result:
                // a hanging cape faces sideways, which would compress every cell
                // into the same two buckets and leave the folds invisible.
                const float facing =
                    clampf(std::fabs(cape::dot(normal, kLightDir)) / normalLength, 0.0f, 1.0f);
                const int bucket = std::clamp(
                    static_cast<int>(facing * static_cast<float>(kShadeSteps)), 0, kShadeSteps - 1);
                buckets[bucket].push_back(overlay::Quad{{a, b, c, d}});
                ++cells;
            }
        }
    }

    void flush(overlay::Mesh& mesh, void* screenContext, void* material, const Vec3& camera,
               std::uint32_t baseColor, float alpha) const {
        if (cells == 0) return;

        std::vector<overlay::Quad> quads;
        std::vector<overlay::Mesh::QuadGroup> groups;
        quads.reserve(cells);

        const float baseR = static_cast<float>((baseColor >> 16) & 0xFF);
        const float baseG = static_cast<float>((baseColor >> 8) & 0xFF);
        const float baseB = static_cast<float>(baseColor & 0xFF);

        for (int bucket = 0; bucket < kShadeSteps; ++bucket) {
            if (buckets[bucket].empty()) continue;
            const float shade = kMinShade + (kMaxShade - kMinShade) *
                                    (static_cast<float>(bucket) / static_cast<float>(kShadeSteps - 1));
            const std::uint32_t color =
                (static_cast<std::uint32_t>(baseR * shade) << 16) |
                (static_cast<std::uint32_t>(baseG * shade) << 8) |
                static_cast<std::uint32_t>(baseB * shade);

            groups.push_back(overlay::Mesh::QuadGroup{
                color, alpha, quads.size(), quads.size() + buckets[bucket].size()});
            quads.insert(quads.end(), buckets[bucket].begin(), buckets[bucket].end());
        }

        mesh.drawQuadsGrouped(screenContext, material, camera, quads, groups);
    }
};

// Places the top edge of one player's cape and steps its cloth. Returns false
// when the actor carries no usable geometry this frame.
bool updateCape(void* actor, const CapeSettings& settings, float dt) {
    const bedrocktools::sdk::AABB box = actorAABB(actor);
    // Every value read from the actor is validated before it reaches the solver
    // or the vertex buffer.
    if (!saneBox(box)) return false;

    const float scale = clampf(settings.scale, 0.1f, 5.0f);
    const float axisX = (box.min.x + box.max.x) * 0.5f;
    const float axisZ = (box.min.z + box.max.z) * 0.5f;
    const float boxHeight = box.max.y - box.min.y;
    const float attachY = box.min.y + boxHeight * CapePhysicsModule::kAttachHeight * scale;

    constexpr float kDegToRad = 3.14159265358979f / 180.0f;
    const float yaw = actorRotation(actor).y * kDegToRad;
    // forward = (-sin, 0, cos) is Bedrock's yaw convention; right is forward
    // turned 90 degrees clockwise seen from above, which is what makes the cape
    // span the shoulders instead of the chest.
    const Vec3 forward{-std::sin(yaw), 0.0f, std::cos(yaw)};
    const Vec3 back{-forward.x, 0.0f, -forward.z};
    const Vec3 right{-std::cos(yaw), 0.0f, -std::sin(yaw)};

    const float backOffset = CapePhysicsModule::kBackOffset * scale;
    const Vec3 attach{axisX + back.x * backOffset, attachY, axisZ + back.z * backOffset};
    const float halfWidth = CapePhysicsModule::kCapeWidth * scale * 0.5f;
    const Vec3 topLeft = cape::sub(attach, cape::mul(right, halfWidth));
    const Vec3 topRight = cape::add(attach, cape::mul(right, halfWidth));

    const int columns = std::clamp(settings.detail, 2, 14);
    // A cape is taller than it is wide (10x16 pixels in vanilla), so the grid
    // gets proportionally more rows than columns.
    const int rows = std::clamp(
        static_cast<int>(std::lround(static_cast<float>(columns) * CapePhysicsModule::kCapeLength /
                                     CapePhysicsModule::kCapeWidth)),
        columns, 24);

    ActorCape& capeState = s_capes[actor];
    capeState.lastSeen = s_frame;
    if (capeState.gustPhase == 0.0f) {
        // Desync the gusts so a group of players does not flap in unison.
        capeState.gustPhase = static_cast<float>((reinterpret_cast<std::uintptr_t>(actor) >> 4) % 628) * 0.01f;
    }

    // The collar's world velocity is the only way the owner's movement reaches
    // the cloth (see cape_cloth.hpp): the grid itself is simulated relative to
    // the collar, and this is what the air drag pushes against.
    const Vec3 anchorVelocity =
        dt > 0.0f ? cape::mul(cape::sub(attach, capeState.attach), 1.0f / dt) : Vec3{};

    const bool resized = capeState.columns != columns || capeState.rows != rows;
    const bool teleported = cape::length(cape::sub(attach, capeState.attach)) > kTeleportDistance;
    if (resized || teleported || !capeState.cloth.seeded()) {
        capeState.cloth.resize(columns, rows, CapePhysicsModule::kCapeWidth * scale,
                               CapePhysicsModule::kCapeLength * scale);
        capeState.cloth.resetFromTopRow(topLeft, topRight);
        capeState.columns = columns;
        capeState.rows = rows;
        capeState.attach = attach;
    } else {
        capeState.attach = attach;
        capeState.cloth.pinTopRow(topLeft, topRight);
    }

    const float gustStrength = clampf(settings.wind, 0.0f, 20.0f);
    const float phase = s_time * 1.7f + capeState.gustPhase;
    const Vec3 wind = cape::mul(
        cape::add(cape::mul(back, std::sin(phase) * 0.6f),
                  cape::mul(right, std::sin(phase * 1.31f + 1.7f) * 0.4f)),
        gustStrength);

    ClothFrame frame;
    frame.dt = dt;
    // Bounded: a teleport or a chunk load can report an absurd delta, and the
    // drag clamp would only absorb part of it.
    const float anchorSpeed = cape::length(anchorVelocity);
    frame.anchorVelocity =
        anchorSpeed > kMaxAnchorSpeed ? cape::mul(anchorVelocity, kMaxAnchorSpeed / anchorSpeed)
                                      : anchorVelocity;
    frame.wind = wind;
    // Ripple along the cape's own normal, so the folds read from the side the
    // player is being watched from.
    frame.flutter = gustStrength * 0.8f;
    frame.flutterDir = back;
    frame.gravity = clampf(settings.gravity, 0.0f, 40.0f);
    frame.drag = clampf(settings.drag, 0.0f, 5.0f);
    frame.iterations = std::clamp(settings.iterations, 1, 12);
    // The body is a vertical cylinder rather than a plane: a plane through the
    // shoulders would still let the cape fold through the chest at waist
    // height. It stops just above the feet, where the cape cannot reach anyway.
    frame.body.x = axisX;
    frame.body.z = axisZ;
    frame.body.radius = CapePhysicsModule::kBackOffset * scale;
    frame.body.minY = box.min.y;
    frame.body.maxY = attachY + 0.05f;
    // No floor clamp: the actor's feet are not the ground while it falls, and a
    // vanilla-length cape hangs clear of the floor anyway.
    capeState.cloth.advance(frame);
    return true;
}

void renderLevelHook(void* levelRenderer, void* screenContext, void* view) {
    if (s_renderLevelOrig) s_renderLevelOrig(levelRenderer, screenContext, view);

    // Serviced before the enable check on purpose: a disable has to take effect
    // on the very next frame even though the module no longer draws, or the map
    // would keep actor pointers from a world that is already gone. The render
    // thread owns this map, so the menu thread only ever asks for the reset.
    if (s_resetRequested.exchange(false)) {
        s_capes.clear();
        s_haveLastFrame = false;
        s_time = 0.0f;
    }

    CAPE_DIAG("frame: levelRenderer=%p screenContext=%p", levelRenderer, screenContext);

    const CapePhysicsModule* module = g_module;
    if (!module || !module->enabled) return;
    if (!s_tessBegin || !s_tessColor || !s_tessVertex || !s_renderMesh) return;
    if (!usablePointer(screenContext) || !usablePointer(levelRenderer)) return;

    // Take the tick thread's sample of the local player. It is copied out under
    // the lock and then age-checked, because the actor it points at belongs to a
    // world that may already be gone.
    PlayerSample player;
    bool havePlayer = false;
    std::chrono::steady_clock::time_point sampleTime{};
    {
        std::lock_guard<std::mutex> lock(s_stateMutex);
        havePlayer = s_havePlayer;
        player = s_player;
        sampleTime = s_lastTickTime;
    }
    if (!havePlayer || !usablePointer(player.actor)) return;

    const float sampleAge =
        std::chrono::duration<float>(std::chrono::steady_clock::now() - sampleTime).count();
    if (!(sampleAge >= 0.0f) || sampleAge > kMaxSampleAge) return;
    if (!saneBox(player.aabb)) return;

    CAPE_DIAG("player sample ok: actor=%p age=%.3fs box=(%.2f,%.2f,%.2f)-(%.2f,%.2f,%.2f)", player.actor,
              sampleAge, player.aabb.min.x, player.aabb.min.y, player.aabb.min.z, player.aabb.max.x,
              player.aabb.max.y, player.aabb.max.z);

    const std::uintptr_t tessellator =
        *reinterpret_cast<std::uintptr_t*>((std::uintptr_t)screenContext +
                                           bedrocktools::sdk::offsets::ScreenContext::mTessellator);
    if (!usablePointer(reinterpret_cast<void*>(tessellator))) return;

    const std::uintptr_t levelRendererPlayer =
        *reinterpret_cast<std::uintptr_t*>((std::uintptr_t)levelRenderer +
                                           bedrocktools::sdk::offsets::LevelRenderer::mLevelRendererPlayer);
    if (!usablePointer(reinterpret_cast<void*>(levelRendererPlayer))) return;

    const Vec3 camera{*reinterpret_cast<float*>(levelRendererPlayer +
                                                bedrocktools::sdk::offsets::LevelRendererPlayer::mCamPos),
                      *reinterpret_cast<float*>(levelRendererPlayer +
                                                bedrocktools::sdk::offsets::LevelRendererPlayer::mCamPos + 4),
                      *reinterpret_cast<float*>(levelRendererPlayer +
                                                bedrocktools::sdk::offsets::LevelRendererPlayer::mCamPos + 8)};
    if (!std::isfinite(camera.x) || !std::isfinite(camera.y) || !std::isfinite(camera.z)) return;

    CAPE_DIAG("renderer ok: tessellator=%p levelRendererPlayer=%p cam=(%.1f,%.1f,%.1f)",
              reinterpret_cast<void*>(tessellator), reinterpret_cast<void*>(levelRendererPlayer),
              camera.x, camera.y, camera.z);

    const CapeSettings settings = snapshotSettings(*module);

    // Frame time from the render loop itself. The cloth is integrated on fixed
    // sub-steps inside, so a variable rate only changes how many of them run.
    const auto now = std::chrono::steady_clock::now();
    float dt = s_haveLastFrame ? std::chrono::duration<float>(now - s_lastFrame).count() : 1.0f / 60.0f;
    s_lastFrame = now;
    s_haveLastFrame = true;
    dt = clampf(dt, 1.0f / 240.0f, 1.0f / 10.0f);
    // Wrapped so a session that runs for days does not push the gust phase into
    // the range where a float can no longer represent the increment.
    s_time = std::fmod(s_time + dt, 1024.0f);
    ++s_frame;

    ensureMaterials();
    pruneStaleCapes();

    std::vector<void*> targets;

    // The local player's cape sits behind the camera in first person. Only
    // simulate it when the camera can actually see it, unless the user asked
    // for the first-person cape anyway.
    const bool cameraIsThirdPerson =
        hitbox::isThirdPersonCamera(camera.x, camera.y, camera.z, player.aabb.min.x,
                                    player.aabb.min.y, player.aabb.min.z, player.aabb.max.x,
                                    player.aabb.max.y, player.aabb.max.z);
    if (settings.showLocal && (settings.showFirstPerson || cameraIsThirdPerson)) {
        targets.push_back(player.actor);
    }

    if (settings.showOnPlayers && s_actorFetchNearby) {
        constexpr float kFetchRadius = 32.0f;
        Vec3 extent{kFetchRadius, kFetchRadius, kFetchRadius};
        const ActorVec actors = s_actorFetchNearby(player.actor, &extent, 1);
        for (DistanceSortedActor* it = actors.begin; it && it < actors.end; ++it) {
            void* actor = it->mActor;
            if (!usablePointer(actor) || actor == player.actor) continue;
            if (!isPlayerActor(actor)) continue;
            if (s_actorIsInvisible && s_actorIsInvisible(actor)) continue;
            targets.push_back(actor);
        }
    }

    CAPE_DIAG("targets=%zu materialGroup=%p", targets.size(),
              reinterpret_cast<void*>(s_renderMaterialGroup));
    if (targets.empty()) return;

    const std::uintptr_t colorHolderAddress =
        *reinterpret_cast<std::uintptr_t*>((std::uintptr_t)screenContext +
                                           bedrocktools::sdk::offsets::ScreenContext::mColorHolder);
    if (!usablePointer(reinterpret_cast<void*>(colorHolderAddress))) return;
    float* colorHolder = reinterpret_cast<float*>(colorHolderAddress);
    const float savedColor[4] = {colorHolder[0], colorHolder[1], colorHolder[2], colorHolder[3]};
    colorHolder[0] = 1.0f;
    colorHolder[1] = 1.0f;
    colorHolder[2] = 1.0f;
    colorHolder[3] = 1.0f;

    overlay::Mesh mesh;
    mesh.begin = s_tessBegin;
    mesh.color = s_tessColor;
    mesh.vertex = s_tessVertex;
    mesh.render = s_renderMesh;
    mesh.tessellator = reinterpret_cast<void*>(tessellator);

    void* overlayMaterial =
        reinterpret_cast<void*>(levelRendererPlayer +
                                bedrocktools::sdk::offsets::LevelRendererPlayer::mSelectionOverlayMaterial);
    void* material = s_matFill ? static_cast<void*>(&s_matFill) : overlayMaterial;

    CAPE_DIAG("draw setup ok: material=%p colorHolder=%p", material, colorHolder);

    CapeMesh capeMesh;
    for (void* actor : targets) {
        const bedrocktools::sdk::AABB box = actorAABB(actor);
        if (!saneBox(box)) continue;
        const float centerX = (box.min.x + box.max.x) * 0.5f;
        const float centerZ = (box.min.z + box.max.z) * 0.5f;
        const float distanceSquared =
            (centerX - camera.x) * (centerX - camera.x) + (centerZ - camera.z) * (centerZ - camera.z);
        if (distanceSquared > kMaxDrawDistance * kMaxDrawDistance) continue;

        if (!updateCape(actor, settings, dt)) continue;

        auto it = s_capes.find(actor);
        if (it == s_capes.end()) continue;
        capeMesh.add(it->second.cloth);
    }

    CAPE_DIAG("simulated: capes=%zu cells=%zu -> flush", s_capes.size(), capeMesh.cells);

    capeMesh.flush(mesh, screenContext, material, camera, settings.color,
                   clampf(settings.opacity, 0.05f, 1.0f));

    CAPE_DIAG("frame done");

    colorHolder[0] = savedColor[0];
    colorHolder[1] = savedColor[1];
    colorHolder[2] = savedColor[2];
    colorHolder[3] = savedColor[3];
}

void onLocalPlayerTick(void* player) {
    if (!usablePointer(player)) {
        // No local player any more (leave world, respawn). Dropping the sample
        // here is what stops the render thread from dereferencing an actor that
        // has already been freed.
        std::lock_guard<std::mutex> lock(s_stateMutex);
        s_havePlayer = false;
        s_player = PlayerSample{};
        return;
    }
    const bedrocktools::sdk::AABB box = actorAABB(player);
    PlayerSample sample;
    sample.actor = player;
    sample.aabb = box;
    sample.rotation = actorRotation(player);

    const bool sane = saneBox(box);
    CAPE_DIAG("tick: player=%p saneBox=%d box=(%.2f,%.2f,%.2f)-(%.2f,%.2f,%.2f)", player, (int)sane,
              box.min.x, box.min.y, box.min.z, box.max.x, box.max.y, box.max.z);

    std::lock_guard<std::mutex> lock(s_stateMutex);
    s_player = sample;
    s_havePlayer = sane;
    s_lastTickTime = std::chrono::steady_clock::now();
}

} // namespace

CapePhysicsModule::CapePhysicsModule()
    : Module("Cape Physics", "Simulates a cloth cape on players.") {
    // World-space overlay, not a HUD element.
    hideInHudEditor = true;
    g_module = this;
}

CapePhysicsModule::~CapePhysicsModule() {
    if (g_module == this) g_module = nullptr;
}

void CapePhysicsModule::syncCachedColor() { capeColorRgb.store(parseHexColor(capeColor, 0xFFD23Fu)); }

void CapePhysicsModule::onInit() {
    mRenderLevelTarget =
        reinterpret_cast<void*>(bedrocktools::memory::resolve(bedrocktools::memory::SignatureId::RenderLevel));

    s_tessBegin = reinterpret_cast<overlay::Mesh::BeginFn>(
        bedrocktools::memory::resolve(bedrocktools::memory::SignatureId::TessellatorBegin));
    s_tessColor = reinterpret_cast<overlay::Mesh::ColorFn>(
        bedrocktools::memory::resolve(bedrocktools::memory::SignatureId::TessellatorColor));
    s_tessVertex = reinterpret_cast<overlay::Mesh::VertexFn>(
        bedrocktools::memory::resolve(bedrocktools::memory::SignatureId::TessellatorVertex));

    std::uintptr_t renderMesh = bedrocktools::memory::resolve(
        bedrocktools::memory::SignatureId::MeshHelpersRenderMeshImmediately2);
    if (!renderMesh) {
        renderMesh = bedrocktools::memory::resolve(
            bedrocktools::memory::SignatureId::MeshHelpersRenderMeshImmediately);
    }
    s_renderMesh = reinterpret_cast<overlay::Mesh::RenderFn>(renderMesh);

    const std::uintptr_t materialGroup = bedrocktools::memory::resolve(
        bedrocktools::memory::SignatureId::RenderMaterialGroupCommon);
    if (materialGroup) {
        // The signature lands on the accessor; the group singleton it
        // materializes sits at a fixed offset from it.
        const std::uintptr_t group = overlay::resolveAdrp(
            reinterpret_cast<const std::uint32_t*>(materialGroup), 2, 0);
        if (group) {
            s_renderMaterialGroup =
                group + bedrocktools::sdk::offsets::MaterialGroup::mRenderMaterialGroupOffset;
        }
    }

    s_actorIsPlayer = reinterpret_cast<ActorPredicateFn>(
        bedrocktools::memory::resolve(bedrocktools::memory::SignatureId::ActorIsPlayer));
    s_actorIsInvisible = reinterpret_cast<ActorPredicateFn>(
        bedrocktools::memory::resolve(bedrocktools::memory::SignatureId::ActorIsInvisible));
    s_actorFetchNearby = reinterpret_cast<ActorFetchNearbyFn>(
        bedrocktools::memory::resolve(bedrocktools::memory::SignatureId::ActorFetchNearbyActorsSorted));

    CAPE_DIAG("onInit: renderLevel=%p tessBegin=%p tessColor=%p tessVertex=%p renderMesh=%p "
              "materialGroup=%p isPlayer=%p isInvisible=%p fetchNearby=%p",
              mRenderLevelTarget, reinterpret_cast<void*>(s_tessBegin),
              reinterpret_cast<void*>(s_tessColor), reinterpret_cast<void*>(s_tessVertex),
              reinterpret_cast<void*>(s_renderMesh), reinterpret_cast<void*>(s_renderMaterialGroup),
              reinterpret_cast<void*>(s_actorIsPlayer), reinterpret_cast<void*>(s_actorIsInvisible),
              reinterpret_cast<void*>(s_actorFetchNearby));

    bedrocktools::events::bus().subscribe<bedrocktools::events::LocalPlayerTickEvent>(
        [](auto& event) { onLocalPlayerTick(event.player); });
}

void CapePhysicsModule::onEnable() {
    // A fresh trace per attempt: enabling the module is exactly the moment the
    // user reports a crash, so it is the attempt worth logging.
    s_diagBudget.store(64, std::memory_order_release);
    CAPE_DIAG("onEnable: hookInstalled=%d target=%p", (int)mHookInstalled, mRenderLevelTarget);
    if (mHookInstalled || !mRenderLevelTarget) return;
    // LevelRenderer::renderLevel is also detoured by the Hitbox module; the
    // preloader chains detours on one target, so both see every frame.
    mHookInstalled = bedrocktools::hooks::install(mRenderLevelTarget,
                                                  reinterpret_cast<void*>(&renderLevelHook),
                                                  reinterpret_cast<void**>(&s_renderLevelOrig)) != nullptr;
    CAPE_DIAG("onEnable: hook %s, original=%p", mHookInstalled ? "installed" : "FAILED",
              reinterpret_cast<void*>(s_renderLevelOrig));
}

void CapePhysicsModule::onDisable() {
    // Actor pointers do not survive the world they came from. The map is owned
    // by the render thread, so it is asked to drop the capes rather than having
    // them freed from here under it.
    s_resetRequested.store(true);
    {
        std::lock_guard<std::mutex> lock(s_stateMutex);
        s_havePlayer = false;
        s_player = PlayerSample{};
    }
}

void CapePhysicsModule::loadConfig(const nlohmann::json& j) {
    Module::loadConfig(j);
    showOnPlayers = j.value("showOnPlayers", showOnPlayers);
    showLocal = j.value("showLocal", showLocal);
    showFirstPerson = j.value("showFirstPerson", showFirstPerson);

    if (j.contains("capeColor") && j["capeColor"].is_string()) {
        capeColor = j["capeColor"].get<std::string>();
    }
    syncCachedColor();

    auto readFloat = [&](const char* key, float& out, float low, float high) {
        if (!j.contains(key) || !j[key].is_number()) return;
        try {
            out = clampf(j[key].get<float>(), low, high);
        } catch (...) {}
    };
    auto readInt = [&](const char* key, int& out, int low, int high) {
        if (!j.contains(key) || !j[key].is_number()) return;
        try {
            out = std::clamp(j[key].get<int>(), low, high);
        } catch (...) {}
    };

    readFloat("capeOpacity", capeOpacity, 0.05f, 1.0f);
    readFloat("capeScale", capeScale, 0.1f, 5.0f);
    readFloat("gravity", gravity, 0.0f, 40.0f);
    readFloat("airDrag", airDrag, 0.0f, 5.0f);
    readFloat("windStrength", windStrength, 0.0f, 20.0f);
    readInt("clothDetail", clothDetail, 2, 14);
    readInt("simIterations", simIterations, 1, 12);
}

void CapePhysicsModule::saveConfig(nlohmann::json& j) {
    Module::saveConfig(j);
    j["showOnPlayers"] = showOnPlayers;
    j["showLocal"] = showLocal;
    j["showFirstPerson"] = showFirstPerson;

    char hex[12];
    std::snprintf(hex, sizeof(hex), "#%06X", capeColorRgb.load() & 0xFFFFFFu);
    j["capeColor"] = std::string(hex);

    j["capeOpacity"] = capeOpacity;
    j["capeScale"] = capeScale;
    j["gravity"] = gravity;
    j["airDrag"] = airDrag;
    j["windStrength"] = windStrength;
    j["clothDetail"] = clothDetail;
    j["simIterations"] = simIterations;
}
