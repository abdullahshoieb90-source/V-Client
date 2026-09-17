package org.levimc.launcher.core.mods.inbuilt.nativemod;

/**
 * Native declarations bound to the prebuilt {@code libinbuiltmods.so} (see
 * the package documentation). Do not rename the class or its methods: the
 * library exports its JNI entry points under this exact name, for example
 * {@code Java_org_levimc_launcher_core_mods_inbuilt_nativemod_MoreButtonsMod_nativeSendKey}.
 */
public final class MoreButtonsMod {

    private MoreButtonsMod() {}

    public static native boolean nativeInit();
    public static native void nativeSendKey(int keyCode, boolean down);
}
