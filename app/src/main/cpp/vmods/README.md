# V Client built-in native modules

This directory carries a curated set of native gameplay modules that ship
**built into the V Client APK** and are loaded by the in-tree preloader at
game launch:

| Module | What it does |
| --- | --- |
| **Hitbox** | Draws configurable hitboxes around actors (visual only, client-side). |
| **Inventory HUD** | Shows the 27-slot inventory grid on the HUD without opening the inventory, with stack counts, durability bars and slot backgrounds. |
| **Armor HUD** | Draws helmet, chestplate, leggings, boots and offhand on the HUD, with durability numbers, slot backgrounds and a horizontal layout option. |
| **Crosshair** | Replaces the vanilla crosshair with configurable shapes, colors, size, thickness, outline, RGB animation, hit indicator and third-person visibility. |
| **Nametag** | Shows your own nametag while playing in third-person view. |
| **Fullbright** | Removes darkness by setting the game's light level to maximum everywhere. |
| **NoFog** | Pushes the fog start/end far out and zeroes the fog density so the world stays clear. |
| **Fog Color** | Tints the world fog/clear color, with a solid color picker or an animated rainbow. |
| **Keystrokes** | Shows W/A/S/D, jump, sneak and LMB/RMB presses (with mouse CPS) on the HUD, with a configurable color, rounded keys and a rainbow option. |
| **Ping Counter** | Displays the current server ping on the HUD, with an optional background box. |
| **Arrow Counter** | Shows arrows carried in the main inventory and offhand (no double counting), with configurable colors and background. |
| **Totem Counter** | Shows totems of undying carried in the main inventory and offhand (no double counting), with configurable colors and background. |
| **Reach Counter** | Displays the reach distance of your last attack on the HUD. |
| **AutoSprint** | Holds Minecraft's native sprint input for you, so you keep sprinting without holding the button. |
| **ChestStealer** | Quick-moves items from an opened storage container (chest, barrel, shulker box, hopper, dispenser, dropper), with independently selectable **Blocks**, **Armor**, **Tools**, and **Other Items** types plus **Auto Close** and a move **Delay**. Armor can be narrowed down to the strongest piece of each slot (**Best Armor Only**) and to pieces that beat what you already wear (**Armor Upgrade Only**). |
| **AutoArmor** | Equips the strongest armor piece of every slot from your own inventory screen, using the game's own quick-move - the call a shift-click makes, which routes a wearable item into the armor slot it belongs to. A worn piece it beats is taken off first (a quick-move never replaces an occupied armor slot). Every move is confirmed against the screen and the player's slots before it is made and verified afterwards. Pieces in the inventory **and in the hotbar** are equipped; which collection of the screen holds a piece is asked of the screen itself. Move **Delay**, **Swap Worn Armor** (only fill empty slots when off), **Keep Elytra** and **Debug Log**; the module also draws its state and its last action on the HUD while **Debug Log** is on. |
| **AutoTotem** | Keeps a totem of undying in your **offhand** - the slot a totem works from - while the inventory screen is open. It puts the freshest totem of your inventory there when the offhand is empty, and swaps a damaged worn totem for a fresher one carried. The totem is taken up with the game's own slot tap (the select notification the launcher already hooks, plus the press half beside it) and put down with the handler the vanilla slot button drives - the take/place handler the game's own class declares, called with the button's own `allItems` argument, and reached through the same vtable. Every attempt is verified against the slots before and after it, and the entry that worked is remembered: an attempt that does nothing moves on to the next handler or candidate slot, and anything unexpected stops the sequence with the change written out instead of guessing. A pristine totem already there is left alone, and anything else in the offhand (a shield, arrows, a map) is left alone and reported unless **Clear Offhand** is on. Move **Delay**, **Swap Worn Totem**, **Clear Offhand** and **Debug Log**; the module also draws its state and its last action on the HUD while **Debug Log** is on, just below AutoArmor's own status line. |

