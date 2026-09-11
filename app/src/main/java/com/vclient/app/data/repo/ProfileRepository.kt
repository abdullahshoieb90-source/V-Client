package com.vclient.app.data.repo

import com.vclient.app.data.model.LaunchMethod
import com.vclient.app.data.model.Profile
import com.vclient.app.data.store.AppStorage
import org.json.JSONArray
import org.json.JSONObject
import java.util.UUID

/**
 * Persists the profile registry. Each profile is a fully isolated sandbox:
 * its worlds, settings and packs never mix with other profiles.
 */
class ProfileRepository(private val storage: AppStorage) {

    fun load(): List<Profile> {
        val file = storage.profilesJson
        if (!file.exists()) return emptyList()
        return runCatching {
            val arr = JSONArray(file.readText())
            (0 until arr.length()).map { i ->
                val o = arr.getJSONObject(i)
                Profile(
                    id = o.getString("id"),
                    name = o.getString("name"),
                    versionId = o.optString("versionId").takeIf { it.isNotBlank() },
                    createdAt = o.optLong("createdAt", 0L),
                    launchMethod = runCatching {
                        LaunchMethod.valueOf(o.optString("launchMethod", LaunchMethod.SYSTEM_APP.name))
                    }.getOrDefault(LaunchMethod.SYSTEM_APP),
                    runtimeLabel = o.optString("runtimeLabel").takeIf { it.isNotBlank() },
                )
            }
        }.getOrDefault(emptyList())
    }

    fun save(profiles: List<Profile>) {
        val arr = JSONArray()
        profiles.forEach { p ->
            arr.put(
                JSONObject()
                    .put("id", p.id)
                    .put("name", p.name)
                    .put("versionId", p.versionId ?: "")
                    .put("createdAt", p.createdAt)
                    .put("launchMethod", p.launchMethod.name)
                    .put("runtimeLabel", p.runtimeLabel ?: ""),
            )
            // Touch the isolated tree so it exists as soon as the profile is created.
            storage.profileMetaFile(p.id).let { meta ->
                if (!meta.exists()) {
                    meta.writeText(
                        JSONObject()
                            .put("id", p.id)
                            .put("name", p.name)
                            .put("createdAt", p.createdAt)
                            .toString(2),
                    )
                }
            }
            storage.gameDataRoot(p)
            storage.resourcePacksDir(p)
            storage.behaviorPacksDir(p)
            storage.skinsDir(p)
        }
        storage.profilesJson.writeText(arr.toString(2))
    }

    fun create(name: String, versionId: String?): Profile {
        val profile = Profile(
            id = UUID.randomUUID().toString().take(8),
            name = name.ifBlank { "Profile" },
            versionId = versionId,
            createdAt = System.currentTimeMillis(),
        )
        save(load() + profile)
        return profile
    }

    fun update(profile: Profile): Profile {
        save(load().map { if (it.id == profile.id) profile else it })
        return profile
    }

    fun delete(profileId: String) {
        val profiles = load()
        profiles.firstOrNull { it.id == profileId }?.let { storage.deleteProfile(it) }
        save(profiles.filterNot { it.id == profileId })
    }
}
