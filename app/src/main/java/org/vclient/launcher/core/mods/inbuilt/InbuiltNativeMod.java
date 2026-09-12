package org.vclient.launcher.core.mods.inbuilt;

import android.content.Context;
import android.content.pm.ApplicationInfo;
import android.system.Os;
import android.util.Log;

import org.vclient.launcher.core.mods.Mod;
import org.vclient.launcher.core.mods.ModManager;
import org.vclient.launcher.core.mods.config.ModConfigManager;

import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.OutputStreamWriter;
import java.util.Collections;

/**
 * Installs and loads V Client's inbuilt native mod.
 *
 * <p>The mod itself is built from {@code app/src/main/cpp/vclientmodules} and shipped inside
 * the APK as {@code libvclientmodules.so}, so it is already present in the app's native library
 * directory (the only location the game process is guaranteed to be able to dlopen from). The
 * preloader nevertheless requires a mod directory with a {@code manifest.json} next to the
 * entry library, so this class stages that directory under the launcher's own files directory:
 *
 * <pre>
 *   &lt;filesDir&gt;/inbuilt_mods/vclient-modules/
 *       manifest.json
 *       libvclientmodules.so   (symlink into the native library dir, copied when that fails)
 *       config/config.json     (the mod's own settings, editable from the mod menu)
 *       resources/
 * </pre>
 *
 * <p>Loading happens before the game starts; the actual {@code enable()} phase is driven by
 * {@link ModManager#enableLoadedMods()} in the Minecraft activity, which is what publishes the
 * modules into the mod menu through the preloader's external mod bridge.
 */
public final class InbuiltNativeMod {
    public static final String MOD_ID = "vclient-modules";
    public static final String DISPLAY_NAME = "V Client Modules";
    public static final String LIBRARY_FILE_NAME = "libvclientmodules.so";
    public static final String VERSION = "1.0.0";

    private static final String TAG = "InbuiltNativeMod";
    private static final String ROOT_DIR_NAME = "inbuilt_mods";
    private static final String MANIFEST_FILE_NAME = "manifest.json";
    private static final String PRELOAD_NATIVE_TYPE = "preload-native";
    private static final int COPY_BUFFER_SIZE = 8192;

    private InbuiltNativeMod() {
    }

    public static File getModRoot(Context context) {
        return new File(new File(context.getFilesDir(), ROOT_DIR_NAME), MOD_ID);
    }

    /**
     * Stages the packaged native mod and registers it with the preloader.
     *
     * @return {@code true} when the mod was loaded (or was already loaded) by the preloader.
     */
    public static boolean installAndLoad(Context context) {
        Context appContext = context.getApplicationContext();
        try {
            File source = resolvePackagedLibrary(appContext);
            if (source == null || !source.isFile() || source.length() <= 0) {
                Log.i(TAG, "Inbuilt native mod is not packaged for this ABI");
                return false;
            }

            File modRoot = getModRoot(appContext);
            if (!modRoot.isDirectory() && !modRoot.mkdirs()) {
                Log.w(TAG, "Failed to create inbuilt mod directory: " + modRoot.getAbsolutePath());
                return false;
            }

            File target = new File(modRoot, LIBRARY_FILE_NAME);
            if (!stageLibrary(source, target)) {
                return false;
            }
            writeManifest(modRoot);
            ensureDirectory(new File(modRoot, ModConfigManager.CONFIG_DIR_NAME));
            ensureDirectory(new File(modRoot, "resources"));

            Mod mod = new Mod(
                    MOD_ID,
                    LIBRARY_FILE_NAME,
                    LIBRARY_FILE_NAME,
                    DISPLAY_NAME,
                    Collections.emptyList(),
                    "V Client",
                    VERSION,
                    null,
                    new File(modRoot, MANIFEST_FILE_NAME).getAbsolutePath(),
                    "Inbuilt game modules for Minecraft Bedrock",
                    modRoot.getAbsolutePath(),
                    new File(modRoot, ModConfigManager.CONFIG_DIR_NAME).getAbsolutePath(),
                    true,
                    1,
                    true,
                    0
            );
            return ModManager.initializeLoadedMod(target.getAbsolutePath(), modRoot.getAbsolutePath(), mod);
        } catch (Exception e) {
            Log.w(TAG, "Failed to install the inbuilt native mod", e);
            return false;
        }
    }

