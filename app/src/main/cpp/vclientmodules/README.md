# V Client inbuilt native mod

`libvclientmodules.so` is V Client's own native mod: it is built from this
directory by the same Gradle/CMake invocation that builds the preloader, and it
is loaded into the game process on every launch. Its modules show up in the
launcher's mod menu exactly like the modules of any other native mod, so they
get toggles, keybinds, config, HUD Editor elements and the shared
`config/config.json` editor for free.

## Modules

| Module | What it does |
| --- | --- |
| Hitbox | Draws the collision box of the mob or player under the crosshair, with an indicator color while a target is selected. |
| Crosshair | Replaces the game crosshair with one of several shapes, with scale, thickness, color, outline and an aim-at-entity indicator color. |
| Inventory HUD | Draws the 27 slots of the inventory grid on the HUD (stack counts, durability bars, slot background) without opening the inventory. |
| Armor | Draws helmet, chestplate, leggings, boots and the offhand item as their own HUD element, with durability numbers and an optional horizontal layout. |
| CommentKey | Sends a fixed chat message when its keybind is pressed, through the game's own packet sender. |
| Command Hotkey | Runs configured commands from keybinds or from the on-screen buttons the module registers with the launcher. |

The following modules of the upstream project are deliberately **not** part of
this build, and their sources are not present in this directory: Custom Capes,
Hit Sound, Hotbar Slots, Wings, Effect Display, Block Outline and ESP.

## Layout

```
include/bedrocktools/   Minecraft SDK wrappers, offsets, signatures and the event bus
src/main.cpp            PL_REGISTER_MOD entry point
src/core/               lifecycle (Runtime), game hooks, signature scanning, inventory access
src/config/             config.json load/save
src/launcher/           preloader mod-menu bridge (module registration, keybinds, button refresh)
src/modules/            the modules themselves, one directory per category
```

Directory and namespace names keep the upstream `bedrocktools` spelling on
purpose: renaming them would touch every source line without changing any
behaviour, and keeping them makes the code directly comparable with upstream.
The product identity (mod id, module ids, display names, config path, launcher
class names) is V Client: modules are registered as `vclient.<Name>` under the
mod id `vclient-modules`.

## How it reaches the game

1. `app/build.gradle` runs this CMake project through `externalNativeBuild`, so
   `libvclientmodules.so` lands in the APK's `arm64-v8a` native libraries.
2. `core/mods/inbuilt/InbuiltNativeMod.java` stages the mod directory
   (`<filesDir>/inbuilt_mods/vclient-modules/` with `manifest.json` and the
   library) and registers it with the preloader. This happens after
   Minecraft's own libraries are loaded, so the mod finds `libminecraftpe.so`
   with `RTLD_NOLOAD` instead of having to patch the dynamic loader.
   `Settings → Inbuilt game modules` turns the whole mod off.
3. `ModManager.enableLoadedMods()` calls the mod's `enable()`, which resolves
   signatures, installs hooks and registers the modules with the mod menu.
4. `ModManager.disableAndUnloadLoadedMods()` (Minecraft activity destroy) calls
   `disable()`/`unload()`: the modules stop drawing and unregister from the
   launcher menu, and the library pins its own `dlopen` reference so the
   preloader's append-only input callbacks never point at unmapped code.

## Third-party dependencies

`nlohmann_json` is reused from the preloader's fetch in the same build, and
EnTT (needed only to read the game's entity registry for inventory and armor
icons) is fetched header-only by `CMakeLists.txt`.

## License

These sources are a port of [BedrockToolsPlus](https://github.com/abdullahshoieb90-source/BedrockToolsPlus-),
which is licensed under the GNU General Public License version 3 (see
[`LICENSE`](LICENSE)). Everything in this directory is therefore GPL-3.0
licensed, including the modifications made for V Client; the license text in
this directory takes precedence over the repository's Apache-2.0 license for
this subdirectory, and the resulting combined work (the launcher with this
native mod linked into the APK) is distributed under GPL-3.0 terms for that
component.
