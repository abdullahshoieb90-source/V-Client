package com.vclient.app.data.store

import android.content.Context
import com.vclient.app.data.model.Profile
import java.io.File

/**
 * Central layout of everything V-Client keeps on disk.
 *
 * ```
 * <filesDir>/
 *   profiles.json                 profile registry
 *   profiles/<profileId>/
 *     profile.json                profile metadata
 *     settings.json               per-profile game settings (isolated)
 *     games/<versionId>/          isolated world / options / cache data
 *     resource_packs/             active resource packs
 *     behavior_packs/             active behavior packs
 *     skins/
 *     cache/                      clearable per-profile cache
 *   runtimes/<versionId>/         extracted per-profile game runtimes
 *     base.apk
 *     lib/<abi>/                  native libraries extracted from the APK
 *   downloads/                    transient downloads
 * ```
 */
class AppStorage(private val context: Context) {

    val rootDir: File = File(context.filesDir, "vclient").apply { mkdirs() }

    val profilesJson: File get() = File(rootDir, "profiles.json")

    fun profileDir(profile: Profile): File = profileDir(profile.id)

    fun profileDir(profileId: String): File =
        File(rootDir, "profiles/$profileId").apply { mkdirs() }

    fun profileMetaFile(profileId: String): File =
        File(profileDir(profileId), "profile.json")

    /** The isolated game-data root passed to the game at launch time. */
    fun gameDataRoot(profile: Profile): File =
        File(profileDir(profile.id), "games/${profile.versionId ?: "default"}").apply { mkdirs() }

    fun resourcePacksDir(profile: Profile): File =
        File(profileDir(profile.id), "resource_packs").apply { mkdirs() }

    fun behaviorPacksDir(profile: Profile): File =
        File(profileDir(profile.id), "behavior_packs").apply { mkdirs() }

    fun skinsDir(profile: Profile): File =
        File(profileDir(profile.id), "skins").apply { mkdirs() }

    fun cacheDir(profile: Profile): File =
        File(profileDir(profile.id), "cache").apply { mkdirs() }

    fun runtimesDir(): File = File(rootDir, "runtimes").apply { mkdirs() }

    fun runtimeDir(versionId: String): File =
        File(runtimesDir(), versionId).apply { mkdirs() }

    fun downloadsDir(): File = File(rootDir, "downloads").apply { mkdirs() }

    fun clearCache(profile: Profile) {
        cacheDir(profile).deleteRecursively()
    }

    fun deleteProfile(profile: Profile) {
        profileDir(profile.id).deleteRecursively()
    }

    fun deleteRuntime(versionId: String) {
        runtimeDir(versionId).deleteRecursively()
    }

    fun directorySize(dir: File): Long {
        var total = 0L
        dir.walkBottomUp().forEach { f -> if (f.isFile) total += f.length() }
        return total
    }
}
