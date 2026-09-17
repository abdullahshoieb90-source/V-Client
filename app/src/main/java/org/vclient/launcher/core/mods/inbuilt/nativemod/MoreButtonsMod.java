package org.vclient.launcher.core.mods.inbuilt.nativemod;

import android.app.Activity;
import android.os.SystemClock;
import android.view.InputDevice;
import android.view.KeyEvent;

import org.vclient.launcher.core.minecraft.MinecraftActivityState;

/**
 * Native key-injection bridge backed by {@code libinbuiltmods.so}.
 *
 * <p>The More Buttons module itself was removed, but the Hotbar Slot module still uses this
 * bridge to inject Bedrock key codes straight into the game. The class name and the
 * {@code nativeSendKey} symbol must stay unchanged: they are bound by name to the exported
 * {@code Java_org_vclient_launcher_core_mods_inbuilt_nativemod_MoreButtonsMod_nativeSendKey}
 * entry point in the prebuilt native library.</p>
 */
public final class MoreButtonsMod {
    private static boolean initialized;
    private static boolean initAttempted;

    private MoreButtonsMod() {}

    public static synchronized boolean initialize() {
        if (initialized) return true;
        if (initAttempted) return false;
        initAttempted = true;
        if (!InbuiltModsNative.loadLibrary()) return false;
        initialized = nativeInit();
        return initialized;
    }

    public static boolean sendKey(int keyCode, boolean down) {
        if (keyCode <= 0 || keyCode >= 256) return false;
        if (!initialize()) return false;
        nativeSendKey(keyCode, down);
        return true;
    }

    /**
     * Sends Android's normal Back key through the active Minecraft activity.
     * Container screens already handle this path themselves, so the game
     * closes the UI and sends the matching container-close packet.
     */
    public static boolean closeCurrentScreen() {
        Activity activity = MinecraftActivityState.getCurrentActivity();
        if (activity == null || activity.isFinishing() || activity.isDestroyed()) return false;

        activity.runOnUiThread(() -> {
            long time = SystemClock.uptimeMillis();
            KeyEvent down = new KeyEvent(
                    time, time, KeyEvent.ACTION_DOWN, KeyEvent.KEYCODE_BACK, 0, 0,
                    -1, 0, 0, InputDevice.SOURCE_KEYBOARD);
            KeyEvent up = new KeyEvent(
                    time, time + 10, KeyEvent.ACTION_UP, KeyEvent.KEYCODE_BACK, 0, 0,
                    -1, 0, 0, InputDevice.SOURCE_KEYBOARD);
            activity.dispatchKeyEvent(down);
            activity.dispatchKeyEvent(up);
        });
        return true;
    }


    private static native boolean nativeInit();
    private static native void nativeSendKey(int keyCode, boolean down);
}
