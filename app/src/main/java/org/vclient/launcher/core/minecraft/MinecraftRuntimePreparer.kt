package org.vclient.launcher.core.minecraft

import android.content.Context
import android.content.Intent
import android.content.pm.ApplicationInfo
import android.os.Build
import org.vclient.launcher.R
import org.vclient.launcher.core.auth.MsftAuthManager
import org.vclient.launcher.core.packages.InstalledPackages
import org.vclient.launcher.core.packages.PackageService
import org.vclient.launcher.core.mods.Mod
import org.vclient.launcher.core.mods.ModManager
import org.vclient.launcher.core.versions.GameVersion
import org.vclient.launcher.preloader.PreloaderInput
import org.vclient.launcher.preloader.PreloaderSignatureRulesManager
import org.vclient.launcher.settings.FeatureSettings
import org.vclient.launcher.util.LauncherStorage
import org.vclient.launcher.util.LauncherBackgroundController
import org.vclient.launcher.util.NativeBridgeHelper
import java.io.File

object MinecraftRuntimePreparer {
    data class PreparedRuntime(
        val version: GameVersion?,
        val gameManager: GamePackageManager,
        val skippedIncompatibleMods: List<String> = emptyList()
    )

    interface ProgressListener {
        fun onProgress(progress: Int, status: String, detail: String? = null)
        fun onLog(message: String)
    }

    @JvmStatic
    @JvmName("nativeSetupRuntime")
    private external fun nativeSetupRuntime(modsPath: String)

    private val noopListener = object : ProgressListener {
        override fun onProgress(progress: Int, status: String, detail: String?) = Unit
        override fun onLog(message: String) = Unit
    }

    fun prepare(
        context: Context,
        launchIntent: Intent,
        listener: ProgressListener = noopListener
    ): PreparedRuntime {
        val trace = LaunchTrace.ensure(launchIntent)
        trace.milestone("Runtime preparation started")
        listener.onProgress(4, "Checking selected version")
        val version = resolveGameVersion(launchIntent)
            ?: throw IllegalArgumentException("No Minecraft version specified")
        listener.onLog("Using ${version.directoryName} (${version.versionCode})")
        trace.mark("Minecraft version resolved", "${version.directoryName} ${version.versionCode}")

        if (FeatureSettings.getInstance().isLauncherManagedMcLoginEnabled) {
            listener.onProgress(8, context.getString(R.string.ms_login_auth_xbox_device))
            listener.onLog("Preparing Microsoft account")
            try {
                val accountState = MsftAuthManager.prepareAccountForLaunch(context.applicationContext)
                when (accountState) {
                    MsftAuthManager.LaunchAccountState.CACHED_OFFLINE -> {
                        listener.onLog(context.getString(R.string.accounts_launch_cached_offline))
                        trace.mark("Offline launch using saved Microsoft account")
                    }
                    MsftAuthManager.LaunchAccountState.SIGNED_OUT_OFFLINE -> {
                        listener.onLog(context.getString(R.string.accounts_launch_signed_out_offline))
                        trace.mark("Offline launch without online Microsoft authentication")
                    }
                    MsftAuthManager.LaunchAccountState.NO_ACCOUNT -> trace.mark("No Microsoft account selected")
                    else -> trace.mark("Microsoft credentials prepared")
                }
            } catch (error: Exception) {
                throw IllegalStateException(
                    context.getString(R.string.ms_login_failed_detail, MsftAuthManager.describeError(context, error)),
                    error
                )
            }
        }

        listener.onProgress(12, "Preparing game files")
        val gameManager = GamePackageManager.getInstance(context.applicationContext, version, trace, null)
        trace.milestone("Game files ready")
        LauncherBackgroundController.awaitShutdown()

        listener.onProgress(26, "Preparing launch")
        prepareMinecraftIntent(context, launchIntent, gameManager, version)
        trace.mark("Launch intent prepared")

        listener.onProgress(32, "Checking packages")
        checkPackageWorkspace(context, version, listener, trace)

        listener.onProgress(34, "Checking mods")
        val modManager = ModManager.getInstance()
        modManager.setCurrentVersion(version)
        orderPackageMods(context, version, modManager, listener, trace)
        trace.mark("ModManager state prepared")

        if (gameManager.shouldLoadMallocRedirect()) {
            listener.onProgress(38, "Loading native libraries", "libminecraftpe.so")
            listener.onLog("Linking Minecraft and its native dependencies")
            val libraryPath = gameManager.resolveLibraryPath("minecraftpe")
                ?: throw RuntimeException("libminecraftpe.so not found in the Minecraft library cache")
            trace.mark("Minecraft dependency graph loading started", libraryPath)
            try {
                NativeBridgeHelper.loadMinecraftRuntime(libraryPath)
            } catch (error: UnsatisfiedLinkError) {
                trace.error("Minecraft dependency graph load failed", error.message ?: "unknown error")
                throw RuntimeException("Failed to load the Minecraft runtime: ${error.message}", error)
            }
            trace.mark("Minecraft dependency graph loaded", "MallocRedirect enabled")
        }

        listener.onProgress(40, "Preparing game loader")
        listener.onLog("Loading game loader")
        trace.mark("Game loader load started")
        if (ModManager.ensurePreloaderLoaded()) {
            trace.mark("Game loader load finished")
        } else {
            trace.mark("Game loader load skipped", "preloader unavailable")
        }
        val signatureRulesFile = PreloaderSignatureRulesManager.getRulesFile(context.applicationContext)
        PreloaderInput.configureSignatureRules(signatureRulesFile, version.versionCode)
        trace.mark("Preloader signature rules configured", signatureRulesFile?.absolutePath ?: "<none>")

        listener.onLog("Loading native libraries")
        loadMinecraftLibraries(gameManager, version, listener, trace)
        PreloaderInput.prepareRuntime()
        trace.milestone("Native runtime ready")

        // Register the built-in mod AFTER the game libraries are loaded. The
        // vendored module runtime then finds libminecraftpe.so already loaded
        // and resolves its signatures immediately, instead of installing a
        // permanent dlopen hook on the process (which the in-game mod menu
        // path would otherwise hit). Must run before enableLoadedMods() in
        // MinecraftActivity.
        try {
            if (org.vclient.launcher.core.mods.builtin.BuiltInMod.ensureLoaded(context)) {
                trace.mark("Built-in mod registered")
            } else {
                trace.mark("Built-in mod registration failed")
            }
        } catch (throwable: Throwable) {
            trace.mark("Built-in mod registration skipped", throwable.message ?: "unknown error")
        }

        listener.onProgress(78, "Loading in-game features")
        listener.onLog("Loading in-game features")

        try {
            org.levimc.launcher.core.mods.inbuilt.nativemod.InbuiltModsNative.loadLibrary()
        } catch (_: Throwable) {}

        listener.onProgress(100, "Runtime ready", "Entering Minecraft")
        trace.milestone("Runtime preparation finished")
        return PreparedRuntime(version, gameManager, emptyList())
    }