## Provenance

The sources are vendored from the
[BedrockToolsPlus](https://github.com/abdullahshoieb90-source/BedrockToolsPlus-)
project (commit `97c0d8e0caaf12aaae0a48f9f5c7b9291c8942f6`) and adapted
minimally:

- `src/modules/ModuleRegistry.cpp` registers only the six bundled modules
  (upstream registers its full module collection here).
- `main.cpp` is a new entry point (`VClientBuiltinMods`) that forwards the
  preloader lifecycle to the vendored `bedrocktools::core::Runtime`.
- `src/core/Runtime.cpp` recognizes the V Client process names
  (`org.vclient.launcher`) in `launcherContext()` so the module hooks install
  in this launcher, not just in LeviLaunchroid.
- Everything else (module code, HUD plumbing, hooks, events, config, SDK
  wrappers) is kept identical to upstream so future upstream fixes can be
  pulled in with a plain file copy.

Five modules were added later from the
[BedrockTools](https://github.com/QYCottage/BedrockTools) project (commit
`76edd443146823113de0029ca60f359034b75913`). No adaptation of their logic was
needed, because the SDK wrappers they rely on already exist here:

- `src/modules/visual/nametag.{hpp,cpp}` resolves
  `SignatureId::Nametag`, then patches the instruction at
  `offsets::NameTag::mExtractNameTagsPatchOffset` (`0x1A0`) with an ARM64 `NOP`
  on enable and restores the original 4 bytes on disable. Upstream calls this
  module `ThirdPersonNametagModule` in `thirdpersonnametag.{hpp,cpp}` and
  displays it as "Third Person Nametag"; here it is renamed to
  `NametagModule` / "Nametag", so its module id is
  `bedrocktoolsplus.Nametag`. The rename is the only difference from upstream.
- `src/modules/player/autosprint.{hpp,cpp}` subscribes to
  `LocalPlayerPreTickEvent` at `EventPriority::First` and sets
  `MoveInputState::Flag::SprintDown` on the player's `MoveInputComponent` raw
  input state.
- `src/modules/visual/fullbright.{hpp,cpp}` resolves `SignatureId::Fullbright`
  and swaps 12 bytes at that address for a max-light stub on enable, restoring
  the original bytes on disable.
- `src/modules/visual/nofog.{hpp,cpp}` and `src/modules/visual/fogcolor.{hpp,cpp}`
  both chain a detour onto `SignatureId::SetupFogPlayer` via
  `bedrocktools::hooks::install` and rewrite `LevelRendererPlayer` fog fields
  after the original runs: NoFog writes `mBaseFogStart`/`mBaseFogEnd` far out
  and zeroes `mCurrentFogDensityMax`; Fog Color overwrites
  `mFogColorRed`/`Green`/`Blue`. `pl::memory::hook` maintains a hook chain, so
  the two modules coexist on the same target, and each guards its writes with
  `enabled` — their `onDisable()` intentionally leaves the detour installed.

Everything except the Nametag rename is byte-for-byte identical to upstream.

Five more HUD modules were later added from the same
[BedrockTools](https://github.com/QYCottage/BedrockTools) project (commit
`76edd443146823113de0029ca60f359034b75913`), again with no adaptation of
their logic because the SDK wrappers, signatures and events they rely on
already exist here:

- `src/modules/hud/keystrokes.{hpp,cpp}` reads the player's `MoveInputComponent`
  raw input state on `LocalPlayerTickEvent`, tracks native builds/attacks/
  interacts through `GameModeActionEvent` and a `LocalPlayerSwing` detour, and
  draws the key states plus LMB/RMB CPS with overlay draw commands.
- `src/modules/hud/pingcounter.{hpp,cpp}` chains a detour onto
  `SignatureId::RaknetUpdate` and samples
  `offsets::RakNetConnector::mAvgPing` into the HUD text.
- `src/modules/hud/arrowcounter.{hpp,cpp}` and
  `src/modules/hud/totemcounter.{hpp,cpp}` count `arrow`/`totem` items per
  tick through `bedrocktools::core::InventoryAccess` (main inventory plus
  offhand, no double counting) and expose display/appearance settings through
  the V2 config schema.
- `src/modules/hud/reachcounter.{hpp,cpp}` resolves
  `SignatureId::LevelGetHitResult` and, on each `AttackEvent`, measures the
  distance between the hit result's start and hit positions.

- `src/modules/player/cheststealer.{hpp,cpp}` is ported from the ChestStealer
  module of the [LuminaClient](https://github.com/TheProjectLumina/LuminaClient)
  project (`ChestStealerElement.kt`), which drives the move through the
  protocol. Running inside the game, this port uses the game's own quick-move
  instead: `ContainerScreenController::_handleAutoPlace(amount, "container_items",
  slot)`, the same call a shift-click makes, so the stack is merged onto
  matching inventory stacks, the destination slot is picked by the game and the
  matching inventory transaction is sent to the server - nothing is built by
  hand. It keeps the original Auto Close and Delay settings (1-1000 ms, 50 by
  default) and adds four independent Take Blocks, Take Armor, Take Tools and
  Take Other toggles. Any combination can be enabled; Other means everything
  except blocks, armor, tools and weapons. Blocks are detected from the stack's
  native block pointer, while armor and tools use their raw item identifier and
  damage properties, so non-matching stacks stay in the container.

  Armor is the one category with two extra rules, both attached to the Take
  Armor toggle in the menu. **Best Armor Only** (on by default) scores every
  armor piece the container holds within the whole grid before anything is
  taken - material rank from the identifier (leather, copper, gold, chainmail,
  iron, turtle, diamond, netherite, with an addon's own set ranking above the
  vanilla ones), then the maximum durability (`Item::getMaxDamage`) and then the
  durability left (`ItemStackBase::getDamageValue`) - and moves only the
  strongest piece of each of the four armor slots out. Weaker pieces stay, and
  once a piece of a slot has been taken a spare of that slot stays too unless it
  is strictly stronger. What a container showed and what it already sent to the
  inventory is remembered **for that container**: closing it and opening the very
  same block again picks the memory up, so the module does not work its way down
  the container one visit at a time, while a piece that beats what that container
  already gave is still taken. Opening any other container starts from a blank
  slate (the module only remembers the container it worked on last), and the
  block coordinates plus the dimension identify a container - both halves of a
  double chest count as one. Enchantments are not part of the comparison, and only
  the four slots the player wears take part in it: equipment that is never worn
  in one of them (elytra, horse and wolf armor, an addon item that only calls
  itself armor) has no strength to compare and keeps being moved by the Take
  Armor toggle as before. **Armor Upgrade Only** (off
  by default) additionally compares each candidate with the piece the player
  wears in that slot and leaves anything that is not an upgrade behind; the worn
  armor is read through the same equipment accessor the Armor HUD uses
  (`huditems::getEquipmentStacks`), and a piece is matched to its slot by its
  identifier, so the order the game keeps them in does not matter. The loop
  stops when no matching item remains, the inventory cannot take more, or the
  module is turned off. A session only starts when the player uses a storage
  block and the container screen that follows belongs to it, so the player's own
  inventory
  screen, a crafting table or a villager trade screen is never probed; entity
  containers (chest boats, minecart chests) do not go through a block
  interaction and are left alone. The call is resolved from the same signature
  table the launcher's own container hooks use
  (`ContainerScreenControllerGetItemStack`,
  `ContainerScreenControllerHandleAutoPlace`); when a build does not expose
  them the module does nothing at all.
- `src/modules/player/autoarmor.{hpp,cpp}` puts the best armor on. It runs while
  the player's **own inventory screen** is open: that is the screen which binds
  the four armor slots and the player's inventory together, while a storage
  screen binds the player's side too but means "move it into the container" (and
  does not bind the armor slots at all). The screen is recognized by two signals
  that need no vtable slot and no hard-coded name - whether it binds the
  `armor_items` collection, and the class name the compiler wrote in front of the
  live object's vtable - so a storage screen is never acted on and an
  unrecognized one is logged and left alone.
  The move is the game's own quick-move, one per **Delay** (250 ms by default,
  1-1000 ms):
  `ContainerScreenController::_handleAutoPlace(amount, collection, index)`,
  resolved from the launcher's signature table - the same call ChestStealer
  ships with. **The module only ever hands that call a collection, an index and a
  piece it has just read back from the screen**: the game's auto-place
  dereferences its slot lookup without a null check, and it looks the collection
  up in a map that only holds the ones the screen registered (a missing entry
  takes the game down), so the piece is looked up in `inventory_items` - the
  collection ChestStealer also moves items with - and the move is made only when
  the screen reports that exact piece in that exact slot.
  A quick-move never replaces an occupied armor slot (the armor container answers
  "no" to `_canSet` for a filled one), so a swap is two moves: the worn piece
  comes off first with the same call on the `armor_items` slot - the step the
  working implementations of this feature use for exactly that - and only after
  the screen has reported that worn piece in that slot and a free inventory stack
  exists for it to land in.
  **A piece in the hotbar is equipped like any other**: every stack of the
  player's inventory takes part (hotbar first), and which collection of the
  screen holds it is asked of the screen - the screen's own inventory collection
  with the hotbar's index, then the hotbar's own collection. The call on the
  hotbar's own collection is the one whose collection the screen may not have
  registered for the quick-move, so it is named on its own log line; a piece the
  screen does not show anywhere is reported on the HUD instead of being moved. An earlier build also tried
  the screen's cursor calls (`_handleTakeHalf`/`_handlePlaceAll`) as a second
  route, located by scanning the vtable for the entry that calls the quick-move;
  those two do not share one argument list, so calling them that way crashed the
  game and the route is gone.
  The module never calls into the game from an event - opening, closing and
  tapping a screen only record state, so the game's own click and teardown paths
  are never re-entered - and a move is issued only after the inventory has been
  unchanged for a whole step, plus a moment of quiet after the screen opens and
  after the player taps a slot. Every issued move is judged from the game's own
  state before the next one; a move that does not land is retried a few times and
  then the module stops for that screen and says why, instead of looping.
  The candidate is picked with the same material/durability comparison
  ChestStealer uses (the armor rules live in `cheststealer.hpp` so both modules
  share one definition), a worn elytra is kept unless **Keep Elytra** is turned
  off, and **Swap Worn Armor** turns the take-off step off entirely. When a build
  does not let the module read item identifiers at all, it fills empty armor
  slots only and says so. Every decision - which screen was recognized, what the
  best piece is, each move that is issued, whether it landed and why the module
  stopped - is written to logcat under the `AutoArmor` tag while **Debug Log** is
  on, and the same setting draws the module's state and its last action as a
  two-line status under the mod menu's HUD overlay, so a build where the module
  does nothing says why without a logcat reader.
