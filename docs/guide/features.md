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

### Built-in Modules

V Client also ships a small set of native modules inside the app itself, vendored from [BedrockToolsPlus](https://github.com/abdullahshoieb90-source/BedrockToolsPlus-) and [BedrockTools](https://github.com/QYCottage/BedrockTools):

- **Hitbox** – draws configurable hitboxes around actors.
- **Nametag** – shows your own nametag while playing in third-person view.
- **Fullbright** – removes darkness by maxing out the game's light level.
- **NoFog** – removes the world fog for clear long-distance visibility.
- **Fog Color** – tints the world fog, either a solid color or an animated rainbow.
- **Inventory HUD** – shows your inventory grid on the HUD without opening the inventory, with stack counts, durability bars and slot backgrounds.
- **Armor HUD** – shows your armor and offhand on the HUD, with durability numbers and a horizontal layout option.
- **Crosshair** – replaces the vanilla crosshair with configurable shapes, colors, size, outline and a hit indicator.
- **Keystrokes** – shows your W/A/S/D, jump and sneak presses plus LMB/RMB presses with mouse CPS counters on the HUD, with a configurable color, rounded keys and a rainbow option.
- **Ping Counter** – displays the current server ping on the HUD, with an optional background box.
- **Arrow Counter** – shows how many arrows you carry (main inventory plus offhand, without double counting), with configurable colors and background.
- **Totem Counter** – shows how many totems of undying you carry (main inventory plus offhand, without double counting), with configurable colors and background.
- **Reach Counter** – displays the reach distance of your last attack on the HUD.
- **AutoSprint** – holds the native sprint input for you, so you keep sprinting without holding the button.
- **ChestStealer** – quick-moves items from an opened storage container, with independent toggles for blocks, armor, tools/weapons, and other items (excluding blocks, armor, and tools), so multiple types can be selected together; it can then close the container when no matching item remains (ported from [LuminaClient](https://github.com/TheProjectLumina/LuminaClient)). Under **Take Armor**, **Best Armor Only** compares the armor a container holds per slot and moves only the strongest piece of each of the four armor slots out — the comparison is the material (leather … netherite), then the total durability, then the durability left, so weaker pieces and spare copies of a slot stay behind — and **Armor Upgrade Only** additionally leaves anything that is not better than the piece you already wear. What a container gave is remembered for that container, so reopening the same chest does not make the module work its way down to the weaker pieces; opening a different chest starts from scratch.
- **AutoArmor** – equips the strongest armor piece of each slot from your inventory while your own inventory screen is open, so a better piece you carry (or one a container module just brought in) goes on without any manual swapping. It makes the move a shift-click makes, one move per **Delay** (250 ms by default): the game's own quick-move is called on the piece and routes a wearable item into the armor slot it belongs to, and a worn piece it beats is taken off first (the only way to fill an armor slot that is already occupied, since a quick-move never replaces what you wear). The module checks with the screen that the piece is really in the slot it is about to move, never acts while you are tapping the screen yourself, and says on the HUD what it is doing - so a piece it cannot move does not become a wrong move. Pieces in your inventory **and in your hotbar** are equipped; which collection of the screen holds a piece is asked of the screen itself, and a piece the screen does not show anywhere is reported on the HUD instead of being moved. Armor is compared like ChestStealer compares it — material (leather … netherite), then total durability, then durability left — so enchantments do not count, and a worn elytra is left alone unless **Keep Elytra** is turned off. **Swap Worn Armor** can be turned off to only fill empty slots and never touch what you wear. **Debug Log** writes every decision to the launcher's log overlay under the `AutoArmor` tag and draws the module's state and last action on the HUD, which is what to look at if a piece is not equipped.
- **InvHelper** – the InvHelper module of [LuminaClient](https://github.com/TheProjectLumina/LuminaClient), running inside the game. **Drop Useless Items** throws a blacklist of junk (dirt, gravel, rotten flesh, …). **Organize Tools** puts the best sword, pickaxe, axe and shovel into the first hotbar slots. **Organize Blocks** puts the biggest stack of each useful building block (planks, cobblestone, obsidian, …) at the front of the inventory grid. Lumina drives both through the protocol; here a move is the tap a finger on a slot makes (so the inventory screen has to be open) and a drop is the same Q the launcher's Quick Drop button sends (so the inventory screen has to be closed). Junk in the grid is staged onto an empty hotbar slot while the screen is open, then thrown once it is closed. **Delay** (100 ms by default). A chest or shulker box is left to ChestStealer. **Debug Log** writes every decision to logcat under the `InvHelper` tag.

They are registered with the preloader like any other native mod, so you can toggle and configure each one from the in-game mod menu. Settings persist per version in the built-in mod's `config.json`.

Developer documentation lives under [Developer](/guide/developer), with the Preloader API reference available from that section.
