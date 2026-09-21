package org.vclient.launcher.core.mods.builtin;

import android.content.Context;
import android.util.Log;

import org.vclient.launcher.core.mods.ModManager;

import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.nio.channels.FileChannel;

/**
 * Publishes the native modules bundled with the launcher (Hitbox, Nametag,
 * Fullbright, NoFog, Fog Color, Inventory HUD, Armor HUD, Crosshair,
 * Keystrokes, Ping Counter, Arrow Counter, Totem Counter, Reach Counter,
 * AutoSprint, ChestStealer, AutoArmor and InvHelper, vendored from
 * BedrockToolsPlus / BedrockTools, with ChestStealer and InvHelper ported from the
 * LuminaClient project) as a regular preloader mod, so they are loaded and
 * managed through exactly the same pipeline as user-installed native mods.
 *
 * <p>The prebuilt {@code libvmods.so} ships inside the APK's
 * {@code nativeLibraryDir}. At load time it is published together with its
 * manifest into {@code files/builtinmods/VClientMods/} and registered with
 * the preloader via {@link ModManager#initializeLoadedMod}. Registering is
 * idempotent on the native side, so calling {@link #ensureLoaded} repeatedly
 * is cheap.
 */
public final class BuiltInMod {
    private static final String TAG = "BuiltInMod";

    public static final String MOD_DIR_NAME = "VClientMods";
    public static final String LIB_FILE_NAME = "libvmods.so";

    private static final String MANIFEST_JSON = "{\n"
            + "  \"type\": \"preload-native\",\n"
            + "  \"name\": \"V Client Mods\",\n"
            + "  \"description\": \"Built-in modules: Hitbox, Nametag, Fullbright, NoFog, Fog Color, Inventory HUD, Armor HUD, Crosshair, Keystrokes, Ping Counter, Arrow Counter, Totem Counter, Reach Counter, AutoSprint, ChestStealer, AutoArmor and InvHelper\",\n"
            + "  \"author\": \"V Client\",\n"
            + "  \"version\": \"1.0.0\",\n"
            + "  \"entry\": \"" + LIB_FILE_NAME + "\",\n"
            + "  \"minecraft_versions\": []\n"
            + "}\n";

    private static volatile boolean loaded;

    private BuiltInMod() {
    }

    /**
     * Makes sure the built-in mod library is published and registered with
     * the preloader. Safe to call from any thread; failures are logged and
     * never propagated.
     */
    public static boolean ensureLoaded(Context context) {
        if (loaded) return true;
        if (context == null) return false;
        if (!ModManager.ensurePreloaderLoaded()) return false;

        synchronized (BuiltInMod.class) {
            if (loaded) return true;
            try {
                Context app = context.getApplicationContext();
                File modRoot = new File(app.getFilesDir(), "builtinmods/" + MOD_DIR_NAME);
                if (!modRoot.isDirectory() && !modRoot.mkdirs()) {
                    Log.e(TAG, "Failed to create built-in mod directory: " + modRoot);
                    return false;
                }

                File libFile = publishLibrary(app, modRoot);
                if (libFile == null) return false;
                writeManifest(new File(modRoot, "manifest.json"));

                loaded = ModManager.initializeLoadedMod(
                        libFile.getAbsolutePath(), modRoot.getAbsolutePath(), null);
                if (!loaded) {
                    Log.e(TAG, "Preloader refused the built-in mod library");
                } else {
                    Log.i(TAG, "Built-in mod registered: " + libFile);
                }
                return loaded;
            } catch (Throwable t) {
                Log.e(TAG, "Failed to load built-in mod", t);
                return false;
            }
        }
    }

