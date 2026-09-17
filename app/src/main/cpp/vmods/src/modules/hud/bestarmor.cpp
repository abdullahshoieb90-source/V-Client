#include "bestarmor.hpp"

#include "bestarmor_layout.hpp"
#include "huditems.hpp"
#include "modules/ModuleRegistry.hpp"

#include "core/memory/Hooks.hpp"

#include <bedrocktools/events/ContainerSlotSelectedEvent.hpp>
#include <bedrocktools/events/EventBus.hpp>
#include <bedrocktools/memory/Signatures.hpp>
#include <bedrocktools/sdk/Offsets.hpp>
#include <bedrocktools/sdk/client/ContainerScreenController.hpp>
#include <pl/ModMenu.hpp>
#include <pl/ModMenuConfig.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

namespace layout = bedrocktools::bestarmor;
namespace huditems = bedrocktools::huditems;

using bedrocktools::sdk::ContainerScreenController;
using bedrocktools::sdk::ItemStack;

// Player inventory (36) + worn armor (4) + the largest storage container
// screen (a double chest, 54) - everything one scan ever looks at.
constexpr std::size_t kMaxCandidates = 96;

// How often the open screen is re-scanned while nothing else happens; item
// moves the player makes are also picked up immediately through the
// ContainerSlotSelectedEvent. 150 ms is far below human perception of "the
// frame followed me moving the item".
constexpr auto kScanInterval = std::chrono::milliseconds(150);

constexpr std::uint32_t kDefaultFrameColor = 0xFF3CE03Cu; // "#3CE03C"

// ItemRenderer::renderGuiItemNew mode 20 is the extra pass the HUD modules
// use to fix dyed-leather transparency; it renders the same stack again, so
// the frame is skipped for it and captured for the regular pass only.
constexpr float kOpacityFixItemMode = 20.0f;

// Every captured icon spawns four frame bars; 16 icons per frame are plenty
// (grid + armor slots + cursor item + hotbar copies).
constexpr std::size_t kMaxCapturedIcons = 16;
constexpr std::size_t kBarsPerIcon = 4;

using RenderGuiItemNewFn = std::uint64_t (*)(
    void*, void*, void*, unsigned int, unsigned char, std::uint64_t,
    float, float, float, float, float);

RenderGuiItemNewFn g_renderGuiItemNewOriginal = nullptr;
bedrocktools::hooks::Handle g_renderGuiItemHook = nullptr;
bool g_renderGuiItemHooked = false;

// --- State shared between the game thread and the render thread -------------

// What the icon detour looks for: the best stack of each armor type plus the
// frame style, published by the game-thread scan.
struct Snapshot {
    std::array<void*, layout::ArmorTypeCount> stacks{};
    std::uint32_t color = kDefaultFrameColor;
    float opacity = 1.0f;
    float thickness = 1.5f;
    float padding = 1.0f;
};

std::mutex g_snapshotMutex;
Snapshot g_snapshot;
// Fast path for the detour: while zero, no icon can match.
std::atomic<std::size_t> g_highlightCount{0};

// Mirrors of module/screen state the render thread is allowed to read.
std::atomic_bool g_moduleEnabled{false};
std::atomic_int g_screenDepth{0};

void publishSnapshot(const Snapshot& snapshot) {
    std::size_t highlighted = 0;
    for (void* stack : snapshot.stacks) {
        if (stack) ++highlighted;
    }
    std::lock_guard lock(g_snapshotMutex);
    g_snapshot = snapshot;
    g_highlightCount.store(highlighted, std::memory_order_release);
}

// --- Frame capture (render thread) ------------------------------------------

// The UI-coordinate -> overlay-pixel mapping of the current frame, refreshed
// by the shared HUD render pass (the same mapping the HUD icon modules paint
// through: launcher overlay units -> MinecraftUIRenderContext coordinates,
// derived from getFullClippingRectangle and the overlay surface size). Both
// the HUD pass and the screen's icon rendering use the game's one global UI
// coordinate space, so the inverse of this mapping places the frames exactly.
huditems::HudMapping g_hudMapping{};

