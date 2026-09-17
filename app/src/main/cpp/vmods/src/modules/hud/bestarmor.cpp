#include "bestarmor.hpp"

#include "bestarmor_layout.hpp"
#include "huditems.hpp"

#include "core/memory/Hooks.hpp"

#include <bedrocktools/events/ContainerSlotSelectedEvent.hpp>
#include <bedrocktools/events/EventBus.hpp>
#include <bedrocktools/memory/Signatures.hpp>
#include <bedrocktools/sdk/Offsets.hpp>
#include <bedrocktools/sdk/client/ContainerScreenController.hpp>
#include <pl/ModMenu.hpp>
#include <pl/ModMenuConfig.hpp>
#include <pl/memory/Vtable.hpp>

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

constexpr const char* MinecraftLibrary = "libminecraftpe.so";

// --- Game function types -----------------------------------------------------

using RenderGuiItemNewFn = std::uint64_t (*)(
    void*, void*, void*, unsigned int, unsigned char, std::uint64_t,
    float, float, float, float, float);
using FlushImagesFn = void (*)(void*, const void*, float, const void*);
using FillRectangleFn = void (*)(void*, const void*, const void*, float);

RenderGuiItemNewFn g_renderGuiItemNewOriginal = nullptr;
bedrocktools::hooks::Handle g_renderGuiItemHook = nullptr;
bool g_renderGuiItemHooked = false;

FlushImagesFn g_flushImagesOriginal = nullptr;
bedrocktools::hooks::Handle g_flushImagesHook = nullptr;
bool g_flushImagesHooked = false;

// --- UI geometry / color structs (layouts shared with huditems.cpp) ----------

struct UiRectangle {
    float x0;
    float x1;
    float y0;
    float y1;
};

struct UiColor {
    float r;
    float g;
    float b;
    float a;
};

// MinecraftUIRenderContext vtable slots (offsets::VTable in the SDK).
constexpr std::size_t VtableFlushImages = 10;
constexpr std::size_t VtableFillRectangle = 16;
constexpr std::size_t VtableGetFullClippingRectangle = 27;

// The "ui_flush" material Bedrock's UI flushes images with. The hash must
// match the game's HashedString exactly; this is the same implementation
// huditems.cpp uses for its icon flushes.
class UiFlushMaterial {
public:
    std::uint64_t hash;
    std::string value;
    const UiFlushMaterial* lastMatch;

    UiFlushMaterial()
        : hash(computeHash("ui_flush")), value("ui_flush"), lastMatch(nullptr) {}

private:
    static std::uint64_t computeHash(std::string_view text) {
        constexpr std::uint64_t offset = 0xCBF29CE484222325ULL;
        constexpr std::uint64_t prime = 0x100000001B3ULL;
        std::uint64_t result = offset;
        for (const char character : text) {
            result = static_cast<std::uint64_t>(static_cast<unsigned char>(character)) ^ (prime * result);
        }
        return result;
    }
};

const UiFlushMaterial& uiFlushMaterial() {
    static const UiFlushMaterial material;
    return material;
}

// --- State shared between the game thread and the render thread -------------

// What the icon detour looks for: the best item of each armor type (matched
// by item pointer + damage, so the copies a screen renders from still match)
// plus the frame style, published by the game-thread scan.
struct BestEntry {
    void* item = nullptr;
    int damage = 0;
};

struct Snapshot {
    std::array<BestEntry, layout::ArmorTypeCount> best{};
    std::uint32_t color = kDefaultFrameColor;
    float opacity = 1.0f;
    float thickness = 1.5f;
    float padding = 1.0f;
};

std::mutex g_snapshotMutex;
Snapshot g_snapshot;
// Fast path for the detour: while zero, no icon can match.
std::atomic<std::size_t> g_highlightCount{0};

// Mirrors of module state the render thread is allowed to read.
std::atomic_bool g_moduleEnabled{false};
std::atomic_bool g_debugEnabled{false};
std::atomic_int g_screenDepth{0};

