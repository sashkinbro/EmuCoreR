// SPDX-FileCopyrightText: 2026 EmuCore Team
// SPDX-License-Identifier: GPL-3.0-or-later

package com.sbro.emucorer

import android.app.ActivityManager
import android.app.Application
import android.os.Build
import android.os.Process
import com.sbro.emucorer.core.AppAnalytics
import com.sbro.emucorer.core.AppIconManager
import com.sbro.emucorer.core.AppMotion
import com.sbro.emucorer.core.BackupSessionGate
import com.sbro.emucorer.core.CrashLogger
import com.sbro.emucorer.core.EmulatorBridge
import com.sbro.emucorer.core.FeatureGate
import com.sbro.emucorer.data.AppPreferences
import com.sbro.emucorer.data.PlayTimeRepository
import com.sbro.emucorer.data.PlayTimeWrites
import com.sbro.emucorer.data.RemoteContentCatalogRepository
import com.sbro.emucorer.data.drive.DriveBackupArchive
import com.sbro.emucorer.data.drive.DriveBackupException
import com.sbro.emucorer.data.drive.DriveBackupWork
import com.sbro.emucorer.discord.DiscordIntegration
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.launch

class EmuCoreRApp : Application() {
    internal val applicationScope = CoroutineScope(SupervisorJob() + Dispatchers.IO)

    override fun onCreate() {
        super.onCreate()
        // The Discord SDK helper must not initialize the emulator-side application graph.
        val processName = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.P) {
            getProcessName()
        } else {
            getSystemService(ActivityManager::class.java)?.runningAppProcesses
                ?.firstOrNull { it.pid == Process.myPid() }
                ?.processName
        }
        if (processName?.endsWith(":discord") == true) return
        // CrashLogger must be the very first thing — it catches crashes in all subsequent init steps
        CrashLogger.init(this)
        // Close play sessions a killed process left open, at their last heartbeat. Queued on the
        // play-time writer ahead of any new session; sessions of this process are never touched.
        val processStartedAtMs = System.currentTimeMillis()
        PlayTimeWrites.scope.launch {
            val _ = runCatching { PlayTimeRepository(this@EmuCoreRApp).recoverOpenSessions(processStartedAtMs) }
        }
        AppMotion.install(this, AppPreferences(this).getAnimationSpeedsSync())
        AppAnalytics.initialize(this)
        if (DriveBackupArchive.hasPendingRecovery(this)) applicationScope.launch {
            try { BackupSessionGate.whileStopped { DriveBackupArchive(this@EmuCoreRApp).recoverPending() } }
            catch (cancelled: CancellationException) { throw cancelled }
            catch (error: Exception) {
                // VM startup performs the same recovery under the gate before it can open cards.
                if ((error as? DriveBackupException)?.reason != "busy") {
                    android.util.Log.w("DriveBackup", "Pending restore recovery will be retried before VM startup")
                }
            }
        }
        AppIconManager.applyProIcon(this, AppPreferences(this).getProUnlockedSync())
        DriveBackupWork.resumePending(this)
        EmulatorBridge.initializeOnce(this)
        // Warm the remote catalogs as early as possible so the cheat and texture
        // screens open with a fresh cache instead of depending on the first
        // network request made while the user is already looking at them.
        if (FeatureGate.isEnabled(this)) {
            applicationScope.launch {
                try {
                    val repository = RemoteContentCatalogRepository(this@EmuCoreRApp)
                    repository.loadCheatCatalog()
                    repository.loadTextureCatalog()
                } catch (cancelled: CancellationException) {
                    throw cancelled
                } catch (error: Exception) {
                    android.util.Log.w("EmuCoreR", "Catalog prefetch failed", error)
                }
            }
        }
        DiscordIntegration.initialize(this)
    }
}