// One frame bar, already converted into launcher overlay pixels. Written by
// the icon detour while the screen renders, consumed (and reset) by onFrame
// at the frame's swap - both on the render thread.
struct OverlayRect {
    float x = 0.0f;
    float y = 0.0f;
    float w = 0.0f;
    float h = 0.0f;
};

std::array<OverlayRect, kMaxCapturedIcons * kBarsPerIcon> g_captured{};
std::atomic<std::size_t> g_capturedCount{0};

// Converts one frame bar from the game's UI coordinates into overlay pixels.
OverlayRect toOverlay(const layout::FrameRect& rect) {
    OverlayRect result;
    result.x = (rect.x - g_hudMapping.originX) / g_hudMapping.scaleX;
    result.y = (rect.y - g_hudMapping.originY) / g_hudMapping.scaleY;
    result.w = rect.w / g_hudMapping.scaleX;
    result.h = rect.h / g_hudMapping.scaleY;
    return result;
}

// Records where one of the best pieces was drawn this frame. Runs on the
// render thread, right after the game drew the icon.
void captureHighlight(void* stack, float x, float y, float scale) {
    if (!stack || !g_hudMapping.valid) return;
    if (g_highlightCount.load(std::memory_order_acquire) == 0) return;

    Snapshot snapshot;
    {
        std::lock_guard lock(g_snapshotMutex);
        snapshot = g_snapshot;
    }

    bool isBest = false;
    for (void* best : snapshot.stacks) {
        if (best == stack) {
            isBest = true;
            break;
        }
    }
    if (!isBest) return;

    const float iconSize = scale * layout::VanillaIconSize;
    if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(iconSize) || !(iconSize > 0.0f)) return;

    std::size_t count = g_capturedCount.load(std::memory_order_relaxed);
    if (count + kBarsPerIcon > g_captured.size()) return;

    const layout::FrameStyle style{snapshot.thickness, snapshot.padding};
    for (const layout::FrameRect& rect : layout::frameRects(x, y, iconSize, style)) {
        const OverlayRect overlay = toOverlay(rect);
        if (!(overlay.w > 0.0f) || !(overlay.h > 0.0f)) continue;
        // The same stack may be drawn more than once per frame (different
        // passes); identical bars are kept only once.
        bool duplicate = false;
        for (std::size_t i = 0; i < count; ++i) {
            const OverlayRect& existing = g_captured[i];
            if (existing.x == overlay.x && existing.y == overlay.y &&
                existing.w == overlay.w && existing.h == overlay.h) {
                duplicate = true;
                break;
            }
        }
        if (duplicate) continue;
        if (count >= g_captured.size()) break;
        g_captured[count++] = overlay;
    }
    g_capturedCount.store(count, std::memory_order_release);
}

// ItemRenderer::renderGuiItemNew draws every GUI item icon - the hotbar, the
// inventory and container screens, tooltips, and the HUD the launcher's own
// modules paint. The detour stays a pass-through unless the module is on, a
// container screen is open and the drawn stack is one of the best pieces;
// then it records where the icon was drawn, and onFrame turns the recorded
// rectangles into the overlay frame - drawn on top of the screen, so it is
// always visible.
std::uint64_t renderGuiItemNewDetour(
    void* itemRenderer, void* baseActorRenderContext, void* stack,
    unsigned int animationFrame, unsigned char flag, std::uint64_t unknown,
    float x, float y, float alpha, float mode, float scale) {
    const std::uint64_t result = g_renderGuiItemNewOriginal
        ? g_renderGuiItemNewOriginal(itemRenderer, baseActorRenderContext, stack, animationFrame,
                                     flag, unknown, x, y, alpha, mode, scale)
        : 0;
    if (mode == kOpacityFixItemMode) return result;
    if (!g_moduleEnabled.load(std::memory_order_acquire)) return result;
    if (g_screenDepth.load(std::memory_order_acquire) <= 0) return result;
    captureHighlight(stack, x, y, scale);
    return result;
}

