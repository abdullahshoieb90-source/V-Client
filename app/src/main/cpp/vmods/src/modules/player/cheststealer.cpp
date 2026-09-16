#include "cheststealer.hpp"

#include "core/GameHooks.hpp"
#include "launcher/KeyInjection.hpp"

#include <bedrocktools/events/EventBus.hpp>
#include <bedrocktools/memory/Signatures.hpp>
#include <bedrocktools/sdk/Memory.hpp>
#include <bedrocktools/sdk/Offsets.hpp>
#include <bedrocktools/sdk/client/ContainerScreenController.hpp>
#include <bedrocktools/sdk/render/Block.hpp>
#include <bedrocktools/sdk/world/Actor.hpp>
#include <bedrocktools/sdk/world/Dimension.hpp>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace {

using Clock = std::chrono::steady_clock;
using TimePoint = Clock::time_point;

namespace off = bedrocktools::sdk::offsets;

using bedrocktools::sdk::BlockPos;
using bedrocktools::sdk::ContainerScreenController;
using bedrocktools::sdk::ItemStack;

constexpr int kMinDelayMs = 1;
constexpr int kMaxDelayMs = 1000;

// The container screen arrives one server round trip after the interaction that
// opened it, so the arming flag lives for a moment instead of being consumed by
// the next event.
constexpr auto kArmWindow = std::chrono::milliseconds(1000);

// After asking the game to close the screen, try the native Escape bridge if
// Android Back did not close it promptly. If neither path works, the session
// ends quietly instead of injecting a key again and again.
constexpr auto kCloseFallbackDelay = std::chrono::milliseconds(350);
constexpr auto kCloseTimeout = std::chrono::milliseconds(1500);

// How often an emptied container is looked at again while its screen stays open
// with Auto Close turned off.
constexpr auto kEmptyInterval = std::chrono::milliseconds(250);

// A block name longer than this is not a block name; the check keeps a garbage
// read out of the string comparison below.
constexpr std::size_t kMaxNameLength = 64;

const std::string& containerCollection() {
    static const std::string collection(ContainerScreenController::ContainerCollection);
    return collection;
}

std::string toLower(std::string_view text) {
    std::string result;
    result.reserve(text.size());
    for (const char character : text) {
        result.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(character))));
    }
    return result;
}

std::string unqualifiedItemName(std::string_view rawName) {
    const auto separator = rawName.rfind(':');
    if (separator != std::string_view::npos) rawName.remove_prefix(separator + 1);
    return toLower(rawName);
}

bool isArmorName(std::string_view name) {
    // All vanilla material variants (including turtle/copper and future
    // materials that follow the same identifiers) share these suffixes.
    // Horse/wolf armor and elytra are equipment too, even though they do not
    // occupy one of the player's four ordinary armor slots.
    return name.ends_with("_helmet") ||
           name.ends_with("_chestplate") ||
           name.ends_with("_leggings") ||
           name.ends_with("_boots") ||
           name.ends_with("_armor") ||
           name == "elytra";
}

bool isKnownToolName(std::string_view name) {
    // maxDamage() below catches normal damageable tools and weapons. These
    // identifier checks are a fallback for a behavior pack (or future build)
    // that reports one of the familiar tool kinds as non-damageable.
    if (name.ends_with("_sword") ||
        name.ends_with("_pickaxe") ||
        name.ends_with("_axe") ||
        name.ends_with("_shovel") ||
        name.ends_with("_hoe") ||
        name.ends_with("_spear")) {
        return true;
    }

    constexpr std::string_view names[] = {
        "bow", "crossbow", "trident", "mace", "shield", "shears",
        "fishing_rod", "flint_and_steel", "brush", "carrot_on_a_stick",
        "warped_fungus_on_a_stick",
    };
    for (const std::string_view known : names) {
        if (name == known) return true;
    }
    return false;
}

