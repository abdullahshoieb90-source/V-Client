package com.vclient.app.data.repo

import android.content.Context
import android.net.Uri
import com.vclient.app.data.model.InstalledRuntime
import com.vclient.app.data.store.AppStorage
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.withContext
import org.json.JSONObject
import java.io.File
import java.io.FileInputStream
import java.util.zip.ZipFile

/**
 * Imports an official Minecraft Bedrock APK into a per-version isolated
 * runtime directory and extracts its native libraries, mirroring the
 * "APK import & installation-free launching" model of LeviLaunchroid.
 */
class ApkImporter(
    private val context: Context,
    private val storage: AppStorage,
) {

    suspend fun import(
        uri: Uri,
        versionId: String,
        onProgress: (Float) -> Unit,
    ): Result<InstalledRuntime> = withContext(Dispatchers.IO) {
        runCatching {
            val runtimeDir = storage.runtimeDir(versionId)
            val apkFile = File(runtimeDir, "base.apk")

            onProgress(0.05f)
            context.contentResolver.openInputStream(uri)?.use { input ->
                apkFile.outputStream().use { out -> input.copyTo(out) }
            } ?: error("Could not read the selected APK")
            onProgress(0.55f)

            // Extract native libraries for the in-process runtime loader.
            val libDir = File(runtimeDir, "lib")
            libDir.deleteRecursively()
            var nativeLib: String? = null

            ZipFile(apkFile).use { zip ->
                val libEntries = zip.entries().asSequence()
                    .filter { it.name.startsWith("lib/") && !it.isDirectory }
                    .toList()
                val total = libEntries.size.coerceAtLeast(1)
                val runtimeRoot = runtimeDir.canonicalFile
                libEntries.forEachIndexed { index, entry ->
                    val target = File(runtimeDir, entry.name)
                    // APKs are ZIP files. Do not allow a malformed archive to
                    // write outside the per-version runtime directory.
                    require(target.canonicalPath.startsWith("${runtimeRoot.path}${File.separator}")) {
                        "Unsafe APK entry: ${entry.name}"
                    }
                    target.parentFile?.mkdirs()
                    zip.getInputStream(entry).use { src ->
                        target.outputStream().use { dst -> src.copyTo(dst) }
                    }
                    onProgress(0.55f + 0.4f * ((index + 1) / total.toFloat()))
                }
                // Prefer the device-native ABI, and require the Bedrock engine
                // image rather than accepting an arbitrary APK with any .so.
                val abis = listOf("arm64-v8a", "armeabi-v7a", "x86_64", "x86")
                nativeLib = abis.firstOrNull { abi ->
                    File(libDir, abi).resolve("libminecraftpe.so").isFile
                }?.let { File(libDir, it).absolutePath }
                require(nativeLib != null) {
                    "The selected APK is not a compatible Minecraft Bedrock runtime"
                }
            }

            // Persist runtime metadata next to the extracted files.
            val runtime = InstalledRuntime(
                versionId = versionId,
                apkFile = apkFile.absolutePath,
                nativeLib = nativeLib,
                sizeBytes = storage.directorySize(runtimeDir),
            )
            File(runtimeDir, "runtime.json").writeText(
                JSONObject()
                    .put("versionId", runtime.versionId)
                    .put("apkFile", runtime.apkFile)
                    .put("nativeLib", runtime.nativeLib ?: JSONObject.NULL)
                    .put("sizeBytes", runtime.sizeBytes)
                    .put("importedAt", System.currentTimeMillis())
                    .toString(2),
            )
            onProgress(1f)
            runtime
        }
    }

    fun findRuntime(versionId: String): InstalledRuntime? {
        val meta = File(storage.runtimeDir(versionId), "runtime.json")
        if (!meta.exists()) return null
        return runCatching {
            val o = JSONObject(meta.readText())
            val apk = File(o.getString("apkFile"))
            if (!apk.exists()) return@runCatching null
            InstalledRuntime(
                versionId = o.getString("versionId"),
                apkFile = o.getString("apkFile"),
                nativeLib = o.optString("nativeLib").takeIf { it.isNotBlank() && it != "null" },
                sizeBytes = o.optLong("sizeBytes", 0L),
            )
        }.getOrNull()
    }

    fun listInstalled(): List<InstalledRuntime> =
        storage.runtimesDir().listFiles().orEmpty()
            .mapNotNull { dir -> findRuntime(dir.name) }
            .sortedByDescending { it.versionId }

    fun remove(versionId: String) = storage.deleteRuntime(versionId)

    /** Reads the ELF e_machine of the first .so to double-check the ABI. */
    fun nativeArchOf(soFile: File): String? = runCatching {
        FileInputStream(soFile).use { fis ->
            val header = ByteArray(20)
            if (fis.read(header) < 20) return@runCatching null
            if (header[0] != 0x7f.toByte() || header[1] != 'E'.code.toByte()) return@runCatching null
            when (header[18].toInt() and 0xFF or ((header[19].toInt() and 0xFF) shl 8)) {
                183 -> "arm64-v8a"
                40 -> "armeabi-v7a"
                62 -> "x86_64"
                3 -> "x86"
                else -> null
            }
        }
    }.getOrNull()
}