void renderListener(void* context, void* client, void* user) {
    auto* module = static_cast<BestArmorModule*>(user);
    if (module && module->enabled) module->renderNative(context, client);
}

const std::string& containerCollection() {
    static const std::string collection(ContainerScreenController::ContainerCollection);
    return collection;
}

} // namespace

BestArmorModule::BestArmorModule()
    : Module("Best Armor",
             "Draws a green frame around the strongest helmet, chestplate, leggings and boots "
             "while the inventory or a container screen is open, so the best of a pile of "
             "armor is visible at a glance.") {
    // The frames are placed from the game's own icon rendering; there is
    // nothing to drag in the HUD editor.
    hideInHudEditor = true;
}

BestArmorModule::~BestArmorModule() {
    huditems::removeRenderListener(renderListener, this);
    g_moduleEnabled.store(false, std::memory_order_release);
    g_capturedCount.store(0, std::memory_order_relaxed);
    publishSnapshot(Snapshot{});
}

void BestArmorModule::onInit() {
    using namespace bedrocktools::events;

    // The shared HUD render pass hands over the frame's coordinate mapping;
    // the icon renderer signature is what the frames are placed from.
    huditems::initialize();
    huditems::addRenderListener(renderListener, this);

    // Installed once for the whole session; the detour passes straight
    // through whenever the module is off or no container screen is open, and
    // chains safely with any other hook on the same function.
    if (!g_renderGuiItemHooked) {
        const std::uintptr_t address = bedrocktools::memory::resolve(
            bedrocktools::memory::SignatureId::ItemRendererRenderGuiItemNew);
        if (address != 0) {
            g_renderGuiItemHook = bedrocktools::hooks::install(
                reinterpret_cast<void*>(address),
                reinterpret_cast<void*>(&renderGuiItemNewDetour),
                reinterpret_cast<void**>(&g_renderGuiItemNewOriginal));
            g_renderGuiItemHooked = g_renderGuiItemHook != nullptr;
        }
    }

    // The open screen: the game hands over the controller that owns the
    // container's slots (the player's own inventory screen included).
    bus().subscribe<ScreenStateEvent>([this](auto& event) { onScreenState(event); });

    // Any slot press in the open screen may have moved an item; rescan on
    // the next update instead of waiting for the interval.
    bus().subscribe<ContainerSlotSelectedEvent>([this](const auto& event) {
        if (event.afterSelection && enabled) m_forceScan = true;
    });

    // Scanning runs on the game's own update, the thread the container
    // screen and the inventory are touched on.
    bus().subscribe<ClientInstanceUpdateEvent>([this](const auto& event) { onClientUpdate(event); });
}

void BestArmorModule::onEnable() {
    g_capturedCount.store(0, std::memory_order_relaxed);
    g_moduleEnabled.store(true, std::memory_order_release);
    m_forceScan = true;
}

void BestArmorModule::onDisable() {
    g_moduleEnabled.store(false, std::memory_order_release);
    g_capturedCount.store(0, std::memory_order_relaxed);
    publishSnapshot(Snapshot{});
    // Clear the overlay immediately; onFrame stops running for disabled
    // modules, so this is the only chance to remove a frame that is on
    // screen while the module is turned off.
    pl::modmenu::submitDrawCommands(moduleId, std::span<const pl::modmenu::DrawCommand>{});
}