enum class ItemCategory {
    Unknown,
    Block,
    Armor,
    Tool,
    Other,
};

ItemCategory classifyItem(const ItemStack& stack) {
    if (stack.empty()) return ItemCategory::Unknown;

    // mBlock is authoritative and supports custom/future placeable blocks
    // without maintaining a list of hundreds of identifiers.
    if (stack.isBlock()) return ItemCategory::Block;

    // Armor must be recognized before maxDamage(): ordinary armor is
    // damageable too and would otherwise be grouped with tools.
    const std::string name = unqualifiedItemName(stack.rawNameId());
    if (name.empty()) return ItemCategory::Unknown;
    if (isArmorName(name)) return ItemCategory::Armor;
    if (stack.maxDamage() > 0 || isKnownToolName(name)) return ItemCategory::Tool;
    return ItemCategory::Other;
}

struct ItemFilters {
    bool blocks = true;
    bool armor = true;
    bool tools = true;
    bool other = true;

    bool all() const { return blocks && armor && tools && other; }
};

bool shouldTake(const ItemFilters& filters, const ItemStack& stack) {
    // Preserve the original module behavior, including on a build where
    // item-name resolution is unavailable, when every category is selected.
    if (filters.all()) return !stack.empty();

    switch (classifyItem(stack)) {
        case ItemCategory::Block:
            return filters.blocks;
        case ItemCategory::Armor:
            return filters.armor;
        case ItemCategory::Tool:
            return filters.tools;
        case ItemCategory::Other:
            return filters.other;
        case ItemCategory::Unknown:
            // A selective filter must never move an item it cannot classify.
            return false;
    }
    return false;
}

// What a block name means to this module: a container to empty, and the slots
// the game binds for it.
struct StorageBlock {
    bool storage = false;
    int slots = 0;
    // Chests merge with the chest beside them, which is the one container whose
    // grid is larger than the block's own.
    bool merges = false;
};

// Storage blocks the module empties, with the slot count of their screen. The
// names are the ones the game reports for a block (Storage ESP classifies the
// same set), with the namespace stripped, so a new container kind stays
// harmless until it is listed here.
StorageBlock classifyStorageBlock(std::string_view rawName) {
    constexpr std::string_view kNamespace = "minecraft:";
    std::string_view name = rawName;
    if (name.starts_with(kNamespace)) name.remove_prefix(kNamespace.size());
    if (name.empty()) return {};

    // Copper chests ship as one block per oxidation stage and again per waxed
    // stage ("copper_chest", "exposed_copper_chest", ...).
    if (name == "chest" || name == "trapped_chest" || name == "copper_chest" || name.ends_with("_copper_chest")) {
        return {true, 27, true};
    }
    if (name == "ender_chest" || name == "barrel") return {true, 27, false};
    // Colored boxes are "<color>_shulker_box"; the undyed one has shipped under
    // two names across versions.
    if (name == "shulker_box" || name == "undyed_shulker_box" || name.ends_with("_shulker_box")) {
        return {true, 27, false};
    }
    if (name == "hopper") return {true, 5, false};
    if (name == "dispenser" || name == "dropper") return {true, 9, false};
    return {};
}

// ClientInstance::getLocalPlayer through the vtable. The launcher modules run
// inside the mod library itself, where the BedrockToolsPlus API lookup
// (sdk::ClientInstance::current) resolves nothing, so the same direct call the
// HUD modules make is used here.
void* localPlayer() {
    void* client = bedrocktools::core::gamehooks::clientInstance();
    if (!client) return nullptr;
    auto** vtable = *reinterpret_cast<void***>(client);
    if (!vtable) return nullptr;
    const auto getLocalPlayer = vtable[off::VTable::ClientInstanceGetLocalPlayer];
    if (!getLocalPlayer) return nullptr;
    return reinterpret_cast<void* (*)(void*)>(getLocalPlayer)(client);
}

