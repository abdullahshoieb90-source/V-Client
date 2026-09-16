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
| **ChestStealer** | Empties the storage container you open into your inventory (chest, barrel, shulker box, hopper, dispenser, dropper), with **Auto Close** and a move **Delay**. |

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
  hand. The two settings are the original's two settings, Auto Close and Delay
  (1-1000 ms, 50 by default), and the loop stops on the same conditions (the
  container is empty, the inventory cannot take more, or the module is turned
  off). A session only starts when the player uses a storage block and the
  container screen that follows belongs to it, so the player's own inventory
  screen, a crafting table or a villager trade screen is never probed; entity
  containers (chest boats, minecart chests) do not go through a block
  interaction and are left alone. The call is resolved from the same signature
  table the launcher's own container hooks use
  (`ContainerScreenControllerGetItemStack`,
  `ContainerScreenControllerHandleAutoPlace`); when a build does not expose
  them the module does nothing at all.
- `src/launcher/KeyInjection.{hpp,cpp}` is how the module leaves a container
  screen with Auto Close on. Closing is a request, not an assumption: each way
  runs the game's own "leave this screen" handling - the game's back action
  (`MainActivity.nativeBackPressed`, reached through the JNI entry point the
  game's library exports, which also sends the matching packet to the server),
  the launcher's key bridge with Escape (`MoreButtonsMod.sendKey`, the entry
  point the on-screen buttons use), and a Back key event handed to the game's
  activity - and the game's own screen-closed event decides whether it worked.
  The next way is only tried when the previous one did not close the screen,
  and if none does the container is simply left open, with everything already
  taken in place. The game thread is attached to the JVM for the duration of
  each call, and application classes are looked up through the app class
  loader, which the game's own threads do not resolve by name.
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