    private static File publishLibrary(Context app, File modRoot) {
        File source = new File(app.getApplicationInfo().nativeLibraryDir, LIB_FILE_NAME);
        if (!source.isFile()) {
            // Fall back to extracting straight from the APK in case the
            // packaging config ever stops extracting native libraries to
            // nativeLibraryDir.
            source = extractFromApk(app, modRoot);
        }
        if (source == null || !source.isFile()) {
            Log.e(TAG, "Built-in mod library missing from APK");
            return null;
        }

        File target = new File(modRoot, LIB_FILE_NAME);
        if (target.isFile() && target.length() == source.length()) {
            return target;
        }

        File temp = new File(modRoot, LIB_FILE_NAME + ".tmp");
        copyFile(source, temp);
        if (temp.length() != source.length()) {
            Log.e(TAG, "Failed to copy built-in mod library completely");
            //noinspection ResultOfMethodCallIgnored
            temp.delete();
            return null;
        }
        if (target.exists() && !target.delete()) {
            Log.e(TAG, "Failed to replace stale built-in mod library");
            //noinspection ResultOfMethodCallIgnored
            temp.delete();
            return null;
        }
        if (!temp.renameTo(target)) {
            Log.e(TAG, "Failed to finalize built-in mod library");
            //noinspection ResultOfMethodCallIgnored
            temp.delete();
            return null;
        }
        return target;
    }

    private static void writeManifest(File manifestFile) throws IOException {
        String current = manifestFile.isFile() ? readText(manifestFile) : null;
        if (MANIFEST_JSON.equals(current)) return;
        try (FileOutputStream out = new FileOutputStream(manifestFile)) {
            out.write(MANIFEST_JSON.getBytes(java.nio.charset.StandardCharsets.UTF_8));
        }
    }

    private static String readText(File file) {
        try (FileInputStream in = new FileInputStream(file)) {
            java.nio.ByteBuffer buffer = java.nio.ByteBuffer.allocate((int) file.length());
            FileChannel channel = in.getChannel();
            while (channel.read(buffer) > 0) {
                // read to end
            }
            return new String(buffer.array(), 0, buffer.position(), java.nio.charset.StandardCharsets.UTF_8);
        } catch (IOException e) {
            return null;
        }
    }

    private static void copyFile(File source, File target) {
        try (FileInputStream in = new FileInputStream(source);
             FileOutputStream out = new FileOutputStream(target);
             FileChannel inChannel = in.getChannel();
             FileChannel outChannel = out.getChannel()) {
            long size = inChannel.size();
            long position = 0;
            while (position < size) {
                position += inChannel.transferTo(position, size - position, outChannel);
            }
            outChannel.force(true);
        } catch (IOException e) {
            Log.e(TAG, "Failed to copy built-in mod library", e);
        }
    }

    private static File extractFromApk(Context app, File modRoot) {
        String apkPath = app.getApplicationInfo().sourceDir;
        if (apkPath == null) return null;
        File out = new File(modRoot, LIB_FILE_NAME + ".extracted");
        try (java.util.zip.ZipFile zip = new java.util.zip.ZipFile(apkPath)) {
            java.util.zip.ZipEntry entry = null;
            for (java.util.Enumeration<? extends java.util.zip.ZipEntry> entries = zip.entries();
                 entries.hasMoreElements(); ) {
                java.util.zip.ZipEntry candidate = entries.nextElement();
                String name = candidate.getName();
                if (name.startsWith("lib/") && name.endsWith('/' + LIB_FILE_NAME)) {
                    entry = candidate;
                    break;
                }
            }
            if (entry == null) return null;
            try (java.io.InputStream in = zip.getInputStream(entry);
                 FileOutputStream fout = new FileOutputStream(out)) {
                byte[] buffer = new byte[65536];
                int read;
                while ((read = in.read(buffer)) > 0) {
                    fout.write(buffer, 0, read);
                }
            }
            return out;
        } catch (IOException e) {
            Log.e(TAG, "Failed to extract built-in mod library from APK", e);
            //noinspection ResultOfMethodCallIgnored
            out.delete();
            return null;
        }
    }
}
