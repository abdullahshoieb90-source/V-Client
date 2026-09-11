package com.vclient.app.ui.viewmodel

import android.content.Context
import android.content.Intent
import android.net.Uri
import androidx.lifecycle.ViewModel
import androidx.lifecycle.viewModelScope
import com.vclient.app.ServiceLocator
import com.vclient.app.data.model.AddonPack
import com.vclient.app.data.model.InstallState
import com.vclient.app.data.model.LaunchMethod
import com.vclient.app.data.model.Profile
import com.vclient.app.data.model.VersionMeta
import com.vclient.app.data.repo.LaunchResult
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.flow.update
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale

data class InstallProgress(
    val versionName: String,
    val stage: String,
    val progress: Float,
)

data class MainUiState(
    val profiles: List<Profile> = emptyList(),
    val selectedProfileId: String? = null,
    val versions: List<VersionMeta> = emptyList(),
    val versionsLoading: Boolean = false,
    val versionsError: String? = null,
    val installStates: Map<String, InstallState> = emptyMap(),
    val addons: List<AddonPack> = emptyList(),
    val logs: List<String> = emptyList(),
    val installProgress: InstallProgress? = null,
    val gameInstalled: Boolean = false,
    val toast: String? = null,
) {
    val selectedProfile: Profile? get() = profiles.firstOrNull { it.id == selectedProfileId }

    val versionsByType: Map<String, List<VersionMeta>>
        get() = versions.groupBy { if (it.type == "release") "Stable" else "Beta" }
}

class MainViewModel : ViewModel() {

    private val storage = ServiceLocator.storage
    private val profileRepo = ServiceLocator.profileRepository
    private val versionRepo = ServiceLocator.versionRepository
    private val apkImporter = ServiceLocator.apkImporter
    private val addonManager = ServiceLocator.addonManager
    private val launcher = ServiceLocator.gameLauncher

    private val _state = MutableStateFlow(MainUiState())
    val state: StateFlow<MainUiState> = _state.asStateFlow()

    private val dateFormat = SimpleDateFormat("yyyy-MM-dd HH:mm", Locale.US)

    init {
        loadProfiles()
        refreshGameInstalled()
        loadVersions()
    }

    // ────────────────────────── Profiles ──────────────────────────

    private fun loadProfiles() {
        val profiles = profileRepo.load()
        _state.update {
            it.copy(
                profiles = profiles,
                selectedProfileId = it.selectedProfileId
                    ?.takeIf { id -> profiles.any { p -> p.id == id } }
                    ?: profiles.firstOrNull()?.id,
            )
        }
        state.value.selectedProfile?.let { loadAddonsFor(it) }
    }

    fun createProfile(name: String) {
        val version = state.value.selectedProfile?.versionId
        val profile = profileRepo.create(name, version)
        log("Created profile '${profile.name}' with isolated data root")
        loadProfiles()
        _state.update { it.copy(selectedProfileId = profile.id) }
    }

    fun selectProfile(id: String) {
        _state.update { it.copy(selectedProfileId = id) }
        state.value.selectedProfile?.let { loadAddonsFor(it) }
        log("Switched sandbox → '${state.value.selectedProfile?.name}'")
    }

    fun deleteProfile(id: String) {
        val name = state.value.profiles.firstOrNull { it.id == id }?.name
        profileRepo.delete(id)
        log("Deleted profile '$name' and wiped its isolated data")
        loadProfiles()
    }

    fun renameProfile(id: String, name: String) {
        val profile = state.value.profiles.firstOrNull { it.id == id } ?: return
        profileRepo.update(profile.copy(name = name))
        loadProfiles()
    }

    fun setProfileVersion(versionId: String) {
        val profile = state.value.selectedProfile ?: return
        profileRepo.update(profile.copy(versionId = versionId))
        log("Profile '${profile.name}' pinned to version $versionId")
        loadProfiles()
    }

    fun setLaunchMethod(method: LaunchMethod) {
        val profile = state.value.selectedProfile ?: return
        profileRepo.update(profile.copy(launchMethod = method))
        log("Profile '${profile.name}' → launch via ${method.title}")
        loadProfiles()
    }

    // ────────────────────────── Versions ──────────────────────────

    fun loadVersions() {
        viewModelScope.launch {
            _state.update { it.copy(versionsLoading = true, versionsError = null) }
            versionRepo.fetchManifest()
                .onSuccess { list ->
                    val installed = apkImporter.listInstalled().map { it.versionId }.toSet()
                    _state.update {
                        it.copy(
                            versions = list,
                            versionsLoading = false,
                            installStates = it.installStates + list.associate { v ->
                                v.id to if (v.id in installed) InstallState.READY else InstallState.NOT_INSTALLED
                            },
                        )
                    }
                    log("Loaded ${list.size} Bedrock versions from the official manifest")
                }
                .onFailure { e ->
                    _state.update {
                        it.copy(versionsLoading = false, versionsError = e.message ?: "Network error")
                    }
                }
        }
    }

