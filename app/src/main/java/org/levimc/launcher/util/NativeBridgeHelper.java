package org.levimc.launcher.util;

import androidx.annotation.Keep;

/**
 * JNI binding shim for the prebuilt {@code libgxcore.so}.
 *
 * <p>The gxcore native library registers its JNI entry points at
 * {@code JNI_OnLoad} time against the hard-coded class
 * {@code org/levimc/launcher/util/NativeBridgeHelper} (the class name is
 * recovered from an obfuscated blob inside the binary), so it cannot bind to
 * the renamed {@code org.vclient} package. This shim declares exactly those
 * four native methods under the original package; the renamed
 * {@code org.vclient.launcher.util.NativeBridgeHelper} delegates to it.
 *
 * <p>Do not rename this class or its methods, and do not add logic here: the
 * symbols are resolved dynamically by libgxcore, not by JNI name mangling.
 */
@Keep
public final class NativeBridgeHelper {
    private NativeBridgeHelper() {}

    public static native boolean nativeScanImage(String inputPath);

    public static native boolean nativeRewriteImage(String inputPath, String outputPath);

    public static native void nativeBootstrapGxCore();

    public static native String nativeLoadMinecraftRuntime(String libraryPath);
}