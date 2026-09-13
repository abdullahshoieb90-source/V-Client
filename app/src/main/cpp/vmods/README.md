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
| **Cape Physics** | Replaces the motion of capes with a Verlet cloth simulation (gravity, drag from your own movement, wind, gusts, body collision), by driving the vertex array the game renders the cape from. |

## Cape Physics and the `VCLIENT_CAPE_PHYSICS_WRITES` gate

Everything else bundled here only ever *draws*. Cape Physics additionally writes
to heap memory the game allocated for itself, so its write path is a build
decision:

| Build | Behaviour |
| --- | --- |
| `Debug` | Writes enabled. The cape moves with the simulation. |
| anything else | Writes compiled out. The module still runs, still finds the vertex array and still reports what it would have written, but the cape stays vanilla. |
| any build with `-DVCLIENT_CAPE_PHYSICS_WRITES=ON` | Writes enabled, same as `Debug`. |

The gate exists because the module locates the array at runtime instead of using
a hardcoded offset, and that behaviour has to be *confirmed on a device* before
it can be trusted in a build people download. To verify: install a debug APK,
enable **Cape Physics** in the mod menu, turn on **Debug Overlay**, and press F5
into third person with a cape on. The overlay must report `locked`, a vertex
count, a stride, and a non-zero number of written vertices; the logcat tag is
`VClientCapePhysics`. Once that holds on the target game version, flip the flag
for release builds in `app/build.gradle` or `CMakeLists.txt`.

Two switches exist for the same verification pass, both under the module's
**Verification** category: **Vertex Layout** (a {position, previous} array and a
position-only array cannot always be told apart from one frame of floats, so the
scan's pick can be overridden) and **Re-Commit Every Frame** (only useful if the
cape ignores the module entirely, which would mean the game refreshes the array
during rendering rather than during its tick).

The host test for the parts that do not need a device lives in
[tests/cape_physics_test.cpp](tests/cape_physics_test.cpp) and runs with a plain
`g++` invocation (see the comment at the top of the file).

## Provenance

The sources are vendored from the
[BedrockToolsPlus](https://github.com/abdullahshoieb90-source/BedrockToolsPlus-)
project (commit `97c0d8e0caaf12aaae0a48f9f5c7b9291c8942f6`) and adapted
minimally:

- `src/modules/ModuleRegistry.cpp` registers only the bundled modules
  (upstream registers its full module collection here).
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
