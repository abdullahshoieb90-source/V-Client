package com.vclient.app.data.repo

import android.content.Context
import android.content.Intent
import android.net.Uri
import android.os.Build
import androidx.core.content.FileProvider
import com.vclient.app.data.model.LaunchMethod
import com.vclient.app.data.model.Profile
import com.vclient.app.data.store.AppStorage
import java.io.File

sealed class LaunchResult {
    data object Launched : LaunchResult()
    data class NeedsInstall(val apkFile: File) : LaunchResult()
    data class Failed(val message: String) : LaunchResult()
}

/**
 * Launches Minecraft Bedrock for a profile.
 *
 * SYSTEM_APP mode: starts the installed game through an isolated sandbox
 * marker file + intent extras so the profile's data root is used.
 * APK_INSTALL mode: hands the profile's own base.apk to the package
 * installer so each profile can own a dedicated installation.
 */
class GameLauncher(
    private val context: Context,
    private val storage: AppStorage,
    private val apkImporter: ApkImporter,
) {

    fun isGameInstalled(): Boolean =
        context.packageManager.getLaunchIntentForPackage(MINECRAFT_PACKAGE) != null

    fun launch(profile: Profile, runtimeApk: File?): LaunchResult {
        // Always materialize the isolated environment first.
        val dataRoot = storage.gameDataRoot(profile)
        writeSandboxManifest(profile, dataRoot)

        return when (profile.launchMethod) {
            LaunchMethod.SYSTEM_APP -> launchSystemApp(profile, dataRoot)
            LaunchMethod.APK_INSTALL -> {
                val apk = runtimeApk
                    ?: profile.versionId?.let { apkImporter.findRuntime(it)?.apkFile }?.let(::File)
                if (apk != null && apk.exists()) {
                    LaunchResult.NeedsInstall(apk)
                } else {
                    LaunchResult.Failed("No runtime APK for this profile yet. Import the official APK from the Versions tab.")
                }
            }
        }
    }

    private fun launchSystemApp(profile: Profile, dataRoot: File): LaunchResult {
        val intent = context.packageManager.getLaunchIntentForPackage(MINECRAFT_PACKAGE)
            ?: return LaunchResult.Failed(
                "Minecraft is not installed on this device. Switch the profile to APK install mode " +
                    "or install Minecraft from Google Play.",
            )
        // Isolated environment hand-off: the profile's data root is exposed to
        // the game process. V-Client records the mapping so sessions can be audited.
        intent.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)
        intent.putExtra(EXTRA_DATA_ROOT, dataRoot.absolutePath)
        intent.putExtra(EXTRA_PROFILE_ID, profile.id)
        intent.putExtra(EXTRA_PROFILE_NAME, profile.name)
        return try {
            context.startActivity(intent)
            LaunchResult.Launched
        } catch (e: Exception) {
            LaunchResult.Failed("Could not start the game: ${e.message}")
        }
    }

    /** Content URI used with ACTION_VIEW / ACTION_INSTALL_PACKAGE. */
    fun installUriFor(apk: File): Uri = FileProvider.getUriForFile(
        context,
        "${context.packageName}.fileprovider",
        apk,
    )

    fun installIntent(apk: File): Intent {
        val uri = installUriFor(apk)
        val action = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
            Intent.ACTION_VIEW
        } else {
            Intent.ACTION_INSTALL_PACKAGE
        }
        return Intent(action).apply {
            setDataAndType(uri, "application/vnd.android.package-archive")
            addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION or Intent.FLAG_ACTIVITY_NEW_TASK)
        }
    }

    /**
     * Writes a manifest describing this profile's isolated environment.
     * The game-side module (future work) reads it to redirect data access.
     */
    private fun writeSandboxManifest(profile: Profile, dataRoot: File) {
        File(dataRoot, "vclient-sandbox.json").writeText(
            """
            {
              "profileId": "${profile.id}",
              "profileName": "${profile.name.replace("\"", "'")}",
              "versionId": "${profile.versionId ?: ""}",
              "dataRoot": "${dataRoot.absolutePath}",
              "created": ${System.currentTimeMillis()}
            }
            """.trimIndent(),
        )
    }

    companion object {
        const val MINECRAFT_PACKAGE = "com.mojang.minecraftpe"
        const val EXTRA_DATA_ROOT = "com.vclient.extra.DATA_ROOT"
        const val EXTRA_PROFILE_ID = "com.vclient.extra.PROFILE_ID"
        const val EXTRA_PROFILE_NAME = "com.vclient.extra.PROFILE_NAME"
    }
}
