#pragma once

namespace bedrocktools::launcher {

// The launcher numbers keys the way the game itself does: the digits and
// letters are their ASCII values ('1' == 49), and escape/back is 27. That is
// the numbering the launcher's own on-screen buttons inject with.
inline constexpr int GameKeyEscape = 27;

// The Android key codes for the two keys that leave a screen, as the Android
// view layer reports them to the activity.
inline constexpr int AndroidKeyBack = 4;
inline constexpr int AndroidKeyEscape = 111;

// Injects one key press (down, then up) into the game through the launcher's
// key-injection bridge (the prebuilt library behind
// org.vclient.launcher.core.mods.inbuilt.nativemod.MoreButtonsMod, which the
// launcher's hotbar buttons already use to press the number keys).
//
// Returns false when the bridge cannot be reached - an older launcher build,
// or a launcher that loads the native modules without its Java side - so the
// caller can decide what to do instead of assuming the key arrived.
bool injectGameKey(int keyCode);

// Presses the game's own Back action, the one the Android Back key and the
// launcher's own text-input handling run: `MainActivity.nativeBackPressed()`,
// the game's "leave the current screen" call. A screen (a container, the chat,
// the pause menu) is closed client side and the matching packet is sent by the
// game, exactly as if the player had tapped the screen's close button.
//
// The call is reached through the JNI entry point the game's library already
// exports, so it needs no Java class lookup. Returns false when that entry
// point cannot be found in this build.
bool pressActivityBack();

// Sends one Android key press (down, then up) to the game's activity through
// its own `dispatchKeyEvent`, which is the path a real key takes: the game
// handles it and routes it to whatever screen is open.
//
// Returns false when the activity cannot be reached.
bool dispatchActivityKey(int androidKeyCode);

}
