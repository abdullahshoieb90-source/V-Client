package org.levimc.launcher.core.mods.inbuilt.nativemod;

import android.app.Activity;
import android.os.SystemClock;
import android.view.InputDevice;
import android.view.KeyEvent;

import org.vclient.launcher.core.minecraft.MinecraftActivityState;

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
     *
     * <p>V Client key-injection bridge: the built-in native modules (vmods) close
     * the current screen through this method and fall back to {@link #sendKey} with
     * Escape when it is unavailable. It stays in the {@code org.levimc} package so
     * the JNI entry points libinbuiltmods.so exports keep matching; this method is
     * pure Java and adds no native symbol.</p>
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