using BlockSourceGetBlockFn = const void* (*)(void*, const BlockPos*, int);

// The address is cached by the memory module, so the lookup is a table read;
// the static keeps the cast out of the hot path anyway.
BlockSourceGetBlockFn getBlockFunction() {
    static BlockSourceGetBlockFn function = reinterpret_cast<BlockSourceGetBlockFn>(
        bedrocktools::memory::resolve(bedrocktools::memory::SignatureId::BlockSourceGetBlock));
    return function;
}

// The block at one position, or null when the position sits in a region that is
// not loaded (unloaded chunks must not be read).
const bedrocktools::sdk::Block* blockAt(bedrocktools::sdk::Actor* player, const BlockPos& position) {
    const auto getBlock = getBlockFunction();
    if (!player || !getBlock) return nullptr;
    auto* dimension = player->dimension();
    if (!dimension) return nullptr;
    auto* region = dimension->blockSource();
    if (!region) return nullptr;
    const void* block = getBlock(region, &position, 0);
    if (!block) return nullptr;
    const auto* named = static_cast<const bedrocktools::sdk::Block*>(block);
    if (reinterpret_cast<std::uintptr_t>(named->blockType()) < 0x1000) return nullptr;
    return named;
}

// The name of the block at one position, or an empty string when it cannot be
// read.
std::string blockNameAt(bedrocktools::sdk::Actor* player, const BlockPos& position) {
    const auto* block = blockAt(player, position);
    if (!block) return {};
    const std::string* fullName = block->fullName();
    if (!fullName || !fullName->data() || fullName->empty() || fullName->size() > kMaxNameLength) return {};
    return toLower(*fullName);
}

// Is the block at this position a container this module empties? On the way out
// `slots` holds the number of slots its screen binds - a single chest 27, the
// double chest two blocks make 54, a hopper 5, a dispenser 9.
bool storageBlockAt(bedrocktools::sdk::Actor* player, const BlockPos& position, int& slots) {
    const std::string name = blockNameAt(player, position);
    if (name.empty()) return false;

    const StorageBlock kind = classifyStorageBlock(name);
    if (!kind.storage) return false;
    slots = kind.slots;
    if (!kind.merges) return true;

    constexpr BlockPos kNeighbours[] = {{1, 0, 0}, {-1, 0, 0}, {0, 0, 1}, {0, 0, -1}};
    for (const auto& offset : kNeighbours) {
        const BlockPos neighbour{position.x + offset.x, position.y + offset.y, position.z + offset.z};
        if (blockNameAt(player, neighbour) != name) continue;
        slots = 54;
        break;
    }
    return true;
}

// Is the block at this position a container this module empties?
bool isStorageBlock(bedrocktools::sdk::Actor* player, const BlockPos& position) {
    int slots = 0;
    return storageBlockAt(player, position, slots);
}

// How many slots does an open container screen bind? If the screen belongs
// to a block interaction that was armed and verified in the local world, the
// count comes from that block. On dedicated servers (such as CubeCraft) where
// chests open without a local UseItemOn event, or where server-side plugins
// serve virtual/custom container screens, scan the bound container collection
// up to MaxContainerSlots to detect the accessible range.
int detectContainerSlots(const ContainerScreenController& controller) {
    const std::string& collection = containerCollection();
    int lastOccupied = -1;
    for (int slot = 0; slot < ContainerScreenController::MaxContainerSlots; ++slot) {
        if (!controller.stack(collection, slot).empty()) {
            lastOccupied = slot;
        }
    }
    // If items were found, choose the smallest standard container size that covers them.
    if (lastOccupied >= 27) return 54;
    if (lastOccupied >= 9) return 27;
    if (lastOccupied >= 5) return 9;
    if (lastOccupied >= 0) return 5;
    // Empty container: fall back to a single chest size (27 slots).
    return 27;
}

