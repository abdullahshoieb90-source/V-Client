# Features

V Client is centered on day-to-day Minecraft Bedrock launcher workflows. Native mod APIs exist, but they are an extension point for developers rather than the default user path.

## Version and Instance Management

Use versions and instances to keep different Minecraft setups separated. Version isolation is especially useful when testing imported versions, mods, worlds, or settings that should not affect your main setup.

## Content Management

The launcher includes tools for managing worlds, resource packs, and related launcher data. Use these tools to import content, export content, or create backups before risky changes.

Backups are intended for recovery and migration. Keep important backups outside the app data directory as well if the data matters.

## Xbox Accounts

V Client can manage multiple Xbox accounts inside the launcher. Select the account you want before launching Minecraft so the game starts with the expected identity.

## Quick Launch

Quick Launch uses Minecraft URI actions to jump directly into common flows. Depending on the action, you can open a game screen, connect to a server, add a server, join a Realm, load a local world, or execute a command.

## Native Modules

Native SO modules are supported for users who intentionally install them and for developers building extensions. These modules run native code, so only install packages you trust.

Developer documentation lives under [Developer](/guide/developer), with the Preloader API reference available from that section.

## Inbuilt Game Modules

V Client ships its own native mod inside the APK (`app/src/main/cpp/vclientmodules`), so these modules are
available on every launch without downloading anything:

| Module | Description |
| --- | --- |
| Hitbox | Draws the collision box of the mob or player under the crosshair, with an indicator color while a target is selected. |
| Crosshair | Replaces the game crosshair with one of many shapes, with scale, thickness, color, outline, and an aim-at-entity indicator. |
| Inventory HUD | Shows the 27 slots of the inventory grid on the HUD, with stack counts, durability bars and slot backgrounds. |
| Armor | Shows helmet, chestplate, leggings, boots and the offhand item as a separate HUD element, with durability numbers and an optional horizontal layout. |
| CommentKey | Sends a fixed chat message when its keybind is pressed. |
| Command Hotkey | Runs configured commands from keybinds or from the on-screen buttons it registers with the launcher. |

Each module appears in the mod menu under the **V Client Modules** group with its own toggle, keybind and
settings, and its HUD elements can be moved in the HUD Editor. Settings persist in the mod's own config file at
`<launcher files dir>/inbuilt_mods/vclient-modules/config/config.json`, which is also editable from the mod menu's
config screen.

If a module ever crashes the game or costs too much performance, turn **Settings → Inbuilt game modules** off: the
mod is then not loaded at all on the next launch, and the launcher keeps working exactly as before. The mod is
loaded after Minecraft's own libraries are in the process, so a game update never leaves its hooks behind
half-installed.

> **License:** that directory is a port of BedrockToolsPlus and is licensed under the GNU GPL-3.0, unlike the
> Apache-2.0 license used by the rest of the launcher. See `app/src/main/cpp/vclientmodules/LICENSE`.

