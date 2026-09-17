/**
 * Compatibility bindings for the prebuilt {@code libinbuiltmods.so}.
 *
 * <p>This launcher was renamed from LeviLauncher (package
 * {@code org.levimc.launcher}) to V Client ({@code org.vclient.launcher}),
 * but the bundled {@code libinbuiltmods.so} in {@code jniLibs} is a prebuilt
 * binary whose JNI entry points are still exported under the original
 * package name, for example
 * {@code Java_org_levimc_launcher_core_mods_inbuilt_nativemod_ZoomMod_nativeInit}.
 * JNI resolves a native method against the declaring class's full name, so
 * the classes in {@code org.vclient.launcher...nativemod} cannot bind to
 * those symbols directly - before this package existed, every native call
 * crashed the game process with
 * {@link UnsatisfiedLinkError} right after entering a world.
 *
 * <p>These classes declare exactly the native methods the prebuilt library
 * exports, under exactly the package and class names its symbols encode.
 * The renamed {@code org.vclient.launcher} classes delegate to them, keeping
 * the public API of the renamed classes unchanged. If the native library is
 * ever rebuilt from source against the renamed package, these classes and
 * the delegation can be dropped again.
 */
package org.levimc.launcher.core.mods.inbuilt.nativemod;
