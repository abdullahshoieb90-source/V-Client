package com.vclient.app.data.repo

import android.content.Context
import android.net.Uri
import com.vclient.app.data.model.AddonPack
import com.vclient.app.data.model.PackKind
import com.vclient.app.data.model.Profile
import com.vclient.app.data.store.AppStorage
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.withContext
import org.json.JSONObject
import java.io.File
import java.util.zip.ZipFile

/**
 * Imports and manages add-ons (.mcpack / .mcaddon / .zip) inside a profile.
 * Packs land in the profile's own pack folders, keeping every profile isolated.
 */
class AddonManager(
    private val context: Context,
    private val storage: AppStorage,
) {

    suspend fun import(profile: Profile, uri: Uri): Result<Int> = withContext(Dispatchers.IO) {
        runCatching {
            val displayName = uri.lastPathSegment?.substringAfterLast('/') ?: "addon"
            val isZipLike = displayName.endsWith(".mcpack") ||
                displayName.endsWith(".mcaddon") ||
                displayName.endsWith(".zip")

            if (isZipLike) {
                importArchive(profile, uri)
            } else {
                // Raw copy into resource packs by default.
                val target = File(storage.resourcePacksDir(profile), displayName)
                context.contentResolver.openInputStream(uri)?.use { input ->
                    target.outputStream().use { out -> input.copyTo(out) }
                } ?: error("Could not read file")
                1
            }
        }
    }

    private fun importArchive(profile: Profile, uri: Uri): Int {
        val temp = File(storage.cacheDir(profile), "import-${System.currentTimeMillis()}.zip")
        context.contentResolver.openInputStream(uri)?.use { input ->
            temp.outputStream().use { out -> input.copyTo(out) }
        } ?: error("Could not read file")

        var imported = 0
        ZipFile(temp).use { zip ->
            // Decide pack kind from manifest.json if present.
            val manifestEntry = zip.entries().asSequence()
                .firstOrNull { it.name.endsWith("manifest.json") }
            val kind = manifestEntry?.let {
                runCatching {
                    val json = JSONObject(zip.getInputStream(it).bufferedReader().readText())
                    when (json.optJSONArray("modules")?.optJSONObject(0)?.optString("type")) {
                        "resources" -> PackKind.RESOURCE
                        "data" -> PackKind.BEHAVIOR
                        "skin_pack" -> PackKind.SKINS
                        else -> PackKind.UNKNOWN
                    }
                }.getOrDefault(PackKind.UNKNOWN)
            } ?: PackKind.UNKNOWN

            val destRoot = when (kind) {
                PackKind.BEHAVIOR -> storage.behaviorPacksDir(profile)
                PackKind.SKINS -> storage.skinsDir(profile)
                else -> storage.resourcePacksDir(profile)
            }
            val packDir = File(destRoot, "pack-${System.currentTimeMillis()}")
            packDir.mkdirs()

            zip.entries().asSequence().filterNot { it.isDirectory }.forEach { entry ->
                val safe = entry.name.replace("..", "")
                val target = File(packDir, safe)
                if (target.canonicalPath.startsWith(packDir.canonicalPath)) {
                    target.parentFile?.mkdirs()
                    zip.getInputStream(entry).use { src ->
                        target.outputStream().use { dst -> src.copyTo(dst) }
                    }
                }
            }
            imported++
        }
        temp.delete()
        return imported
    }

    suspend fun scan(profile: Profile): List<AddonPack> = withContext(Dispatchers.IO) {
        val result = mutableListOf<AddonPack>()
        result += scanDir(storage.resourcePacksDir(profile), PackKind.RESOURCE)
        result += scanDir(storage.behaviorPacksDir(profile), PackKind.BEHAVIOR)
        result += scanDir(storage.skinsDir(profile), PackKind.SKINS)
        result.sortedBy { it.name.lowercase() }
    }

    private fun scanDir(dir: File, kind: PackKind): List<AddonPack> {
        if (!dir.exists()) return emptyList()
        return dir.listFiles().orEmpty().mapNotNull { entry ->
            val enabled = !entry.name.startsWith(DISABLED_PREFIX)
            val manifest = entry.walkTopDown().firstOrNull { it.name == "manifest.json" }
            val meta = manifest?.let {
                runCatching {
                    val json = JSONObject(it.readText())
                    val header = json.optJSONObject("header")
                    (header?.optString("name") ?: entry.name) to
                        (header?.optString("description") ?: "")
                }.getOrNull()
            }
            AddonPack(
                id = entry.absolutePath,
                name = meta?.first ?: entry.name.removePrefix(DISABLED_PREFIX),
                description = meta?.second ?: "",
                kind = kind,
                enabled = enabled,
                sizeBytes = storage.directorySize(entry),
            )
        }
    }

    /** Enable/disable by renaming with a prefix — survives restarts, no data loss. */
    suspend fun setEnabled(pack: AddonPack, enabled: Boolean) = withContext(Dispatchers.IO) {
        val file = File(pack.id)
        val parent = file.parentFile ?: return@withContext
        val baseName = file.name.removePrefix(DISABLED_PREFIX)
        val target = if (enabled) {
            File(parent, baseName)
        } else {
            File(parent, DISABLED_PREFIX + baseName)
        }
        if (file != target) file.renameTo(target)
    }

    suspend fun delete(pack: AddonPack) = withContext(Dispatchers.IO) {
        File(pack.id).deleteRecursively()
    }

    companion object {
        const val DISABLED_PREFIX = ".disabled-"
    }
}