void publishSnapshot(const Snapshot& snapshot) {
    std::size_t highlighted = 0;
    for (const BestEntry& entry : snapshot.best) {
        if (entry.item) ++highlighted;
    }
    std::lock_guard lock(g_snapshotMutex);
    g_snapshot = snapshot;
    g_highlightCount.store(highlighted, std::memory_order_release);
}

// --- Frame capture (render thread) ------------------------------------------

// Where one of the best pieces was drawn this frame, in the game's own UI
// coordinates. Written by the icon detour, consumed by the flush detour and
// reset by onFrame - all on the render thread.
struct IconRect {
    float x = 0.0f;
    float y = 0.0f;
    float size = 0.0f;
};

std::array<IconRect, kMaxCapturedIcons> g_captured{};
std::size_t g_capturedCount = 0;
std::size_t g_iconsSeen = 0;    // icon draws the hook saw this frame
bool g_drewThisFrame = false;   // frame bars were submitted this frame

// Records where one of the best pieces was drawn. Runs on the render thread,
// right after the game drew the icon.
void captureHighlight(void* stack, float x, float y, float scale) {
    if (!stack || g_highlightCount.load(std::memory_order_acquire) == 0) return;
    if (g_capturedCount >= g_captured.size()) return;

    void* item = huditems::stackItem(stack);
    if (!item) return;

    Snapshot snapshot;
    {
        std::lock_guard lock(g_snapshotMutex);
        snapshot = g_snapshot;
    }

    bool isBest = false;
    int damage = -1;
    for (const BestEntry& entry : snapshot.best) {
        if (entry.item != item) continue;
        if (damage < 0) damage = huditems::stackDamage(stack);
        if (entry.damage == damage) {
            isBest = true;
            break;
        }
    }
    if (!isBest) return;

    const float iconSize = scale * layout::VanillaIconSize;
    if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(iconSize) || !(iconSize > 0.0f)) return;
    g_captured[g_capturedCount++] = IconRect{x, y, iconSize};
}

// ItemRenderer::renderGuiItemNew draws GUI item icons - the hotbar, the
// inventory and container screens, tooltips, and the HUD the launcher's own
// modules paint. The detour stays a pass-through unless the module is on and
// a container screen is open; then it records where a best piece was drawn,
// in the game's own UI coordinates (no scale or layout math involved).
std::uint64_t renderGuiItemNewDetour(
    void* itemRenderer, void* baseActorRenderContext, void* stack,
    unsigned int animationFrame, unsigned char flag, std::uint64_t unknown,
    float x, float y, float alpha, float mode, float scale) {
    const std::uint64_t result = g_renderGuiItemNewOriginal
        ? g_renderGuiItemNewOriginal(itemRenderer, baseActorRenderContext, stack, animationFrame,
                                     flag, unknown, x, y, alpha, mode, scale)
        : 0;
    if (mode == kOpacityFixItemMode) return result;
    if (!g_moduleEnabled.load(std::memory_order_acquire)) {
        g_capturedCount = 0;
        return result;
    }
    if (g_screenDepth.load(std::memory_order_acquire) <= 0) return result;
    ++g_iconsSeen;
    captureHighlight(stack, x, y, scale);
    return result;
}

// --- Frame drawing (render thread, inside the game's image flush) ------------

void fillUiRectangle(void* uiContext, float x, float y, float w, float h,
                     std::uint32_t argb, float opacity) {
    if (!uiContext || !(w > 0.0f) || !(h > 0.0f)) return;
    void** vtable = *reinterpret_cast<void***>(uiContext);
    if (!vtable || !vtable[VtableFillRectangle]) return;
    const UiRectangle area{x, x + w, y, y + h};
    const UiColor tint{
        static_cast<float>((argb >> 16) & 0xFF) / 255.0f,
        static_cast<float>((argb >> 8) & 0xFF) / 255.0f,
        static_cast<float>(argb & 0xFF) / 255.0f,
        1.0f};
    reinterpret_cast<FillRectangleFn>(vtable[VtableFillRectangle])(
        uiContext, &area, &tint, std::clamp(opacity, 0.0f, 1.0f));
}