    /**
     * @return the {@code libvclientmodules.so} extracted with the APK, or {@code null} when the
     *         build did not package it (for example a host/unit-test run).
     */
    private static File resolvePackagedLibrary(Context context) {
        ApplicationInfo applicationInfo = context.getApplicationInfo();
        String nativeLibraryDir = applicationInfo == null ? null : applicationInfo.nativeLibraryDir;
        if (nativeLibraryDir == null || nativeLibraryDir.isEmpty()) return null;
        File candidate = new File(nativeLibraryDir, LIBRARY_FILE_NAME);
        return candidate.isFile() ? candidate : null;
    }

    /**
     * Places the entry library inside the mod root. A symlink is preferred because the library is
     * the exact file the app already extracted; the copy path keeps the install working on
     * filesystems that reject symlinks. An already staged library is only replaced when the
     * packaged one changed size, which is how an app update refreshes the mod.
     */
    private static boolean stageLibrary(File source, File target) throws IOException {
        if (isUpToDate(source, target)) return true;

        deleteQuietly(target);
        deleteQuietly(new File(target.getAbsolutePath() + ".tmp"));
        try {
            Os.symlink(source.getAbsolutePath(), target.getAbsolutePath());
            if (target.isFile()) return true;
        } catch (Exception ignored) {
            // Fall through to a plain copy: some filesystems reject symlinks.
        }
        deleteQuietly(target);

        File temporary = new File(target.getAbsolutePath() + ".tmp");
        try (FileInputStream in = new FileInputStream(source);
             FileOutputStream out = new FileOutputStream(temporary)) {
            byte[] buffer = new byte[COPY_BUFFER_SIZE];
            int read;
            while ((read = in.read(buffer)) > 0) {
                out.write(buffer, 0, read);
            }
        }
        if (!target.delete() && target.exists()) {
            return false;
        }
        if (!temporary.renameTo(target)) {
            deleteQuietly(temporary);
            return false;
        }
        return target.isFile() && target.length() > 0;
    }

    private static boolean isUpToDate(File source, File target) {
        if (!target.exists() || target.length() <= 0) return false;
        try {
            return target.length() == source.length();
        } catch (Exception ignored) {
            return false;
        }
    }

    /**
     * Writes the manifest the preloader parses to describe the mod. The values are fixed strings
     * apart from the version, so they are written directly instead of pulling in a JSON library.
     */
    private static void writeManifest(File modRoot) throws IOException {
        File manifestFile = new File(modRoot, MANIFEST_FILE_NAME);
        String expected = buildManifestJson();
        if (expected.equals(readManifest(manifestFile))) return;
        try (OutputStreamWriter writer = new OutputStreamWriter(new FileOutputStream(manifestFile), "UTF-8")) {
            writer.write(expected);
        }
    }

    private static String buildManifestJson() {
        return "{\n"
                + "  \"type\": \"" + PRELOAD_NATIVE_TYPE + "\",\n"
                + "  \"name\": \"" + DISPLAY_NAME + "\",\n"
                + "  \"author\": \"V Client\",\n"
                + "  \"version\": \"" + VERSION + "\",\n"
                + "  \"entry\": \"" + LIBRARY_FILE_NAME + "\",\n"
                + "  \"description\": \"Inbuilt game modules for Minecraft Bedrock\",\n"
                + "  \"minecraft_versions\": []\n"
                + "}\n";
    }

    private static String readManifest(File manifestFile) {
        try (java.io.BufferedReader reader = new java.io.BufferedReader(
                new java.io.InputStreamReader(new FileInputStream(manifestFile), "UTF-8"))) {
            StringBuilder content = new StringBuilder();
            String line;
            while ((line = reader.readLine()) != null) {
                content.append(line).append('\n');
            }
            return content.toString();
        } catch (IOException ignored) {
            return null;
        }
    }

    private static void ensureDirectory(File directory) {
        if (!directory.isDirectory()) {
            // Best effort: the mod creates what it needs, this only keeps the
            // config editor in the mod menu from pointing at a missing path.
            directory.mkdirs();
        }
    }

    /** Deletes a path without touching the caller's flow; dangling symlinks included. */
    private static void deleteQuietly(File file) {
        try {
            file.delete();
        } catch (Exception ignored) {
        }
    }
}