- `src/modules/player/autototem.{hpp,cpp}` keeps the totem of undying in the
  player's **offhand** - the slot a totem actually works from. It runs while the
  player's **own inventory screen** is open and uses AutoArmor's screen
  recognition, settle wait and reporting, but it moves items differently, because
  the offhand cannot be reached the way armor can:

  - The game's own quick-move (`_handleAutoPlace`, the call a shift-click makes)
    picks the destination itself, and it does not pick the offhand: a totem
    quick-moved out of the inventory is routed to an inventory slot, which is
    what the first version of this module did and why a totem never arrived.
  - Instead the module **takes the item up with a tap of the game's own and puts
    it down with the game's own take/place handler**, both from the class every
    container screen of the game is built on:

        ui::ViewRequest _onContainerSlotSelected(collection, index)   // the tap (select half)
        ui::ViewRequest _onContainerSlotPressed (collection, index)   // the tap (press half)
        int  _handleTakePlace(collection, index, bool allItems)       // take the slot's item, or put
        void _handlePlaceAll (collection, index)                      // put the whole stack down
        void _handlePlaceOne (collection, index)                      // put one item down
        void _handleTakeHalf (collection, index)                      // take half the slot

    `_handleTakePlace` is the action behind the vanilla slot button, which is
    named for exactly what it does on one slot:

        "button.menu_select"           -> "button.container_take_all_place_all"
        "button.menu_secondary_select" -> "button.container_take_half_place_one"

    take the slot's item when the screen's cursor is empty, put the cursor's item
    into the slot when it is not. It takes the button's own `allItems` argument,
    and it must be given it: called with a stale register the handler is told a
    button it did not expect and puts nothing down. That is what an earlier
    version of this module did - the totem was picked up and never placed.

    A tap is the select half, then the press half: calling the select half alone
    with an empty cursor takes nothing up (the first version of the module), and
    the pair is what takes the item up. The pick-up is that pair; the put-down is
    the take/place handler.

    None of these calls has a signature in the launcher's table, so they are
    found from the one that does: the game's class declares its slot handlers
    together, so the press half is the entry right after the resolved tap
    notification and the take/place family is a fixed number of entries before
    it:

        1.20.51 class layout                current class layout
        -12 _isStillValid                   -12 _handleTakeHalf   <- half / one
        -11 _handlePlaceAll   <- a stack    -11 _handlePlaceAll   <- a stack
        -10 _handlePlaceOne   <- one item   -10 _handlePlaceOne   <- one item
         -9 _handleSelectSlot                 -9 _handleTakePlace <- takes or places
         -8 _getSelectedSlotInfo              -8 _handleSelectSlot
         -7 _getItemStack                     -7 _getSelectedSlotInfo

    Every candidate is checked to be aligned code inside the game library before
    it is ever called, an item is only ever put into a slot the screen has just
    said is empty or holds the same item, a slot handler is never called with a
    collection this screen does not bind, and the slots are read back after every
    one of them - so a build laid out differently costs a step, not a wrong move.
    The call that worked is remembered for the rest of the session, with the
    argument it worked with, and the log says which one it was. Nothing below the
    slot handlers is ever called: two entries further down sit the item getters
    and the button descriptions, which a call of this shape would misuse.

  What is moved:

  - An **empty offhand**: the freshest totem the inventory holds (the least
    damage; of two equally fresh ones the earlier one, so the choice is stable)
    is picked up from its slot and put down in the offhand - the case that
    matters, because a totem is used up when it saves the player.
  - A **damaged totem in the offhand** with a fresher one carried: the worn one
    comes out into the inventory first and the fresher one goes in - the same
    two-step AutoArmor makes for a worn armor piece. **Swap Worn Totem** turns
    it off.
  - **Anything else in the offhand** - a shield, arrows, a map - is the
    player's, so it stays and the module reports what is there. **Clear
    Offhand** (off by default) moves it into the inventory first.

  Why it cannot lose an item, and what it does when something is off:

  - A tap is only issued on a slot the screen has just reported: the totem's own
    slot, holding that exact totem (matched on the identifier, searched for the
    word `totem` the way the Totem Counter matches it, so `totem_of_undying` and
    namespaced names work too), or a slot the module can see is empty.
  - After every tap the whole visible state - all 36 inventory stacks, the
    offhand and the armor - is compared with what it was before the tap. A
    pick-up must have emptied exactly its own slot and changed nothing else; a
    put-down must have put the item exactly where it belongs. Anything else
    stops the sequence with the change written to logcat ("hotbar[3]: (empty) ->
    totem x1" and the like) rather than guessing.
  - A totem counts as worn when either read says so: what the player's offhand
    holds, or what the **screen** shows in the slot the totem was put into. The
    screen is where a placement shows up first, so a build whose offhand stack
    read lags a step behind - or reads the hands container in a different order -
    cannot turn a totem that went into the offhand into one that "did not
    move".
  - Nothing is ever put down before the item has actually been picked up: with
    an empty cursor a tap on a slot takes what is in it. Nothing is ever put
    down into a slot that the screen has just said holds a different item
    either, so a destination candidate that turns out to be the wrong slot -
    some builds show the offhand as a fifth armor slot - cannot swap a piece of
    the player's armor onto the cursor.
  - If no destination takes the item, the module taps the source slot again and
    puts the item back, then says so. If even that fails, it says the item is on
    the screen's cursor and stops.
  - The module never taps while the player is tapping, while the inventory is
    still changing, or for a moment after the screen opens. A tap that does
    nothing is retried a couple of times and then reported.
  - The offhand's own screen slot is **learned, never assumed**: a successful
    put-down, a slot the player themselves tapped that holds what the offhand
    holds, or a worn offhand item found by name all teach it, and from then on
    it is tried first. Until then the collection names builds give that slot are
    tried in turn, each one only believed after the attempt on it did what it
    was meant to do - and the name is never the last word: the offhand slot of a
    build that calls its collection something else entirely is learned from the
    player's own tap on it, because a tap reports a collection the screen really
    binds. The screen's answers for the names that are known are written to
    logcat when the screen opens (`offhand slot candidates on this screen:
    offhand_items[0]=answers, ...`), so a build that names it differently is read
    off the log instead of guessed at.
  - When a build does not let the module read item identifiers at all, nothing
    can be told apart - there is no class-name fallback, because the wearable
    class covers every armor piece - so the module does nothing and says so, and
    a "no totem" report draws what it can see (`sees: iron_sword, cooked_beef,
    ...`) so an unexpected name is visible on screen instead of guessed at.

  Settings: move **Delay** (250 ms by default, 1-1000 ms), **Swap Worn Totem**
  (on), **Clear Offhand** (off) and **Debug Log** (on), the same shape as
  AutoArmor's.
- `src/launcher/KeyInjection.{hpp,cpp}` is the bridge the module closes a
  container with: it resolves the launcher class through the Android class
  loader, then asks `MoreButtonsMod.closeCurrentScreen` to dispatch the normal
  Back key on the Minecraft activity's UI thread. Older launcher builds fall
  back to `MoreButtonsMod.sendKey` with Escape.
- `include/bedrocktools/sdk/client/ContainerScreenController.hpp` wraps the two
  screen-controller members the module needs, next to the launcher's other SDK
  wrappers.

`src/modules/player/` is new to this tree (upstream keeps the same layout), and
all of these files were added to `VMODS_SOURCES` in `CMakeLists.txt`.

The `bedrocktools` namespace, module ids (`bedrocktoolsplus.<Module Name>`)
and `config.json` layout are intentionally unchanged, so configurations saved
by the standalone BedrockToolsPlus mod remain compatible.

## Build

The library is built as part of the normal Gradle build:
`app/src/main/cpp/CMakeLists.txt` adds this directory as `vmods`, producing
`libvmods.so` (arm64-v8a) alongside `libpreloader.so`. It links against the
in-tree `preloader` target for the `pl::*` SDK, plus `nlohmann_json`
(provided by the preloader's FetchContent) and `EnTT` (fetched here).

## Loading

`org.vclient.launcher.core.mods.builtin.BuiltInMod` publishes
`libvmods.so` from the APK's `nativeLibraryDir` into
`<files>/builtinmods/VClientMods/` together with a `manifest.json`, and
registers it with the preloader via the standard
`ModManager.initializeLoadedMod` path. The modules then appear in the same
in-game mod menu as user-installed native mods, with persistent per-module
configuration under `<files>/builtinmods/VClientMods/config/config.json`.
