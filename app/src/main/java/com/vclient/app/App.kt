package com.vclient.app

import android.app.Application
import android.content.Context
import com.vclient.app.data.repo.AddonManager
import com.vclient.app.data.repo.ApkImporter
import com.vclient.app.data.repo.GameLauncher
import com.vclient.app.data.repo.ProfileRepository
import com.vclient.app.data.repo.VersionRepository
import com.vclient.app.data.store.AppStorage

/**
 * Tiny manual service locator — keeps the app dependency-free while staying
 * easy to test. All repos are cheap to construct and stateless apart from
 * their caches.
 */
object ServiceLocator {
    private lateinit var appContext: Context

    fun init(context: Context) {
        appContext = context.applicationContext
    }

    val storage: AppStorage by lazy { AppStorage(appContext) }
    val profileRepository: ProfileRepository by lazy { ProfileRepository(storage) }
    val versionRepository: VersionRepository by lazy { VersionRepository() }
    val apkImporter: ApkImporter by lazy { ApkImporter(appContext, storage) }
    val addonManager: AddonManager by lazy { AddonManager(appContext, storage) }
    val gameLauncher: GameLauncher by lazy { GameLauncher(appContext, storage, apkImporter) }
}

class VClientApp : Application() {
    override fun onCreate() {
        super.onCreate()
        ServiceLocator.init(this)
    }
}