// What one look at the container's collection found: which slots hold an item
// matching the enabled item types and how much is in them.
struct ContainerSnapshot {
    int occupied[ContainerScreenController::MaxContainerSlots]{};
    int stacks = 0;
    int items = 0;

    // The matching slot the next attempt starts at: the first one at or after
    // `from`, wrapping around to the front of the container. A slot that
    // refused a move is skipped that way instead of being retried forever.
    int slotFrom(int from) const {
        if (stacks == 0) return -1;
        for (int index = 0; index < stacks; ++index) {
            if (occupied[index] >= from) return occupied[index];
        }
        return occupied[0];
    }
};

ContainerSnapshot scanContainer(
    const ContainerScreenController& controller,
    int slots,
    const ItemFilters& filters) {
    ContainerSnapshot snapshot;
    const std::string& collection = containerCollection();
    const int limit = std::clamp(slots, 0, ContainerScreenController::MaxContainerSlots);
    for (int slot = 0; slot < limit; ++slot) {
        const ItemStack stack = controller.stack(collection, slot);
        if (stack.empty() || !shouldTake(filters, stack)) continue;
        snapshot.occupied[snapshot.stacks++] = slot;
        snapshot.items += stack.count();
    }
    return snapshot;
}

}

ChestStealerModule::ChestStealerModule()
    : Module("ChestStealer", "Quick-moves selected item categories from the container you open.") {}

ChestStealerModule::~ChestStealerModule() = default;

void ChestStealerModule::onInit() {
    using namespace bedrocktools::events;

    // Arming: an interaction with a storage block is the only thing that may
    // start a session.
    bus().subscribe<GameModeActionEvent>([this](auto& event) { onGameModeAction(event); });

    // The container screen itself: the game tells us when it opens and closes,
    // and hands over the screen controller that owns the container.
    bus().subscribe<ScreenStateEvent>([this](auto& event) { onScreenState(event); });

    // Stealing: paced on the game's own update, which runs every frame on the
    // main thread, the thread the container screen is touched on.
    bus().subscribe<ClientInstanceUpdateEvent>([this](auto&) { onUpdate(); });
}

void ChestStealerModule::onDisable() {
    endSession();
}

void ChestStealerModule::loadConfig(const nlohmann::json& json) {
    Module::loadConfig(json);
    if (json.contains("autoClose")) m_autoClose = json["autoClose"].get<bool>();
    if (json.contains("delay")) m_delayMs = std::clamp(json["delay"].get<int>(), kMinDelayMs, kMaxDelayMs);

    bool takeBlocks = m_takeBlocks;
    bool takeArmor = m_takeArmor;
    bool takeTools = m_takeTools;
    bool takeOther = m_takeOther;
    const bool hasTypeToggles = json.contains("takeBlocks") ||
                                json.contains("takeArmor") ||
                                json.contains("takeTools") ||
                                json.contains("takeOther");

    if (hasTypeToggles) {
        // Each category is independent, so combinations such as Blocks + Armor
        // are possible. Missing keys retain their current/default value.
        if (json.contains("takeBlocks")) takeBlocks = json["takeBlocks"].get<bool>();
        if (json.contains("takeArmor")) takeArmor = json["takeArmor"].get<bool>();
        if (json.contains("takeTools")) takeTools = json["takeTools"].get<bool>();
        if (json.contains("takeOther")) takeOther = json["takeOther"].get<bool>();
    } else if (json.contains("stealMode")) {
        // Migrate the radio value written by the first filtered version. Once
        // saved again, the four independent toggle keys replace stealMode.
        int selected = -1;
        const auto& value = json["stealMode"];
        try {
            if (value.is_number_integer()) {
                selected = value.get<int>();
            } else if (value.is_string()) {
                const std::string text = value.get<std::string>();
                selected = std::stoi(text.substr(0, text.find(',')));
            }
        } catch (...) {
            selected = -1;
        }

        if (selected >= 0 && selected <= 4) {
            takeBlocks = selected == 0 || selected == 1;
            takeArmor = selected == 0 || selected == 2;
            takeTools = selected == 0 || selected == 3;
            takeOther = selected == 0 || selected == 4;
        }
    }

    const bool filtersChanged = takeBlocks != m_takeBlocks ||
                                takeArmor != m_takeArmor ||
                                takeTools != m_takeTools ||
                                takeOther != m_takeOther;
    if (filtersChanged) {
        // A pending move is judged against a snapshot of the previous filter.
        // End that session rather than mixing two category selections.
        endSession();
        m_takeBlocks = takeBlocks;
        m_takeArmor = takeArmor;
        m_takeTools = takeTools;
        m_takeOther = takeOther;
    }
}

