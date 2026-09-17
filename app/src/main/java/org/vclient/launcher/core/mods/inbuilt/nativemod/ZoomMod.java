package org.vclient.launcher.core.mods.inbuilt.nativemod;

/**
 * Zoom hook on top of the prebuilt {@code libinbuiltmods.so}. The native
 * methods live in the {@code org.levimc.launcher} compatibility package,
 * whose names match the JNI entry points the prebuilt library exports (see
 * that package's documentation); this class only delegates to them.
 */
public class ZoomMod {

    public static boolean init() {
        if (!InbuiltModsNative.loadLibrary()) {
            return false;
        }
        return nativeInit();
    }

    public static boolean nativeInit() {
        return org.levimc.launcher.core.mods.inbuilt.nativemod.ZoomMod.nativeInit();
    }

    public static void nativeOnKeyDown() {
        org.levimc.launcher.core.mods.inbuilt.nativemod.ZoomMod.nativeOnKeyDown();
    }

    public static void nativeOnKeyUp() {
        org.levimc.launcher.core.mods.inbuilt.nativemod.ZoomMod.nativeOnKeyUp();
    }

    public static void nativeOnScroll(float delta) {
        org.levimc.launcher.core.mods.inbuilt.nativemod.ZoomMod.nativeOnScroll(delta);
    }

    public static void nativeSetZoomLevel(long level) {
        org.levimc.launcher.core.mods.inbuilt.nativemod.ZoomMod.nativeSetZoomLevel(level);
    }

    public static void nativeSetTransitionDuration(int duration) {
        org.levimc.launcher.core.mods.inbuilt.nativemod.ZoomMod.nativeSetTransitionDuration(duration);
    }
}