void BestArmorModule::onFrame() {
    // Runs at the frame's swap, after the screen drew its icons: everything
    // captureHighlight recorded for this frame becomes overlay draw commands,
    // which the Android HUD overlay composits on top of the open screen.
    std::vector<pl::modmenu::DrawCommand> commands;
    const std::size_t count = g_capturedCount.load(std::memory_order_acquire);
    const bool screenOpen = g_screenDepth.load(std::memory_order_acquire) > 0;
    if (count > 0 && screenOpen) {
        Snapshot snapshot;
        {
            std::lock_guard lock(g_snapshotMutex);
            snapshot = g_snapshot;
        }
        const std::uint32_t color = huditems::withOpacity(snapshot.color, snapshot.opacity);
        commands.reserve(count);
        for (std::size_t i = 0; i < count && i < g_captured.size(); ++i) {
            pl::modmenu::DrawCommand command;
            command.type = pl::modmenu::DrawCommandType::RectFilled;
            command.x = g_captured[i].x;
            command.y = g_captured[i].y;
            command.w = g_captured[i].w;
            command.h = g_captured[i].h;
            command.color = color;
            commands.push_back(std::move(command));
        }
    }
    const std::size_t submitted = commands.size();
    g_capturedCount.store(0, std::memory_order_release);
    if (m_debug && screenOpen) {
        // Diagnostic: how many frame bars the icon hook captured this frame.
        // A constant 0 means this build does not draw screen icons through
        // the hooked ItemRenderer function; bars > 0 without a visible frame
        // would point at the overlay instead.
        pl::modmenu::DrawCommand text;
        text.type = pl::modmenu::DrawCommandType::Text;
        text.x = 16.0f;
        text.y = 60.0f;
        text.size = 14.0f;
        text.color = 0xFFFFFFFFu;
        text.text = "Best Armor: " + std::to_string(submitted / kBarsPerIcon) + " icons captured";
        commands.push_back(std::move(text));
    }
    pl::modmenu::submitDrawCommands(moduleId, commands);
}

void BestArmorModule::renderNative(void* context, void* client) {
    (void)client;
    if (!context) return;
    g_hudMapping = huditems::hudMapping(context);
}

void BestArmorModule::onClientUpdate(const bedrocktools::events::ClientInstanceUpdateEvent& event) {
    m_client = event.clientInstance;
    if (!enabled || m_depth <= 0) return;

    const Clock::time_point now = Clock::now();
    if (!m_forceScan && now < m_nextScanAt) return;
    m_forceScan = false;
    m_nextScanAt = now + kScanInterval;
    scan();
}

void BestArmorModule::onScreenState(const bedrocktools::events::ScreenStateEvent& event) {
    using namespace bedrocktools::events;
    if (event.screen != ScreenKind::Container) return;

    if (event.phase == ScreenPhase::Opened) {
        ++m_depth;
        g_screenDepth.store(m_depth, std::memory_order_release);
        m_controller = event.controller;
        // Rank what the screen shows right away rather than one interval
        // later; the frame should be there when the screen fades in.
        m_forceScan = true;
        return;
    }

    if (m_depth > 0) --m_depth;
    g_screenDepth.store(m_depth, std::memory_order_release);
    if (m_depth == 0 || event.controller == m_controller) {
        // The screen the slots were read from is gone; its controller must
        // not be touched anymore, and no frame may linger.
        m_controller = nullptr;
        publishSnapshot(Snapshot{});
    }
}

