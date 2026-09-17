package org.levimc.launcher.core.mods.inbuilt.nativemod;

/**
 * Native declarations bound to the prebuilt {@code libinbuiltmods.so} (see
 * the package documentation). Do not rename the class or its methods: the
 * library exports its JNI entry points under this exact name.
 */
public class FpsMod {

    public static native boolean nativeInit();
    public static native int nativeGetFps();
    public static native boolean nativeIsInitialized();
}