    /**
     * Refuses to launch while a package operation changes the instance, and finishes or undoes an
     * operation an earlier process left interrupted, so the game loads a consistent mods folder.
     */
    private fun checkPackageWorkspace(context: Context, version: GameVersion, listener: ProgressListener, trace: LaunchTrace) {
        val workspace = PackageService.get().workspaceDir(version)
        if (!workspace.isDirectory) return
        try {
            PackageService.get().lockWorkspace(workspace).close()
        } catch (error: java.io.IOException) {
            trace.error("package workspace check failed", error.message ?: "")
            throw IllegalStateException(error.message, error)
        }
        trace.mark("package workspace ready")
    }

    /**
     * Loads every package's mods after the mods of the packages it depends on: a manual reorder in
     * the mod list may have broken the order fixed after each operation.
     */
    private fun orderPackageMods(context: Context, version: GameVersion, modManager: ModManager, listener: ProgressListener, trace: LaunchTrace) {
        val workspace = PackageService.get().workspaceDir(version)
        if (!workspace.isDirectory) return
        try {
            if (InstalledPackages.applyLoadOrder(modManager, InstalledPackages.read(workspace))) {
                listener.onLog("Moved package mods after the mods they depend on")
            }
        } catch (error: Exception) {
            trace.warning("package mod load order unchecked", PackageService.message(error))
        }
    }

    @JvmStatic
    fun resolveGameVersion(intent: Intent): GameVersion? {
        val parcelableVersion = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
            intent.getParcelableExtra(MinecraftLauncher.EXTRA_GAME_VERSION, GameVersion::class.java)
        } else {
            @Suppress("DEPRECATION")
            intent.getParcelableExtra<GameVersion>(MinecraftLauncher.EXTRA_GAME_VERSION)
        }
        if (parcelableVersion != null) {
            return parcelableVersion
        }

        val versionDir = intent.getStringExtra("MC_PATH")
        val versionCode = intent.getStringExtra("MINECRAFT_VERSION") ?: ""
        val versionDirName = intent.getStringExtra("MINECRAFT_VERSION_DIR") ?: ""
        val isInstalled = intent.getBooleanExtra("IS_INSTALLED", false)

