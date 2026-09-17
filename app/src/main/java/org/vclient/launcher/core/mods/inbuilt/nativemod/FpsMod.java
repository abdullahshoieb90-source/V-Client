package org.vclient.launcher.core.mods.inbuilt.nativemod;

/**
 * FPS counter hook on top of the prebuilt {@code libinbuiltmods.so}. The
 * native methods live in the {@code org.levimc.launcher} compatibility
 * package, whose names match the JNI entry points the prebuilt library
 * exports; this class only delegates to them.
 */
public class FpsMod {

    public static boolean init() {
        if (!InbuiltModsNative.loadLibrary()) {
            return false;
        }
        return nativeInit();
    }

    public static boolean nativeInit() {
        return org.levimc.launcher.core.mods.inbuilt.nativemod.FpsMod.nativeInit();
    }

    public static int nativeGetFps() {
        return org.levimc.launcher.core.mods.inbuilt.nativemod.FpsMod.nativeGetFps();
    }

    public static boolean nativeIsInitialized() {
        return org.levimc.launcher.core.mods.inbuilt.nativemod.FpsMod.nativeIsInitialized();
    }
}
