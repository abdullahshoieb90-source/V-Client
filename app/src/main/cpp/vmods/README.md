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