// The full screen rectangle in UI coordinates, for anchoring the debug bars.
bool fullScreenRect(void* uiContext, UiRectangle& out) {
    if (!uiContext) return false;
    void** vtable = *reinterpret_cast<void***>(uiContext);
    if (!vtable || !vtable[VtableGetFullClippingRectangle]) return false;
    // getFullClippingRectangle() returns the 16-byte struct by value - the
    // same call huditems::hudMapping makes through its own function-pointer
    // typedef.
    using Fn = UiRectangle (*)(void*);
    const UiRectangle rect = reinterpret_cast<Fn>(vtable[VtableGetFullClippingRectangle])(uiContext);
    if (!std::isfinite(rect.x0) || !std::isfinite(rect.x1) ||
        !std::isfinite(rect.y0) || !std::isfinite(rect.y1) ||
        !(rect.x1 > rect.x0) || !(rect.y1 > rect.y0)) {
        return false;
    }
    out = rect;
    return true;
}

// Debug indicator bars, drawn in the same flush pass so they are visible
// inside the open screen (the Android overlay is hidden while a game screen
// is open, so it cannot be used for diagnostics either):
//   white  - a container screen is open (ScreenStateEvent chain works)
//   yellow - the icon hook saw icon draws this frame
//   green  - a best piece matched and was captured
//   cyan   - frame bars were submitted this frame
void drawDebugBars(void* uiContext, const UiRectangle& screen) {
    const bool screenOpen = g_screenDepth.load(std::memory_order_acquire) > 0;
    const struct {
        bool shown;
        std::uint32_t color;
    } bars[] = {
        {screenOpen, 0xFFFFFFFFu},
        {g_iconsSeen > 0, 0xFFFFFF00u},
        {g_capturedCount > 0, 0xFF3CE03Cu},
        {g_drewThisFrame, 0xFF00E5FFu},
    };
    for (std::size_t i = 0; i < std::size(bars); ++i) {
        if (!bars[i].shown) continue;
        fillUiRectangle(uiContext, screen.x0 + 8.0f, screen.y0 + 8.0f + 6.0f * i,
                        24.0f, 2.5f, bars[i].color, 0.9f);
    }
}

// MinecraftUIRenderContext::flushImages submits the pending UI image batch.
// Right after the game flushed its own content, the recorded frames are
// submitted through fillRectangle and flushed again - the same
// fill-then-flushImages flow the HUD icon modules' IconPainter uses - so the
// bars render on top of everything drawn so far, including the open screen.
void flushImagesDetour(void* uiContext, const void* color, float opacity, const void* material) {
    if (g_flushImagesOriginal) {
        g_flushImagesOriginal(uiContext, color, opacity, material);
    }
    if (!uiContext || !g_moduleEnabled.load(std::memory_order_acquire)) return;

    const bool debug = g_debugEnabled.load(std::memory_order_acquire);
    if (g_capturedCount == 0 && !debug) return;

    Snapshot snapshot;
    {
        std::lock_guard lock(g_snapshotMutex);
        snapshot = g_snapshot;
    }

    bool drew = false;
    const layout::FrameStyle style{snapshot.thickness, snapshot.padding};
    for (std::size_t i = 0; i < g_capturedCount && i < g_captured.size(); ++i) {
        const IconRect& icon = g_captured[i];
        for (const layout::FrameRect& rect : layout::frameRects(icon.x, icon.y, icon.size, style)) {
            fillUiRectangle(uiContext, rect.x, rect.y, rect.w, rect.h, snapshot.color, snapshot.opacity);
            drew = true;
        }
    }
    if (debug) {
        UiRectangle screen{};
        if (fullScreenRect(uiContext, screen)) drawDebugBars(uiContext, screen);
        drew = true;
    }
    if (!drew) return;

    g_drewThisFrame = true;
    // Flush the bars through the game's own image flush, with the same
    // arguments IconPainter::flushImages uses.
    if (g_flushImagesOriginal) {
        static const UiColor white{1.0f, 1.0f, 1.0f, 1.0f};
        g_flushImagesOriginal(uiContext, &white, 1.0f, &uiFlushMaterial());
    }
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
    // The frames are drawn inside the game's own screen rendering; there is
    // nothing to place in the HUD editor.
    hideInHudEditor = true;
}

