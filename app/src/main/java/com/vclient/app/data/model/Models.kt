package com.vclient.app.data.model

/**
 * A sandboxed game installation. Every profile owns its own directory tree
 * under the app's files dir: worlds, settings, packs and caches are fully
 * isolated between profiles (LeviLaunchroid-style version isolation).
 */
data class Profile(
    val id: String,
    val name: String,
    val versionId: String?,
    val createdAt: Long,
    val launchMethod: LaunchMethod = LaunchMethod.SYSTEM_APP,
    val runtimeLabel: String? = null,
)

enum class LaunchMethod(val title: String, val subtitle: String) {
    SYSTEM_APP("System app", "Launch installed Minecraft inside the profile sandbox"),
    APK_INSTALL("APK install", "Side-load the official APK per profile"),
}

/** Entry of Mojang's official Bedrock version manifest. */
data class VersionMeta(
    val id: String,
    val name: String,
    val type: String, // release | beta
    val releaseTime: String,
    val url: String,
)

enum class InstallState { NOT_INSTALLED, INSTALLING, READY, ERROR }

data class InstalledRuntime(
    val versionId: String,
    val apkFile: String,
    val nativeLib: String?, // host directory for extracted native libs (or null)
    val sizeBytes: Long,
)

data class AddonPack(
    val id: String,
    val name: String,
    val description: String,
    val kind: PackKind,
    val enabled: Boolean,
    val sizeBytes: Long,
)

enum class PackKind(val label: String) {
    RESOURCE("Resource"),
    BEHAVIOR("Behavior"),
    SKINS("Skins"),
    UNKNOWN("Pack"),
}