void ChestStealerModule::saveConfig(nlohmann::json& json) {
    Module::saveConfig(json);
    json["autoClose"] = m_autoClose;
    json["delay"] = clampedDelayMs();
    json["takeBlocks"] = m_takeBlocks;
    json["takeArmor"] = m_takeArmor;
    json["takeTools"] = m_takeTools;
    json["takeOther"] = m_takeOther;
}

int ChestStealerModule::clampedDelayMs() const {
    return std::clamp(m_delayMs, kMinDelayMs, kMaxDelayMs);
}

void ChestStealerModule::onGameModeAction(const bedrocktools::events::GameModeActionEvent& event) {
    if (!enabled || m_active) return;
    if (!ContainerScreenController::available()) return;

    // Only the block the player interacts with can open a container screen, and
    // only the ones that hold something to take are of interest: using a tool,
    // placing a block or feeding an animal is not a container.
    if (event.action != bedrocktools::events::GameModeAction::UseItemOn) return;
    if (!event.blockPosition) return;

    auto* player = reinterpret_cast<bedrocktools::sdk::Actor*>(localPlayer());
    if (!player) return;

    const BlockPos position = *static_cast<const BlockPos*>(event.blockPosition);
    if (!isStorageBlock(player, position)) return;

    m_armed = true;
    m_armedAt = Clock::now();
    m_armedPosition = position;
}

void ChestStealerModule::onScreenState(const bedrocktools::events::ScreenStateEvent& event) {
    using namespace bedrocktools::events;
    if (event.screen != ScreenKind::Container) return;

    if (event.phase == ScreenPhase::Closed) {
        // Ignore a screen that is not ours; its own close event ends nothing.
        if (m_active && (event.controller == m_controller || !event.controller)) endSession();
        return;
    }

    if (m_active || !enabled) {
        m_armed = false;
        return;
    }
    if (!event.controller) return;

    // Determine the slot count:
    // 1. If armed by a local UseItemOn on a storage block within the arm window,
    //    read the storage block definition directly.
    // 2. Otherwise (e.g. on dedicated servers like CubeCraft where chests are
    //    opened by server packets, latency exceeds kArmWindow, or custom virtual
    //    containers are shown), accept the container screen directly and detect
    //    the slot count from the screen controller.
    int slots = 0;
    const bool armedValid = m_armed && (Clock::now() - m_armedAt <= kArmWindow);
    m_armed = false;

    if (armedValid) {
        auto* player = reinterpret_cast<bedrocktools::sdk::Actor*>(localPlayer());
        if (player) {
            storageBlockAt(player, m_armedPosition, slots);
        }
    }

    if (slots <= 0) {
        const ContainerScreenController controller(event.controller);
        slots = detectContainerSlots(controller);
    }
    if (slots <= 0) return;

    m_controller = event.controller;
    m_active = true;
    m_slots = slots;
    m_closing = false;
    m_closeFallbackSent = false;
    m_sawItems = false;
    m_preferredSlot = 0;
    m_refusedSlots = 0;
    m_pending = false;
    m_nextStepAt = Clock::now();
}