void BestArmorModule::scan() {
    std::array<layout::Candidate, kMaxCandidates> candidates{};
    std::array<void*, kMaxCandidates> stacks{};
    std::size_t count = 0;

    const auto addStack = [&](void* stackPtr) {
        if (!stackPtr || count >= kMaxCandidates) return;
        const ItemStack stack(stackPtr);
        if (stack.empty()) return;

        // An empty name means the build cannot resolve item identifiers;
        // such an item is never ranked (fail closed, never mis-ranked).
        const std::string name = layout::unqualifiedLowerName(stack.rawNameId());
        if (name.empty()) return;
        const layout::ArmorType type = layout::armorTypeFromName(name);
        if (type == layout::ArmorType::None) return;

        layout::ArmorStats stats;
        stats.tier = layout::armorMaterialTier(name);
        stats.maxDamage = stack.maxDamage();
        stats.damage = huditems::stackDamage(stackPtr);
        candidates[count] = layout::Candidate{type, layout::armorScore(stats), true};
        stacks[count] = stackPtr;
        ++count;
    };

    // The player's side of the screen: the full inventory (hotbar + grid)
    // and, unless disabled, the armor being worn - its slots are shown in
    // the inventory screen too, and a frame on them answers "is what I wear
    // still the best?".
    void* player = m_client ? huditems::getLocalPlayer(m_client) : nullptr;
    if (player) {
        const huditems::ContainerSlots inventory = huditems::playerInventory(player);
        for (std::size_t i = 0; i < inventory.count; ++i) addStack(inventory.stack(i));
        if (m_includeEquipped) {
            const huditems::EquipmentStacks equipment = huditems::getEquipmentStacks(player);
            for (void* armor : equipment.armor) addStack(armor);
        }
    }

    // The container side of the screen (chest, barrel, shulker box, ...).
    // Unbound collections and out-of-range indices return null, so probing
    // is safe on the player's own inventory screen as well.
    if (m_containers && m_controller) {
        const ContainerScreenController controller(m_controller);
        for (int slot = 0; slot < ContainerScreenController::MaxContainerSlots; ++slot) {
            addStack(controller.itemStack(containerCollection(), slot));
        }
    }

    Snapshot snapshot;
    snapshot.color = huditems::parseColor(m_color, kDefaultFrameColor);
    snapshot.opacity = std::clamp(m_opacity, 0.05f, 1.0f);
    snapshot.thickness = std::clamp(m_thickness, 0.25f, 6.0f);
    snapshot.padding = std::clamp(m_padding, 0.0f, 4.0f);

    const layout::Selection selection = layout::selectBest(candidates.data(), count);
    for (std::size_t type = 0; type < layout::ArmorTypeCount; ++type) {
        const layout::TypeSummary& summary = selection.types[type];
        if (summary.best < 0) continue;
        if (m_onlyWhenMultiple && summary.count < 2) continue;
        snapshot.stacks[type] = stacks[static_cast<std::size_t>(summary.best)];
    }
    publishSnapshot(snapshot);
}

