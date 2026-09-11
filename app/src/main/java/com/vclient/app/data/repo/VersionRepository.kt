package com.vclient.app.data.repo

import com.vclient.app.data.model.VersionMeta
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.withContext
import org.json.JSONObject
import java.net.HttpURLConnection
import java.net.URL

/**
 * Reads the official Minecraft Bedrock version manifest published by Mojang.
 * This is the list of versions V-Client can install into isolated runtimes.
 */
class VersionRepository {

    private var cached: List<VersionMeta>? = null

    suspend fun fetchManifest(): Result<List<VersionMeta>> = withContext(Dispatchers.IO) {
        cached?.let { return@withContext Result.success(it) }
        // Official Mojang Bedrock manifest first, community mirror as fallback.
        val result = fetchFrom(MOJANG_MANIFEST_URL).recoverCatching { fetchFrom(MANIFEST_URL).getOrThrow() }
        result.onSuccess { cached = it }
        result
    }

    private fun fetchFrom(url: String): Result<List<VersionMeta>> = runCatching {
        val conn = URL(url).openConnection() as HttpURLConnection
        conn.connectTimeout = 10_000
        conn.readTimeout = 15_000
        conn.setRequestProperty("User-Agent", "V-Client/0.1")
        val body = conn.inputStream.bufferedReader().use { it.readText() }
        val json = JSONObject(body)
        val arr = json.getJSONArray("versions")
        (0 until arr.length()).mapNotNull { i ->
            val o = arr.getJSONObject(i)
            runCatching {
                VersionMeta(
                    id = o.getString("id"),
                    name = o.getString("name"),
                    type = o.optString("type", "release"),
                    releaseTime = o.optString("releaseTime", ""),
                    url = o.getString("url"),
                )
            }.getOrNull()
        }
    }

    /** Fetches the per-version detail JSON (download entry points, etc.). */
    suspend fun fetchVersionDetail(meta: VersionMeta): Result<JSONObject> =
        withContext(Dispatchers.IO) {
            runCatching {
                val conn = URL(meta.url).openConnection() as HttpURLConnection
                conn.connectTimeout = 10_000
                conn.readTimeout = 15_000
                val body = conn.inputStream.bufferedReader().use { it.readText() }
                JSONObject(body)
            }
        }

    companion object {
        const val MANIFEST_URL =
            "https://raw.githubusercontent.com/minecraft-linux/mcpelauncher-manifest/master/manifest.json"
        const val MOJANG_MANIFEST_URL =
            "https://piston-meta.mojang.com/mcpe/versionManifest.json"
    }
}
