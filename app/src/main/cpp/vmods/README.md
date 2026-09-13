# V Client built-in native modules

This directory carries a curated set of native gameplay modules that ship
**built into the V Client APK** and are loaded by the in-tree preloader at
game launch:

| Module | What it does |
| --- | --- |
| **Hitbox** | Draws configurable hitboxes around actors (visual only, client-side). |
| **Inventory HUD** | Shows the 27-slot inventory grid on the HUD without opening the inventory, with stack counts, durability bars and slot backgrounds. |
| **Armor HUD** | Draws helmet, chestplate, leggings, boots and offhand on the HUD, with durability numbers, slot backgrounds and a horizontal layout option. |
| **Cape Physics** | Simulates a cloth cape on the local player and nearby players with a Verlet solver (see below). |

## Cape Physics

Unlike the three modules above, **Cape Physics is original to V Client** and is
not part of the vendored BedrockToolsPlus tree, so it is not covered by the
"copy the file back from upstream" rule below. It lives entirely in
`src/modules/visual/`:

| File | What it is |
| --- | --- |
| `cape_cloth.hpp` | The solver: a Verlet particle grid, header-only and free of game or preloader symbols. Positions are stored relative to the collar and the owner's velocity is handed in per frame, which is what keeps the cape attached at sprint and free-fall speeds. |
| `capephysics.hpp` / `capephysics.cpp` | The module: hooks `LevelRenderer::renderLevel` (chained with the Hitbox module's detour), rebuilds each cape's top edge from the actor's collision box and yaw, steps the cloth and hands the resulting quads to the game's own `Tessellator`. |

Nothing in the game is modified: the vanilla cape and the player model are left
alone and the cloth is additive geometry, drawn through
`overlay_mesh.hpp` like the other world-space overlays.

### Host check

`tests/cape_physics_check.cpp` exercises the solver *and* the render path on a
workstation, with no device and no NDK. It unity-includes `capephysics.cpp`,
stubs only the signature resolver and the preloader hook entry points, and
drives the module with fake actors laid out at the offsets from
`include/bedrocktools/sdk/offsets/` -- so a wrong offset or a solver that
explodes fails there instead of in game. It is deliberately **not** in
`VMODS_SOURCES` (it has a `main()`); the file header carries the one-line `g++`
command that builds and runs it.

## Provenance

The sources are vendored from the
[BedrockToolsPlus](https://github.com/abdullahshoieb90-source/BedrockToolsPlus-)
project (commit `97c0d8e0caaf12aaae0a48f9f5c7b9291c8942f6`) and adapted
minimally:

- `src/modules/ModuleRegistry.cpp` registers only the three bundled modules
  (upstream registers its full 56-module collection here).
- `main.cpp` is a new entry point (`VClientBuiltinMods`) that forwards the
  preloader lifecycle to the vendored `bedrocktools::core::Runtime`.
- `src/core/Runtime.cpp` recognizes the V Client process names
  (`org.vclient.launcher`) in `launcherContext()` so the module hooks install
  in this launcher, not just in LeviLaunchroid.
- Everything else (module code, HUD plumbing, hooks, events, config, SDK
  wrappers) is kept identical to upstream so future upstream fixes can be
  pulled in with a plain file copy.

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
