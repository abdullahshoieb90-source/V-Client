package org.levimc.launcher.core.mods.inbuilt.nativemod;

/**
 * Native declarations bound to the prebuilt {@code libinbuiltmods.so} (see
 * the package documentation). Do not rename the class or its methods: the
 * library exports its JNI entry points under this exact name.
 */
public final class HotbarSlotMod {

    private HotbarSlotMod() {}

    public static native boolean nativeInit();
    public static native void nativeSetEnabled(boolean enabled);
    public static native void nativeSetItemIconsEnabled(boolean enabled);
    public static native void nativeSetSlotState(int slot, float x, float y, float width, float height,
                                                 float surfaceWidth, float surfaceHeight, float alpha,
                                                 boolean visible, boolean pressed);
    public static native boolean nativeHasItem(int slot);
    public static native int nativeGetItemCount(int slot);
    public static native void nativeClearSlot(int slot);
}
