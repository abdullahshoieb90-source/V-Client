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
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>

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
void* g_localPlayer = nullptr;

// Seconds since the cape layer started running. Only used to phase the gusts,
// so it is clamped rather than accumulated exactly.
float s_time = 0.0f;
std::uint64_t s_frame = 0;
std::chrono::steady_clock::time_point s_lastFrame{};
bool s_haveLastFrame = false;

// One simulated cape per rendered player, keyed by the Actor pointer. A cape
// survives as long as its owner is seen, so a player who walks out of the
// fetch radius and back keeps the swing the cloth already had.
struct ActorCape {
    Cloth cloth;
    int columns = 0;
    int rows = 0;
    Vec3 attach{};
    float gustPhase = 0.0f;
    std::uint64_t lastSeen = 0;
};

std::unordered_map<void*, ActorCape> s_capes;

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

Vec2 actorRotation(void* actor) {
    Vec2 rotation{0.0f, 0.0f};
    const std::uintptr_t component =
        *reinterpret_cast<std::uintptr_t*>((std::uintptr_t)actor +
                                           bedrocktools::sdk::offsets::Actor::mActorRotationComponent);
    if (component) rotation = *reinterpret_cast<const Vec2*>(component);
    return rotation;
}

bedrocktools::sdk::AABB actorAABB(void* actor) {
    bedrocktools::sdk::AABB aabb{{0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f}};
    const std::uintptr_t actorAddress = (std::uintptr_t)actor;
    const std::uintptr_t stateVector =
        *reinterpret_cast<std::uintptr_t*>(actorAddress +
                                           bedrocktools::sdk::offsets::Actor::mStateVectorComponent);
    if (!stateVector) return aabb;
    const std::uintptr_t shape =
        *reinterpret_cast<std::uintptr_t*>(stateVector +
                                           bedrocktools::sdk::offsets::BuiltInActorComponents::mAABBShapeComponent);
    if (shape) aabb = *reinterpret_cast<const bedrocktools::sdk::AABB*>(
                   shape + bedrocktools::sdk::offsets::AABBShapeComponent::mAABB);
    return aabb;
}

bool isPlayerActor(void* actor) {
    if (s_actorIsPlayer) return s_actorIsPlayer(actor);
    // Fallback for builds where the isPlayer signature did not resolve: the
    // player bit of the actor category flags says the same thing.
    const std::uint32_t categories =
        *reinterpret_cast<std::uint32_t*>((std::uintptr_t)actor +
                                          bedrocktools::sdk::offsets::Actor::mCategories);
    return (categories & bedrocktools::sdk::offsets::ActorCategories::IsPlayer) != 0;
}

