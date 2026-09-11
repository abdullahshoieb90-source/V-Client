package com.vclient.app.game

import android.content.Context
import android.content.res.AssetManager
import android.os.Build
import android.util.Log
import java.io.File

/**
 * Loads an imported Bedrock runtime inside V-Client's process.
 *
 * The game APK is supplied by the user and remains in the app-private runtime
 * directory. Nothing from the official game is checked into this repository.
 * Loading the native image before MainActivity.onCreate is the important part:
 * starting the installed Minecraft package would create a different process and
 * could not use V-Client's per-profile storage paths.
 */
object GameRuntimeLoader {
    private const val TAG = "VClientRuntime"
    private const val GAME_LIBRARY = "libminecraftpe.so"

    private val loadLock = Any()
    private val loadedPaths = mutableSetOf<String>()

    data class PreparedRuntime(
        val apkFile: File,
        val abi: String,
        val nativeDirectory: File,
        val assets: AssetManager,
    )

    /**
     * Makes the imported APK available to the local game Activity.
     *
     * Android's linker resolves dependencies by SONAME, so dependencies are
     * loaded before libminecraftpe. The exact optional library set changes
     * between Bedrock versions; unknown .so files are attempted after the
     * well-known dependencies instead of being discarded.
     */
    fun prepare(context: Context, apkFile: File): PreparedRuntime {
        require(apkFile.isFile && apkFile.length() > 0L) {
            "Runtime APK is missing: ${apkFile.absolutePath}"
        }

        val abi = selectAbi(apkFile)
        val runtimeDirectory = apkFile.parentFile
            ?: error("Runtime APK has no parent directory")
        val nativeDirectory = runtimeDirectory.resolve("lib/$abi")
        val libraries = nativeDirectory.listFiles { file ->
            file.isFile && file.extension.equals("so", ignoreCase = true)
        }.orEmpty().associateBy { it.name }

        val gameLibrary = libraries[GAME_LIBRARY]
            ?: error("The imported APK has no $GAME_LIBRARY for $abi")

        val preferredOrder = listOf(
            "libc++_shared.so",
            "libfmod.so",
            "libMediaDecoders_Android.so",
            "libHttpClient.Android.so",
            "libPlayFabMultiplayer.so",
            "libmaesdk.so",
            GAME_LIBRARY,
            "libgxcore.so",
        )
        val ordered = buildList<File> {
            preferredOrder.forEach { name ->
                libraries[name]?.let { add(it) }
            }
            libraries.values
                .filterNot { it.name in preferredOrder }
                .sortedBy { it.name }
                .forEach { add(it) }
        }

        val failures = mutableListOf<String>()

        fun attemptLoad(library: File, source: String) {
            try {
                loadOnce(library)
            } catch (error: UnsatisfiedLinkError) {
                failures += "${library.name}: ${error.message ?: "linker error"}"
                Log.w(TAG, "Could not load $source ${library.name}", error)
            }
        }

        // Load runtime dependencies first. Launcher support libraries may use
        // libc++_shared from the imported runtime, so they must come after
        // these dependencies but before libminecraftpe.
        val engineAndAfter = setOf(GAME_LIBRARY, "libgxcore.so")
        ordered.filterNot { it.name in engineAndAfter }
            .forEach { attemptLoad(it, "runtime") }

        // LeviLaunchroid ships these bootstrap/support libraries with the
        // launcher rather than inside every imported game APK. If the runtime
        // itself does not provide them, use the copy packaged in app/jniLibs.
        val bundledDirectory = File(context.applicationInfo.nativeLibraryDir)
        val runtimeNames = libraries.keys
        listOf("libmaesdk.so", "libPlayFabMultiplayer.so")
            .filterNot { it in runtimeNames }
            .map { bundledDirectory.resolve(it) }
            .filter { it.isFile }
            .forEach { attemptLoad(it, "bundled") }

        ordered.filter { it.name in engineAndAfter }
            .forEach { attemptLoad(it, "runtime") }

        if (!isLoaded(gameLibrary)) {
            val detail = failures.joinToString(separator = "\n")
            error("Could not load $GAME_LIBRARY for $abi${if (detail.isBlank()) "" else "\n$detail"}")
        }

        return PreparedRuntime(
            apkFile = apkFile,
            abi = abi,
            nativeDirectory = nativeDirectory,
            assets = createAssetManager(context, apkFile),
        )
    }

    private fun loadOnce(file: File) {
        synchronized(loadLock) {
            val path = file.absolutePath
            if (path in loadedPaths) return
            System.load(path)
            loadedPaths += path
            Log.i(TAG, "Loaded ${file.name}")
        }
    }

    private fun isLoaded(file: File): Boolean = synchronized(loadLock) {
        file.absolutePath in loadedPaths
    }

    private fun selectAbi(apkFile: File): String {
        val supported = Build.SUPPORTED_ABIS.toList()
        val available = apkFile.parentFile
            ?.resolve("lib")
            ?.listFiles { file -> file.isDirectory }
            ?.map { it.name }
            ?.toSet()
            .orEmpty()

        return supported.firstOrNull { it in available }
            ?: listOf("arm64-v8a", "armeabi-v7a", "x86_64", "x86")
                .firstOrNull { it in available }
            ?: error("The imported APK has no native libraries for this device")
    }

    @Suppress("DEPRECATION")
    private fun createAssetManager(context: Context, apkFile: File): AssetManager {
        val assets = AssetManager::class.java.newInstance()
        val addAssetPath = AssetManager::class.java
            .getMethod("addAssetPath", String::class.java)

        // Put the game APK first, then V-Client's resources. This mirrors the
        // resource/asset setup used by LeviLaunchroid without installing the APK.
        addAssetPath.invoke(assets, apkFile.absolutePath)
        addAssetPath.invoke(assets, context.packageResourcePath)
        return assets
    }
}