    fun installVersion(meta: VersionMeta, apkUri: Uri) {
        val scope = viewModelScope
        scope.launch {
            _state.update {
                it.copy(
                    installStates = it.installStates + (meta.id to InstallState.INSTALLING),
                    installProgress = InstallProgress(meta.name, "Copying APK…", 0.02f),
                )
            }
            log("Importing runtime for ${meta.name}…")
            apkImporter.import(apkUri, meta.id) { progress ->
                _state.update {
                    val stage = when {
                        progress < 0.55f -> "Copying APK…"
                        progress < 0.98f -> "Extracting native libraries…"
                        else -> "Finalizing sandbox…"
                    }
                    it.copy(installProgress = InstallProgress(meta.name, stage, progress))
                }
            }.onSuccess { runtime ->
                _state.update {
                    it.copy(
                        installStates = it.installStates + (meta.id to InstallState.READY),
                        installProgress = null,
                    )
                }
                val mb = runtime.sizeBytes / (1024 * 1024)
                log("Runtime ${meta.name} installed ($mb MB, isolated)")
                // Pin the selected profile to this version automatically.
                state.value.selectedProfile?.let { p ->
                    profileRepo.update(p.copy(versionId = meta.id))
                    loadProfiles()
                }
            }.onFailure { e ->
                _state.update {
                    it.copy(
                        installStates = it.installStates + (meta.id to InstallState.ERROR),
                        installProgress = null,
                        toast = "Import failed: ${e.message}",
                    )
                }
                log("Runtime import failed: ${e.message}")
            }
        }
    }

    fun removeRuntime(versionId: String) {
        apkImporter.remove(versionId)
        _state.update {
            it.copy(installStates = it.installStates + (versionId to InstallState.NOT_INSTALLED))
        }
        log("Removed runtime $versionId")
    }

    // ────────────────────────── Add-ons ──────────────────────────

    private fun loadAddonsFor(profile: Profile) {
        viewModelScope.launch {
            val packs = addonManager.scan(profile)
            _state.update { it.copy(addons = packs) }
        }
    }

    fun importAddon(uri: Uri) {
        val profile = state.value.selectedProfile ?: return
        viewModelScope.launch {
            addonManager.import(profile, uri)
                .onSuccess { log("Add-on imported into '${profile.name}' sandbox") }
                .onFailure { e -> _state.update { s -> s.copy(toast = "Import failed: ${e.message}") } }
            loadAddonsFor(profile)
        }
    }

    fun toggleAddon(pack: AddonPack, enabled: Boolean) {
        val profile = state.value.selectedProfile ?: return
        viewModelScope.launch {
            addonManager.setEnabled(pack, enabled)
            loadAddonsFor(profile)
        }
    }

    fun deleteAddon(pack: AddonPack) {
        val profile = state.value.selectedProfile ?: return
        viewModelScope.launch {
            addonManager.delete(pack)
            loadAddonsFor(profile)
        }
    }

    // ────────────────────────── Launch ──────────────────────────

    fun play(context: Context, onActivityResult: (Intent) -> Unit) {
        val profile = state.value.selectedProfile
        if (profile == null) {
            _state.update { it.copy(toast = "Create a profile first") }
            return
        }
        log("Launching '${profile.name}' (${profile.versionId ?: "no version pinned"})…")

        when (val result = launcher.launch(profile, null)) {
            LaunchResult.Launched -> log("Game started inside profile sandbox ✓")
            is LaunchResult.NeedsInstall -> {
                log("Installing profile runtime…")
                onActivityResult(launcher.installIntent(result.apkFile))
            }
            is LaunchResult.Failed -> {
                log("Launch failed: ${result.message}")
                _state.update { it.copy(toast = result.message) }
            }
        }
    }

    fun refreshGameInstalled() {
        _state.update { it.copy(gameInstalled = launcher.isGameInstalled()) }
    }

    // ────────────────────────── Misc ──────────────────────────

    fun log(message: String) {
        val line = "[${dateFormat.format(Date())}] $message"
        _state.update { it.copy(logs = (it.logs + line).takeLast(200)) }
    }

    fun clearCache() {
        val profile = state.value.selectedProfile ?: return
        storage.clearCache(profile)
        log("Cleared cache for '${profile.name}'")
    }

    fun consumeToast() = _state.update { it.copy(toast = null) }

    fun profileStorageLabel(profile: Profile): String {
        val bytes = storage.directorySize(storage.profileDir(profile))
        return humanSize(bytes)
    }

    fun humanSize(bytes: Long): String = when {
        bytes >= 1024 * 1024 * 1024 -> String.format(Locale.US, "%.1f GB", bytes / 1073741824f)
        bytes >= 1024 * 1024 -> String.format(Locale.US, "%.1f MB", bytes / 1048576f)
        bytes >= 1024 -> String.format(Locale.US, "%.0f KB", bytes / 1024f)
        else -> "$bytes B"
    }

    suspend fun storageSnapshot(): String = withContext(Dispatchers.IO) {
        storage.rootDir.absolutePath
    }
}