BestArmorModule::~BestArmorModule() {
    g_moduleEnabled.store(false, std::memory_order_release);
    publishSnapshot(Snapshot{});
}

void BestArmorModule::onInit() {
    using namespace bedrocktools::events;

    // Resolves the item metadata helpers used by the scan (damage values,
    // inventory access, colors); also installs the shared HUD render hook,
    // which the other item HUD modules already rely on.
    huditems::initialize();

    // Where the best pieces are drawn: hook the game's GUI item icon
    // renderer. Installed once for the whole session; the detour passes
    // straight through whenever the module is off or no screen is open, and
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

    // Where the frames are drawn: hook the game's own UI image flush, so the
    // fills can be submitted (and flushed) right after the screen content.
    // The function is resolved from the MinecraftUIRenderContext vtable, the
    // same table the HUD modules call into at runtime.
    if (!g_flushImagesHooked) {
        const std::uintptr_t address = pl::memory::resolveVtableFunction(
            "24MinecraftUIRenderContext", VtableFlushImages, MinecraftLibrary);
        if (address != 0) {
            g_flushImagesHook = bedrocktools::hooks::install(
                reinterpret_cast<void*>(address),
                reinterpret_cast<void*>(&flushImagesDetour),
                reinterpret_cast<void**>(&g_flushImagesOriginal));
            g_flushImagesHooked = g_flushImagesHook != nullptr;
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
    g_moduleEnabled.store(true, std::memory_order_release);
    g_debugEnabled.store(m_debug, std::memory_order_release);
    m_forceScan = true;
}

void BestArmorModule::onDisable() {
    g_moduleEnabled.store(false, std::memory_order_release);
    publishSnapshot(Snapshot{});
    // Clear any overlay commands an older build of this module may have left.
    pl::modmenu::submitDrawCommands(moduleId, std::span<const pl::modmenu::DrawCommand>{});
}

void BestArmorModule::onFrame() {
    // The frame ended (swap): forget this frame's captures. The next frame's
    // screen rendering fills them again. Runs on the render thread, the same
    // thread the two detours run on.
    g_capturedCount = 0;
    g_iconsSeen = 0;
    g_drewThisFrame = false;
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
        // not be touched anymore, and nothing may be highlighted.
        m_controller = nullptr;
        publishSnapshot(Snapshot{});
    }
}

void BestArmorModule::scan() {
    std::array<layout::Candidate, kMaxCandidates> candidates{};
    std::array<BestEntry, kMaxCandidates> entries{};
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
        const int damage = huditems::stackDamage(stackPtr);
        stats.damage = damage;
        candidates[count] = layout::Candidate{type, layout::armorScore(stats), true};
        entries[count] = BestEntry{huditems::stackItem(stackPtr), damage};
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
        snapshot.best[type] = entries[static_cast<std::size_t>(summary.best)];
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
                           "The frame is drawn inside the game's own screen rendering, so it "
                           "follows any GUI scale and layout.";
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

        auto debug = node("m_debug", "Debug Indicators", "rules", ConfigControlTypeV2::Toggle);
        debug.section = "rules_screens";
        debug.advanced = true;
        debug.description = "Diagnostic aid: draws small colored bars in the top-left corner of "
                            "the screen - white: a screen is open, yellow: the icon hook sees "
                            "icons, green: a best piece matched, cyan: frames were drawn. Tells "
                            "apart a build that does not route screen icons through the hooked "
                            "renderer from other problems.";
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
    if (json.contains("m_debug")) m_debug = json["m_debug"].get<bool>();
    g_debugEnabled.store(m_debug, std::memory_order_release);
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
