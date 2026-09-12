package org.vclient.launcher.core.mods.inbuilt.nativemod;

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


    private static native boolean nativeInit();
    private static native void nativeSendKey(int keyCode, boolean down);
}