void BestArmorModule::onMenuRegistered() {
    using namespace pl::modmenu;
    ConfigSchemaBuilder schema;
    schema.defaultCategory("highlight")
        .category("highlight", "Highlight", "The frame drawn around the strongest armor")
        .category("rules", "Rules", "Which pieces are compared, and where they are framed");

    auto node = [](std::string key, std::string title, std::string category, ConfigControlTypeV2 type) {
        ConfigNodeV2 value;
        value.id = key;
        value.key = std::move(key);
        value.title = std::move(title);
        value.category = std::move(category);
        value.type = type;
        return value;
    };
    auto section = [&](const char* id, const char* title, const char* category) {
        auto value = node(id, title, category, ConfigControlTypeV2::Section);
        value.key.clear();
        schema.node(std::move(value));
    };
    auto slider = [&](const char* key, std::string title, const char* category,
                      const char* sectionId, const char* min, const char* max,
                      const char* step, const char* unit = " ui",
                      const char* enabledKey = nullptr) {
        auto value = node(key, std::move(title), category, ConfigControlTypeV2::SliderFloat);
        value.section = sectionId;
        value.minValue = min;
        value.maxValue = max;
        value.step = step;
        value.unit = unit;
        if (enabledKey) value.visibleWhen = {{enabledKey, ConfigConditionOpV2::Truthy, {}}};
        schema.node(std::move(value));
    };

    section("frame_look", "Frame", "highlight");
    {
        auto color = node("m_color", "Frame Color", "highlight", ConfigControlTypeV2::Color);
        color.section = "frame_look";
        color.defaultValue = "#3CE03C";
        color.description = "The outline drawn around the strongest armor; green by default.";
        schema.node(std::move(color));
    }
    slider("m_opacity", "Frame Opacity", "highlight", "frame_look", "0.05", "1", "0.05", "");
    slider("m_thickness", "Frame Thickness", "highlight", "frame_look", "0.25", "6", "0.25");
    slider("m_padding", "Frame Padding", "highlight", "frame_look", "0", "4", "0.25");

    section("rules_ranking", "Ranking", "rules");
    {
        auto info = node("ranking_help", "How Armor Is Ranked", "rules", ConfigControlTypeV2::Info);
        info.key.clear();
        info.section = "rules_ranking";
        info.description = "The best helmet, chestplate, leggings and boots are each framed. "
                           "Material decides first (leather < copper < gold < chainmail < iron < "
                           "turtle < diamond < netherite); two pieces of the same material are "
                           "separated by remaining durability. Enchantments are not counted yet. "
                           "The frame is placed from the game's own icon rendering and drawn on "
                           "top of the screen, so it follows any GUI scale and layout.";
        schema.node(std::move(info));

        auto equipped = node("m_includeEquipped", "Compare Worn Armor", "rules", ConfigControlTypeV2::Toggle);
        equipped.section = "rules_ranking";
        equipped.description = "Includes the armor you are wearing. When it is the strongest, "
                               "its slot in the inventory screen is the one framed.";
        schema.node(std::move(equipped));

        auto multiple = node("m_onlyWhenMultiple", "Only When Comparing", "rules", ConfigControlTypeV2::Toggle);
        multiple.section = "rules_ranking";
        multiple.description = "Frames a type only while at least two pieces of it are around; "
                               "off by default so your best piece is always marked.";
        schema.node(std::move(multiple));
    }
    section("rules_screens", "Screens", "rules");
    {
        auto containers = node("m_containers", "Storage Containers", "rules", ConfigControlTypeV2::Toggle);
        containers.section = "rules_screens";
        containers.description = "Also ranks armor in an opened chest, barrel or shulker box "
                                 "and frames the best pieces there.";
        schema.node(std::move(containers));

        auto debug = node("m_debug", "Debug Capture Counter", "rules", ConfigControlTypeV2::Toggle);
        debug.section = "rules_screens";
        debug.advanced = true;
        debug.description = "Diagnostic aid: shows how many icons the renderer hook captured "
                            "while a screen is open. A constant 0 means this game build does "
                            "not route screen icons through the hooked function.";
        schema.node(std::move(debug));
    }
    section("activation", "Shortcut", "rules");
    {
        auto toggleKey = node("keybind", "Toggle Keybind", "rules", ConfigControlTypeV2::Keybind);
        toggleKey.section = "activation";
        schema.node(std::move(toggleKey));
    }

    pl::modmenu::setConfigSchemaJson(moduleId, schema.toJson());
}

void BestArmorModule::loadConfig(const nlohmann::json& json) {
    Module::loadConfig(json);
    if (json.contains("m_color")) m_color = json["m_color"].get<std::string>();
    if (json.contains("m_opacity")) m_opacity = std::clamp(json["m_opacity"].get<float>(), 0.05f, 1.0f);
    if (json.contains("m_thickness")) m_thickness = std::clamp(json["m_thickness"].get<float>(), 0.25f, 6.0f);
    if (json.contains("m_padding")) m_padding = std::clamp(json["m_padding"].get<float>(), 0.0f, 4.0f);
    if (json.contains("m_includeEquipped")) m_includeEquipped = json["m_includeEquipped"].get<bool>();
    if (json.contains("m_onlyWhenMultiple")) m_onlyWhenMultiple = json["m_onlyWhenMultiple"].get<bool>();
    if (json.contains("m_containers")) m_containers = json["m_containers"].get<bool>();
    // Apply the (possibly new) frame style to an already open screen.
    m_forceScan = true;
}

void BestArmorModule::saveConfig(nlohmann::json& json) {
    Module::saveConfig(json);
    json["m_color"] = m_color;
    json["m_opacity"] = m_opacity;
    json["m_thickness"] = m_thickness;
    json["m_padding"] = m_padding;
    json["m_includeEquipped"] = m_includeEquipped;
    json["m_onlyWhenMultiple"] = m_onlyWhenMultiple;
    json["m_containers"] = m_containers;
    json["m_debug"] = m_debug;
}