void ChestStealerModule::onUpdate() {
    if (!enabled || !m_active || !m_controller) return;

    const TimePoint now = Clock::now();
    if (m_closing) {
        // The game closes the screen and reports it; that event ends the
        // session. If Android Back was accepted but did not close the game UI,
        // make one delayed native-Escape attempt before timing out.
        if (!m_closeFallbackSent && now - m_closingAt > kCloseFallbackDelay) {
            m_closeFallbackSent = true;
            bedrocktools::launcher::injectGameKey(bedrocktools::launcher::GameKeyEscape);
        }
        if (now - m_closingAt > kCloseTimeout) endSession();
        return;
    }
    if (now < m_nextStepAt) return;
    step();
}

void ChestStealerModule::step() {
    const ContainerScreenController controller(m_controller);
    const ItemFilters filters{m_takeBlocks, m_takeArmor, m_takeTools, m_takeOther};
    const ContainerSnapshot before = scanContainer(controller, m_slots, filters);
    if (before.stacks > 0) m_sawItems = true;

    // Judge the previous move first: the client may apply it right away or a
    // moment later, so its result is only read now.
    if (m_pending) {
        m_pending = false;
        const bool progressed = before.items < m_pendingItems || before.stacks < m_pendingStacks;
        if (progressed) {
            m_refusedSlots = 0;
            m_preferredSlot = m_pendingSlot;
        } else if (before.stacks > 0) {
            ++m_refusedSlots;
            if (m_refusedSlots >= before.stacks) {
                // Every matching slot refused the quick-move: the inventory
                // cannot take any more of the selected category, the same
                // "full" condition the original stops on.
                if (m_autoClose) requestClose();
                else endSession();
                return;
            }
            m_preferredSlot = before.slotFrom(m_pendingSlot + 1);
        }
    }

    if (before.stacks == 0) {
        if (!m_sawItems) {
            // The container had no item matching the enabled types when its
            // screen opened. Leave a screen the module never worked on exactly
            // as the player opened it, even if non-matching items are present.
            endSession();
            return;
        }
        if (m_autoClose) {
            // Every matching item was taken. Non-matching stacks deliberately
            // remain in the container and do not prevent Auto Close.
            requestClose();
            return;
        }
        // Auto Close off: keep looking at the open container instead of ending
        // the session, so matching items the player puts in afterwards are
        // taken too.
        m_refusedSlots = 0;
        m_nextStepAt = Clock::now() + kEmptyInterval;
        return;
    }

    const int slot = before.slotFrom(m_preferredSlot);
    if (slot < 0) {
        endSession();
        return;
    }

    if (!controller.autoPlace(containerCollection(), slot)) {
        // The quick-move is not resolvable in this build: stop instead of
        // spinning on the same slot, and leave the screen as it is.
        endSession();
        return;
    }

    m_pending = true;
    m_pendingSlot = slot;
    m_pendingStacks = before.stacks;
    m_pendingItems = before.items;
    m_nextStepAt = Clock::now() + std::chrono::milliseconds(clampedDelayMs());
}

void ChestStealerModule::requestClose() {
    m_closing = true;
    m_closeFallbackSent = false;
    m_closingAt = Clock::now();

    // Android Back is the game's normal "leave this screen" path: the
    // container closes client side and the matching packet is sent by the
    // game. The launcher bridge falls back to native Escape on older builds.
    // If neither path is available, stop and leave the screen open.
    if (!bedrocktools::launcher::closeGameScreen()) endSession();
}

void ChestStealerModule::endSession() {
    m_active = false;
    m_controller = nullptr;
    m_slots = 0;
    m_closing = false;
    m_closeFallbackSent = false;
    m_armed = false;
    m_sawItems = false;
    m_pending = false;
    m_pendingSlot = -1;
    m_pendingStacks = 0;
    m_pendingItems = 0;
    m_preferredSlot = 0;
    m_refusedSlots = 0;
    m_nextStepAt = TimePoint{};
}
