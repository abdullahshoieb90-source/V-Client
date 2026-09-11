package com.vclient.app.data.repo

import android.content.Context
import android.content.Intent
import com.vclient.app.data.model.Profile
import com.vclient.app.data.store.AppStorage
import com.vclient.app.game.MinecraftActivity
import java.io.File

sealed class LaunchResult {
    /** The isolated game Activity must be started by the foreground Activity. */
    data class Direct(val intent: Intent) : LaunchResult()
    data class Failed(val message: String) : LaunchResult()
}

/**
 * Prepares a profile launch without installing the official Minecraft APK.
 *
 * A normal Android package launch cannot be isolated by adding extras to an
 * Intent: Minecraft would run in its own package/process and would ignore the
 * proposed data-root values. LeviLaunchroid instead starts an Activity owned by
 * the launcher, loads the imported runtime's native libraries, and overrides
 * the game storage accessors. V-Client follows that model here.
 */
class GameLauncher(
    private val context: Context,
    private val storage: AppStorage,
    private val apkImporter: ApkImporter,
) {

    /** True when at least one official APK has been imported into V-Client. */
    fun isGameInstalled(): Boolean = apkImporter.listInstalled().isNotEmpty()

    fun launch(profile: Profile, runtimeApk: File?): LaunchResult {
        val versionId = profile.versionId
            ?: return LaunchResult.Failed("Pin a game version to this profile first")

        val apk = runtimeApk
            ?: apkImporter.findRuntime(versionId)?.apkFile?.let(::File)
        if (apk == null || !apk.isFile) {
            return LaunchResult.Failed("Import the official APK for $versionId from the Versions tab first")
        }

        val dataRoot = storage.gameDataRoot(profile)
        val filesDir = File(dataRoot, "files").apply { mkdirs() }
        val dataDir = File(dataRoot, "data").apply { mkdirs() }
        val externalFilesDir = File(dataRoot, "external").apply { mkdirs() }
        val cacheDir = storage.cacheDir(profile).apply { mkdirs() }
        writeSandboxManifest(profile, dataRoot, apk)

        val intent = Intent(context, MinecraftActivity::class.java).apply {
            addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)
            putExtra(MinecraftActivity.EXTRA_RUNTIME_APK, apk.absolutePath)
            putExtra(MinecraftActivity.EXTRA_PROFILE_ID, profile.id)
            putExtra(MinecraftActivity.EXTRA_FILES_DIR, filesDir.absolutePath)
            putExtra(MinecraftActivity.EXTRA_DATA_DIR, dataDir.absolutePath)
            putExtra(MinecraftActivity.EXTRA_CACHE_DIR, cacheDir.absolutePath)
            putExtra(MinecraftActivity.EXTRA_EXTERNAL_FILES_DIR, externalFilesDir.absolutePath)
            putExtra(MinecraftActivity.EXTRA_PROFILE_NAME, profile.name)
            putExtra(MinecraftActivity.EXTRA_VERSION_ID, versionId)
        }
        return LaunchResult.Direct(intent)
    }

    private fun writeSandboxManifest(profile: Profile, dataRoot: File, apk: File) {
        File(dataRoot, "vclient-sandbox.json").writeText(
            """
            {
              "profileId": "${profile.id}",
              "profileName": "${profile.name.replace("\"", "'")}",
              "versionId": "${profile.versionId ?: ""}",
              "runtimeApk": "${apk.absolutePath.replace("\"", "'")}",
              "dataRoot": "${dataRoot.absolutePath}",
              "mode": "direct-runtime",
              "created": ${System.currentTimeMillis()}
            }
            """.trimIndent(),
        )
    }
}