        return if (!versionDir.isNullOrEmpty()) {
            GameVersion(
                versionDirName,
                versionCode,
                versionCode,
                File(versionDir),
                isInstalled,
                MinecraftLauncher.MC_PACKAGE_NAME,
                ""
            )
        } else if (versionCode.isNotEmpty()) {
            GameVersion(
                versionDirName,
                versionCode,
                versionCode,
                null,
                isInstalled,
                MinecraftLauncher.MC_PACKAGE_NAME,
                ""
            )
        } else {
            null
        }
    }

    private fun prepareMinecraftIntent(
        context: Context,
        launchIntent: Intent,
        gameManager: GamePackageManager,
        version: GameVersion
    ) {
        val profileId = MinecraftLauncher.getStorageProfileId(version)
        val versionIsolation = version.versionIsolation
        val filesDir = LauncherStorage.getStorageFilesRoot(context, profileId, versionIsolation, false)
        val externalFilesDir = LauncherStorage.getStorageFilesRoot(context, profileId, versionIsolation, true)
        val dataDir = LauncherStorage.getStorageDataRoot(context, profileId, versionIsolation)
        val cacheDir = LauncherStorage.getStorageCacheRoot(context, profileId, versionIsolation)

        version.versionDir?.let { launchIntent.putExtra("MC_PATH", it.absolutePath) }
        launchIntent.putExtra("IS_INSTALLED", version.isInstalled)
        launchIntent.putExtra("VERSION_ISOLATION", versionIsolation)
        launchIntent.putExtra(MinecraftLauncher.EXTRA_STORAGE_PROFILE_ID, profileId)
        launchIntent.putExtra(MinecraftLauncher.EXTRA_STORAGE_FILES_DIR, filesDir.absolutePath)
        launchIntent.putExtra(MinecraftLauncher.EXTRA_STORAGE_EXTERNAL_FILES_DIR, externalFilesDir.absolutePath)
        launchIntent.putExtra(MinecraftLauncher.EXTRA_STORAGE_DATA_DIR, dataDir.absolutePath)
        launchIntent.putExtra(MinecraftLauncher.EXTRA_STORAGE_CACHE_DIR, cacheDir.absolutePath)

        val mcInfo: ApplicationInfo = if (version.isInstalled) {
            gameManager.getPackageContext().applicationInfo
        } else {
            MinecraftLauncher(context).createFakeApplicationInfo(version, MinecraftLauncher.MC_PACKAGE_NAME)
        }
        launchIntent.putExtra("MC_SRC", mcInfo.sourceDir)
        val splitSourceDirs = mcInfo.splitSourceDirs
        if (splitSourceDirs != null) {
            launchIntent.putExtra("MC_SPLIT_SRC", arrayListOf(*splitSourceDirs))
        }
        launchIntent.putExtra("MINECRAFT_VERSION", version.versionCode)
        launchIntent.putExtra("MINECRAFT_VERSION_DIR", version.directoryName)
        launchIntent.putExtra("LAUNCH_VERTICALLY", version.launchVertically)
        launchIntent.putExtra("VERSION_ISOLATION", version.versionIsolation)
    }

    private fun loadMinecraftLibraries(
        gameManager: GamePackageManager,
        version: GameVersion,
        listener: ProgressListener,
        trace: LaunchTrace
    ) {
        listener.onProgress(46, "Loading native libraries")
        trace.mark("Minecraft library loading started")

        val initializeBundledSdk = gameManager.shouldLoadMallocRedirect()
        if (shouldLoadHttpClient(version)) {
            if (initializeBundledSdk) {
                trace.mark("Native dependency reused", "libc++_shared.so linked with Minecraft")
            } else {
                loadLibrary(gameManager, "c++_shared", 48, true, listener, trace)
            }
            loadLibrary(gameManager, "HttpClient.Android", 52, true, listener, trace)
        }

        if (initializeBundledSdk) {
            loadLibrary(gameManager, "PlayFabMultiplayer", 53, true, listener, trace)
            loadLibrary(gameManager, "maesdk", 54, true, listener, trace)
        }

        if (shouldLoadMaesdk(version)) {
            val excludeLibs = HashSet<String>()
            val excludeReasons = HashMap<String, String>()
            if (shouldLoadHttpClient(version)) {
                excludeLibs.add("c++_shared")
                excludeReasons["c++_shared"] = if (initializeBundledSdk) {
                    "linked with Minecraft dependency graph"
                } else {
                    "already loaded before the bundle"
                }
            }
            if (shouldLoadHttpClient(version)) {
                excludeLibs.add("HttpClient.Android")
                excludeReasons["HttpClient.Android"] = "already loaded before the bundle"
            }
            if (initializeBundledSdk) {
                excludeLibs.add("PlayFabMultiplayer")
                excludeLibs.add("maesdk")
                excludeReasons["PlayFabMultiplayer"] = "JNI initialized before Minecraft"
                excludeReasons["maesdk"] = "JNI initialized before Minecraft"
            }
            if (!shouldLoadPlayFab(version)) {
                excludeLibs.add("PlayFabMultiplayer")
                excludeReasons["PlayFabMultiplayer"] = "not required by this Minecraft version"
            }
            listener.onProgress(56, "Loading native libraries")
            trace.mark("Minecraft native library bundle loading started", "1.21.110+ layout")
            val failedLibraries = gameManager
                .loadAllLibraries(excludeLibs, trace, listener, 56, 74, excludeReasons)
                .filterNot { it.loaded }
            if (failedLibraries.isNotEmpty()) {
                val details = failedLibraries.joinToString(separator = "\n") { result ->
                    "${result.fileName}: ${result.detail ?: "unknown error"}"
                }
                trace.error("Native library bundle load failed", details)
                throw RuntimeException("Failed to load native libraries:\n$details")
            }
            trace.mark("Minecraft native library bundle loading finished")
        } else {
            if (!shouldLoadHttpClient(version)) {
                loadLibrary(gameManager, "c++_shared", 50, true, listener, trace)
            }
            loadLibrary(gameManager, "fmod", 56, true, listener, trace)
            loadLibrary(gameManager, "MediaDecoders_Android", 62, true, listener, trace)
            if (gameManager.shouldLoadMallocRedirect()) {
                loadLibrary(gameManager, "MallocRedirect", 66, true, listener, trace)
            }
            loadLibrary(gameManager, "minecraftpe", 70, true, listener, trace)
            loadLibrary(gameManager, "gxcore", 74, true, listener, trace)
        }
        trace.mark("Minecraft library loading finished")
    }

    private fun loadLibrary(
        gameManager: GamePackageManager,
        name: String,
        progress: Int,
        required: Boolean,
        listener: ProgressListener,
        trace: LaunchTrace
    ) {
        val fileName = toLibraryFileName(name)
        listener.onProgress(progress, "Loading native libraries", fileName)
        listener.onLog("Loading native library: $fileName")
        trace.mark("Native library load started", fileName)
        val result = gameManager.loadLibraryDetailed(name)
        if (!result.loaded && required) {
            listener.onLog("Failed to load native library: ${result.fileName}")
            trace.error(
                "Required library load failed",
                "${result.fileName} in ${result.durationMs}ms from ${result.source}" +
                    (result.detail?.let { " - $it" } ?: "")
            )
            throw RuntimeException("Failed to load ${result.fileName}: ${result.detail ?: "unknown error"}")
        }
        if (result.loaded) {
            listener.onLog("Loaded native library: ${result.fileName}")
            trace.mark(
                "Native library load finished",
                "${result.fileName} in ${result.durationMs}ms from ${result.source}" +
                    (result.detail?.let { " - $it" } ?: "")
            )
        } else {
            listener.onLog("Skipped native library: ${result.fileName}")
            trace.mark(
                "Native library load skipped",
                "${result.fileName} in ${result.durationMs}ms from ${result.source}" +
                    (result.detail?.let { " - $it" } ?: "")
            )
        }
    }

    private fun shouldLoadMaesdk(version: GameVersion): Boolean {
        val versionCode = version.versionCode
        val targetVersion = if (versionCode.contains("beta")) "1.21.110.22" else "1.21.110"
        return isVersionAtLeast(versionCode, targetVersion)
    }

    private fun shouldLoadHttpClient(version: GameVersion): Boolean {
        val versionCode = version.versionCode
        val targetVersion = if (versionCode.contains("beta")) "1.21.130.20" else "1.21.130"
        return isVersionAtLeast(versionCode, targetVersion)
    }

    private fun shouldLoadPlayFab(version: GameVersion): Boolean {
        val versionCode = version.versionCode
        val targetVersion = if (versionCode.contains("beta")) "1.21.130.20" else "1.21.130"
        return isVersionAtLeast(versionCode, targetVersion)
    }

    private fun toLibraryFileName(name: String): String {
        return if (name.startsWith("lib") && name.endsWith(".so")) name else "lib${name.removePrefix("lib").removeSuffix(".so")}.so"
    }

    private fun isVersionAtLeast(currentVersion: String, targetVersion: String): Boolean {
        return MinecraftVersion.isAtLeast(currentVersion, targetVersion)
    }
}
