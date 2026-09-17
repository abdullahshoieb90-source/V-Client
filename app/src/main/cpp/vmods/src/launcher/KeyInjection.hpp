#pragma once

namespace bedrocktools::launcher {

// The launcher numbers keys the way the game itself does: the digits and
// letters are their ASCII values ('1' == 49), and escape/back is 27. That is
// the numbering the launcher's own on-screen buttons inject with.
inline constexpr int GameKeyEscape = 27;

// Injects one key press (down, then up) into the game through the launcher's
// key-injection bridge (the prebuilt library behind
// org.vclient.launcher.core.mods.inbuilt.nativemod.MoreButtonsMod, which the
// launcher's hotbar buttons already use to press the number keys).
//
// Returns false when the bridge cannot be reached - an older launcher build,
// or a launcher that loads the native modules without its Java side - so the
// caller can decide what to do instead of assuming the key arrived.
bool injectGameKey(int keyCode);

// Closes the current game screen through the active Minecraft Activity's
// normal Android Back-key path. Falls back to the native Escape key bridge for
// compatibility with launcher builds that do not expose the direct method.
bool closeGameScreen();

// Opens the player's inventory screen through the active Minecraft Activity's
// normal Android KeyCode E path and native key bridge.
bool openGameInventory();

}
