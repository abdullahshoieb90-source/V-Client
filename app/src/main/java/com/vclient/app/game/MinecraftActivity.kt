package com.vclient.app.game

import android.content.res.AssetManager
import android.os.Bundle
import android.util.Log
import android.widget.Toast
import com.mojang.minecraftpe.MainActivity
import java.io.File

/**
 * The game-side Activity used for an imported runtime.
 *
 * It is deliberately an Activity in the V-Client APK rather than an Activity
 * launched from com.mojang.minecraftpe. That keeps the game in this process,
 * where the imported native libraries and profile-specific storage can be
 * selected before Bedrock starts.
 */
class MinecraftActivity : MainActivity() {
    private var gameAssets: AssetManager? = null

    override fun onCreate(savedInstanceState: Bundle?) {
        val runtimeApk = intent.getStringExtra(EXTRA_RUNTIME_APK)
            ?.let(::File)
            ?: error("No imported runtime was supplied")

        try {
            val prepared = GameRuntimeLoader.prepare(this, runtimeApk)
            gameAssets = prepared.assets
            ensureStorageDirectories()
        } catch (error: Throwable) {
            Log.e(TAG, "Unable to prepare imported Bedrock runtime", error)
            Toast.makeText(
                this,
                "Runtime could not be loaded: ${error.message ?: "native library error"}",
                Toast.LENGTH_LONG,
            ).show()
            finish()
            return
        }
        super.onCreate(savedInstanceState)
    }

    override fun getAssets(): AssetManager = gameAssets ?: super.getAssets()

    override fun getFilesDir(): File = storageDirectory(EXTRA_FILES_DIR, super.getFilesDir())

    override fun getDataDir(): File = storageDirectory(EXTRA_DATA_DIR, super.getDataDir())

    override fun getCacheDir(): File = storageDirectory(EXTRA_CACHE_DIR, super.getCacheDir())

    override fun getExternalFilesDir(type: String?): File? {
        val root = storageDirectory(EXTRA_EXTERNAL_FILES_DIR, super.getExternalFilesDir(null))
        if (type.isNullOrBlank()) return root
        return File(root, type).apply { mkdirs() }
    }

    override fun getDatabasePath(name: String): File {
        return File(getDataDir(), "databases/$name").apply {
            parentFile?.mkdirs()
        }
    }

    override fun getInternalStoragePath(): String = getFilesDir().absolutePath

    override fun getExternalStoragePath(): String =
        (getExternalFilesDir(null) ?: getFilesDir()).absolutePath

    private fun storageDirectory(extraName: String, fallback: File?): File {
        val path = intent.getStringExtra(extraName)
        val directory = if (path.isNullOrBlank()) {
            fallback
        } else {
            File(path)
        } ?: error("No storage directory supplied for $extraName")
        return directory.apply { mkdirs() }
    }

    private fun ensureStorageDirectories() {
        getFilesDir().mkdirs()
        getDataDir().mkdirs()
        getCacheDir().mkdirs()
        getExternalFilesDir(null)?.mkdirs()
    }

    companion object {
        private const val TAG = "VClientGame"
        const val EXTRA_RUNTIME_APK = "com.vclient.extra.RUNTIME_APK"
        const val EXTRA_PROFILE_ID = "com.vclient.extra.PROFILE_ID"
        const val EXTRA_FILES_DIR = "com.vclient.extra.STORAGE_FILES_DIR"
        const val EXTRA_DATA_DIR = "com.vclient.extra.STORAGE_DATA_DIR"
        const val EXTRA_CACHE_DIR = "com.vclient.extra.STORAGE_CACHE_DIR"
        const val EXTRA_EXTERNAL_FILES_DIR = "com.vclient.extra.STORAGE_EXTERNAL_FILES_DIR"
        const val EXTRA_PROFILE_NAME = "com.vclient.extra.PROFILE_NAME"
        const val EXTRA_VERSION_ID = "com.vclient.extra.VERSION_ID"
    }
}
