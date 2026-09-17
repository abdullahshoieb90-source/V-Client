package org.vclient.launcher.core.mods.inbuilt.nativemod;

public final class HotbarSlotMod {
    private static boolean initialized;
    private static boolean initAttempted;

    private HotbarSlotMod() {}

    public static synchronized boolean initialize() {
        if (initialized) return true;
        if (initAttempted) return false;
        initAttempted = true;
        if (!InbuiltModsNative.loadLibrary()) return false;
        initialized = nativeInit();
        return initialized;
    }

    public static void setEnabled(boolean enabled) {
        if (enabled && !initialize()) return;
        if (!InbuiltModsNative.isLoaded()) return;
        nativeSetEnabled(enabled);
    }

    public static void setItemIconsEnabled(boolean enabled) {
        if (enabled && !initialize()) return;
        if (!InbuiltModsNative.isLoaded()) return;
        nativeSetItemIconsEnabled(enabled);
    }

    public static void setSlotState(int slot, float x, float y, float width, float height,
                                    float surfaceWidth, float surfaceHeight, float alpha,
                                    boolean visible, boolean pressed) {
        if (!initialize()) return;
        nativeSetSlotState(slot, x, y, width, height, surfaceWidth, surfaceHeight, alpha, visible, pressed);
    }

    public static boolean hasItem(int slot) {
        return initialize() && nativeHasItem(slot);
    }

    public static int getItemCount(int slot) {
        return initialize() ? nativeGetItemCount(slot) : 0;
    }

    public static void clearSlot(int slot) {
        if (!InbuiltModsNative.isLoaded()) return;
        nativeClearSlot(slot);
    }

    private static boolean nativeInit() {
        return org.levimc.launcher.core.mods.inbuilt.nativemod.HotbarSlotMod.nativeInit();
    }

    private static void nativeSetEnabled(boolean enabled) {
        org.levimc.launcher.core.mods.inbuilt.nativemod.HotbarSlotMod.nativeSetEnabled(enabled);
    }

    private static void nativeSetItemIconsEnabled(boolean enabled) {
        org.levimc.launcher.core.mods.inbuilt.nativemod.HotbarSlotMod.nativeSetItemIconsEnabled(enabled);
    }

    private static void nativeSetSlotState(int slot, float x, float y, float width, float height,
                                           float surfaceWidth, float surfaceHeight, float alpha,
                                           boolean visible, boolean pressed) {
        org.levimc.launcher.core.mods.inbuilt.nativemod.HotbarSlotMod.nativeSetSlotState(
                slot, x, y, width, height, surfaceWidth, surfaceHeight, alpha, visible, pressed);
    }

    private static boolean nativeHasItem(int slot) {
        return org.levimc.launcher.core.mods.inbuilt.nativemod.HotbarSlotMod.nativeHasItem(slot);
    }

    private static int nativeGetItemCount(int slot) {
        return org.levimc.launcher.core.mods.inbuilt.nativemod.HotbarSlotMod.nativeGetItemCount(slot);
    }

    private static void nativeClearSlot(int slot) {
        org.levimc.launcher.core.mods.inbuilt.nativemod.HotbarSlotMod.nativeClearSlot(slot);
    }
}