void ensureMaterials() {
    if (!s_renderMaterialGroup) return;
    if (s_matFill) return;

    // A vertex-color fill rather than the translucent block-highlight
    // material: the cape's alpha comes from the module's own opacity slider,
    // and a material that already fades would wash the chosen color out.
    static const char* const kFillNames[] = {
        "ui_fill_color",
        "ui_textured_and_glcolor",
        "debug_filled_box",
        "selection_box",
    };
    s_matFill = overlay::getFirstMaterial(
        s_renderMaterialGroup, kFillNames, sizeof(kFillNames) / sizeof(kFillNames[0]));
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

// Splits the cloth into camera-independent quads bucketed by brightness, then
// flushes them as one mesh. Bucketing keeps the folds readable -- a flat single
// color reads as cardboard -- while still costing a single Tessellator pass.
void drawCloth(overlay::Mesh& mesh, void* screenContext, void* material, const Vec3& camera,
               const Cloth& cloth, std::uint32_t baseColor, float alpha) {
    std::array<std::vector<overlay::Quad>, kShadeSteps> buckets;
    std::vector<overlay::Quad> quads;
    std::vector<overlay::Mesh::QuadGroup> groups;

    for (int row = 0; row + 1 < cloth.rows(); ++row) {
        for (int column = 0; column + 1 < cloth.columns(); ++column) {
            const Vec3 a = cloth.worldAt(column, row);
            const Vec3 b = cloth.worldAt(column + 1, row);
            const Vec3 c = cloth.worldAt(column + 1, row + 1);
            const Vec3 d = cloth.worldAt(column, row + 1);

            const Vec3 normal = cape::cross(cape::sub(b, a), cape::sub(d, a));
            const float normalLength = cape::length(normal);
            // Degenerate cell (two corners on top of each other): drawing it
            // would only produce a sliver, and the normal is undefined.
            if (normalLength < 1.0e-6f) continue;

            // Quantize the facing term itself rather than the shaded result:
            // a hanging cape faces sideways, which would compress every cell
            // into the same two buckets and leave the folds invisible.
            const float facing =
                clampf(std::fabs(cape::dot(normal, kLightDir)) / normalLength, 0.0f, 1.0f);
            const int bucket = std::clamp(
                static_cast<int>(facing * static_cast<float>(kShadeSteps)), 0, kShadeSteps - 1);
            buckets[bucket].push_back(overlay::Quad{{a, b, c, d}});
        }
    }

    const float baseR = static_cast<float>((baseColor >> 16) & 0xFF);
    const float baseG = static_cast<float>((baseColor >> 8) & 0xFF);
    const float baseB = static_cast<float>(baseColor & 0xFF);

    for (int bucket = 0; bucket < kShadeSteps; ++bucket) {
        if (buckets[bucket].empty()) continue;
        const float shade = kShadeSteps > 1
                                ? kMinShade + (kMaxShade - kMinShade) *
                                      (static_cast<float>(bucket) / static_cast<float>(kShadeSteps - 1))
                                : kMaxShade;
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

// Places the top edge of one player's cape and steps its cloth. Returns false
// when the actor carries no usable geometry this frame.
bool updateCape(void* actor, const CapePhysicsModule& settings, float dt) {
    const bedrocktools::sdk::AABB box = actorAABB(actor);
    const float boxHeight = box.max.y - box.min.y;
    const float boxWidth = box.max.x - box.min.x;
    if (boxHeight < 0.1f || boxWidth < 0.01f) return false;

    const float scale = clampf(settings.capeScale, 0.1f, 5.0f);
    const float axisX = (box.min.x + box.max.x) * 0.5f;
    const float axisZ = (box.min.z + box.max.z) * 0.5f;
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

    const int columns = std::clamp(settings.clothDetail, 2, 14);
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

    const float gustStrength = clampf(settings.windStrength, 0.0f, 20.0f);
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
    frame.drag = clampf(settings.airDrag, 0.0f, 5.0f);
    frame.iterations = std::clamp(settings.simIterations, 1, 12);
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

    const CapePhysicsModule* settings = g_module;
    if (!settings || !settings->enabled) return;
    if (!g_localPlayer) return;
    if (!s_tessBegin || !s_tessColor || !s_tessVertex || !s_renderMesh) return;
    if (!screenContext || (std::uintptr_t)screenContext < 0x1000) return;

    const std::uintptr_t tessellator =
        *reinterpret_cast<std::uintptr_t*>((std::uintptr_t)screenContext +
                                           bedrocktools::sdk::offsets::ScreenContext::mTessellator);
    if (!tessellator || tessellator < 0x1000) return;

    const std::uintptr_t levelRendererPlayer =
        *reinterpret_cast<std::uintptr_t*>((std::uintptr_t)levelRenderer +
                                           bedrocktools::sdk::offsets::LevelRenderer::mLevelRendererPlayer);
    if (!levelRendererPlayer || levelRendererPlayer < 0x1000) return;

    const Vec3 camera{*reinterpret_cast<float*>(levelRendererPlayer +
                                                bedrocktools::sdk::offsets::LevelRendererPlayer::mCamPos),
                      *reinterpret_cast<float*>(levelRendererPlayer +
                                                bedrocktools::sdk::offsets::LevelRendererPlayer::mCamPos + 4),
                      *reinterpret_cast<float*>(levelRendererPlayer +
                                                bedrocktools::sdk::offsets::LevelRendererPlayer::mCamPos + 8)};

    // Frame time from the render loop itself. The cloth is integrated on fixed
    // sub-steps inside, so a variable rate only changes how many of them run.
    const auto now = std::chrono::steady_clock::now();
    float dt = s_haveLastFrame
                   ? std::chrono::duration<float>(now - s_lastFrame).count()
                   : 1.0f / 60.0f;
    s_lastFrame = now;
    s_haveLastFrame = true;
    dt = clampf(dt, 1.0f / 240.0f, 1.0f / 10.0f);
    // Wrapped so a session that runs for days does not push the gust phase
    // into the range where a float can no longer represent the increment.
    s_time = std::fmod(s_time + dt, 1024.0f);
    ++s_frame;

    ensureMaterials();
    pruneStaleCapes();

    const std::uintptr_t colorHolderAddress =
        *reinterpret_cast<std::uintptr_t*>((std::uintptr_t)screenContext +
                                           bedrocktools::sdk::offsets::ScreenContext::mColorHolder);
    if (!colorHolderAddress || colorHolderAddress < 0x1000) return;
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

    const std::uint32_t baseColor = parseHexColor(settings->capeColor, 0xFFD23Fu);
    const float alpha = clampf(settings->capeOpacity, 0.05f, 1.0f);

    // The local player's cape sits behind the camera in first person. Only
    // simulate it when the camera can actually see it, unless the user asked
    // for the first-person cape anyway.
    const bedrocktools::sdk::AABB localBox = actorAABB(g_localPlayer);
    const bool cameraIsThirdPerson =
        hitbox::isThirdPersonCamera(camera.x, camera.y, camera.z, localBox.min.x, localBox.min.y,
                                    localBox.min.z, localBox.max.x, localBox.max.y, localBox.max.z);
    const bool drawLocal =
        settings->showLocal && (settings->showFirstPerson || cameraIsThirdPerson);

    std::vector<void*> targets;
    if (drawLocal) targets.push_back(g_localPlayer);

    if (settings->showOnPlayers && s_actorFetchNearby) {
        constexpr float kFetchRadius = 32.0f;
        Vec3 extent{kFetchRadius, kFetchRadius, kFetchRadius};
        const ActorVec actors = s_actorFetchNearby(g_localPlayer, &extent, 1);
        for (DistanceSortedActor* it = actors.begin; it && it < actors.end; ++it) {
            void* actor = it->mActor;
            if (!actor || actor == g_localPlayer) continue;
            if (!isPlayerActor(actor)) continue;
            if (s_actorIsInvisible && s_actorIsInvisible(actor)) continue;
            targets.push_back(actor);
        }
    }

    for (void* actor : targets) {
        const bedrocktools::sdk::AABB box = actorAABB(actor);
        const float distanceSquared =
            ((box.min.x + box.max.x) * 0.5f - camera.x) * ((box.min.x + box.max.x) * 0.5f - camera.x) +
            ((box.min.z + box.max.z) * 0.5f - camera.z) * ((box.min.z + box.max.z) * 0.5f - camera.z);
        if (distanceSquared > kMaxDrawDistance * kMaxDrawDistance) continue;

        if (!updateCape(actor, *settings, dt)) continue;

        auto it = s_capes.find(actor);
        if (it == s_capes.end()) continue;
        drawCloth(mesh, screenContext, material, camera, it->second.cloth, baseColor, alpha);
    }

    colorHolder[0] = savedColor[0];
    colorHolder[1] = savedColor[1];
    colorHolder[2] = savedColor[2];
    colorHolder[3] = savedColor[3];
}

void onLocalPlayerTick(void* player) { g_localPlayer = player; }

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

    bedrocktools::events::bus().subscribe<bedrocktools::events::LocalPlayerTickEvent>(
        [](auto& event) { onLocalPlayerTick(event.player); });
}

void CapePhysicsModule::onEnable() {
    if (mHookInstalled || !mRenderLevelTarget) return;
    // LevelRenderer::renderLevel is already detoured by the Hitbox module; the
    // preloader chains hooks on one target, so both see every frame.
    mHookInstalled = bedrocktools::hooks::install(mRenderLevelTarget,
                                                  reinterpret_cast<void*>(&renderLevelHook),
                                                  reinterpret_cast<void**>(&s_renderLevelOrig)) != nullptr;
}

void CapePhysicsModule::onDisable() {
    // Actor pointers do not survive the world they came from; dropping the
    // map means the next world starts from a clean slate instead of picking up
    // a cloth that was mid-swing somewhere else.
    s_capes.clear();
    s_haveLastFrame = false;
    s_time = 0.0f;
}

void CapePhysicsModule::loadConfig(const nlohmann::json& j) {
    Module::loadConfig(j);
    showOnPlayers = j.value("showOnPlayers", showOnPlayers);
    showLocal = j.value("showLocal", showLocal);
    showFirstPerson = j.value("showFirstPerson", showFirstPerson);

    if (j.contains("capeColor") && j["capeColor"].is_string()) {
        capeColor = j["capeColor"].get<std::string>();
    }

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

    const std::uint32_t color = parseHexColor(capeColor, 0xFFD23Fu);
    char hex[12];
    std::snprintf(hex, sizeof(hex), "#%06X", color & 0xFFFFFFu);
    j["capeColor"] = std::string(hex);

    j["capeOpacity"] = capeOpacity;
    j["capeScale"] = capeScale;
    j["gravity"] = gravity;
    j["airDrag"] = airDrag;
    j["windStrength"] = windStrength;
    j["clothDetail"] = clothDetail;
    j["simIterations"] = simIterations;
}
