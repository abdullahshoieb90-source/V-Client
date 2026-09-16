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

// How long one way of leaving the container screen is given before the next
// one is tried. A close that works takes a frame, so this is generous; three
// ways (see advanceClose) mean the container is left open only after about a
// second and a half of trying, and only on a build where none of them works.
constexpr auto kCloseStepWait = std::chrono::milliseconds(500);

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

// What one look at the container's collection found: which slots hold something
// and how much is in them.
struct ContainerSnapshot {
    int occupied[ContainerScreenController::MaxContainerSlots]{};
    int stacks = 0;
    int items = 0;

    // The occupied slot the next attempt starts at: the first one at or after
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

ContainerSnapshot scanContainer(const ContainerScreenController& controller, int slots) {
    ContainerSnapshot snapshot;
    const std::string& collection = containerCollection();
    const int limit = std::clamp(slots, 0, ContainerScreenController::MaxContainerSlots);
    for (int slot = 0; slot < limit; ++slot) {
        const ItemStack stack = controller.stack(collection, slot);
        if (stack.empty()) continue;
        snapshot.occupied[snapshot.stacks++] = slot;
        snapshot.items += stack.count();
    }
    return snapshot;
}

}

ChestStealerModule::ChestStealerModule()
    : Module("ChestStealer", "Empties the container you open into your inventory.") {}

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
}

void ChestStealerModule::saveConfig(nlohmann::json& json) {
    Module::saveConfig(json);
    json["autoClose"] = m_autoClose;
    json["delay"] = clampedDelayMs();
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
    if (!m_armed || Clock::now() - m_armedAt > kArmWindow) {
        m_armed = false;
        return;
    }
    m_armed = false;

    // The screen has to belong to the storage block the player just used: a
    // chest that was broken or replaced in between opens nothing. The block is
    // read again instead of trusting the arming, so the slots the module walks
    // are the ones this screen binds (a chest next to another one became a
    // double chest in the meantime, or stopped being one).
    auto* player = reinterpret_cast<bedrocktools::sdk::Actor*>(localPlayer());
    if (!player || !event.controller) return;
    int slots = 0;
    if (!storageBlockAt(player, m_armedPosition, slots)) return;

    m_controller = event.controller;
    m_active = true;
    m_slots = slots;
    m_closing = false;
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
        // The game reports the closed screen through ScreenStateEvent, and that
        // event is what ends the session. Until it arrives, keep asking through
        // the remaining ways of closing.
        if (now - m_closeStepAt > kCloseStepWait) advanceClose();
        return;
    }
    if (now < m_nextStepAt) return;
    step();
}

void ChestStealerModule::step() {
    const ContainerScreenController controller(m_controller);
    const ContainerSnapshot before = scanContainer(controller, m_slots);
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
                // Every occupied slot refused the quick-move: the inventory
                // cannot take any more of what the container holds, the same
                // "full" the original stops on.
                if (m_autoClose) requestClose();
                else endSession();
                return;
            }
            m_preferredSlot = before.slotFrom(m_pendingSlot + 1);
        }
    }

    if (before.stacks == 0) {
        if (!m_sawItems) {
            // The container was empty when its screen opened: there is nothing
            // to take, and a screen the module never worked on is left exactly
            // as the player opened it.
            endSession();
            return;
        }
        if (m_autoClose) {
            // Emptied: the original closes the container here.
            requestClose();
            return;
        }
        // Auto Close off: keep looking at the open container instead of ending
        // the session, so items the player puts in afterwards are taken too.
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
    m_closeStep = 0;
    m_closeStepAt = Clock::now();
    advanceClose();
}

// Asks the game to leave the container screen. Each way is the game's own
// handling of "leave this screen", not a shortcut around it, and each one is
// only given up on after it had its moment to work:
//
//   1. the game's back action, which is what the Android Back key runs and what
//      closes a container screen - the game closes it client side and sends the
//      matching packet to the server;
//   2. the launcher's key bridge with Escape, the key the desktop game closes
//      screens with (the bridge the launcher's own on-screen buttons use);
//   3. a Back key event handed to the game's activity, for a build whose back
//      action is routed through it.
//
// The first one that closes the screen wins: the game destroys the screen
// controller and the module ends the session on that event. When none of them
// does - an unusual build, or a launcher whose key bridge is missing - the
// module stops with the container still open, which leaves everything it has
// already taken exactly where it is.
void ChestStealerModule::advanceClose() {
    using namespace bedrocktools::launcher;

    while (true) {
        bool issued = false;
        switch (m_closeStep++) {
        case 0: issued = pressActivityBack(); break;
        case 1: issued = injectGameKey(GameKeyEscape); break;
        case 2: issued = dispatchActivityKey(AndroidKeyBack); break;
        default:
            endSession();
            return;
        }
        if (issued) {
            m_closeStepAt = Clock::now();
            return;
        }
    }
}

void ChestStealerModule::endSession() {
    m_active = false;
    m_controller = nullptr;
    m_slots = 0;
    m_closing = false;
    m_closeStep = 0;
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
