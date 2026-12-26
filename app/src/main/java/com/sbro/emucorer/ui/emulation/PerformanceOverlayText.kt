// SPDX-FileCopyrightText: 2026 EmuCore Team
// SPDX-License-Identifier: GPL-3.0-or-later

package com.sbro.emucorer.ui.emulation

import android.content.Context
import androidx.core.content.pm.PackageInfoCompat
import com.sbro.emucorer.core.NativeApp

/** The first line of the detailed overlay: the versions of the app and of the core. */
internal fun buildPerformanceOverlayHeader(context: Context): String {
    val packageInfo = runCatching { context.packageManager.getPackageInfo(context.packageName, 0) }.getOrNull()
    val appVersion = packageInfo?.versionName?.takeIf(String::isNotBlank) ?: "?"
    val buildNumber = packageInfo?.let { PackageInfoCompat.getLongVersionCode(it).toString() } ?: "?"
    val coreName = runCatching { NativeApp.getCoreName() }.getOrNull()?.takeIf(String::isNotBlank) ?: "?"
    val coreVersion = runCatching { NativeApp.getCoreVersion() }.getOrNull()?.takeIf(String::isNotBlank) ?: "?"
    return "EmuCoreR-$appVersion | $buildNumber | $coreName $coreVersion"
}

/** Reads one snapshot of the core: both frame rates, speed and the text, a line each; null if it isn't one. */
internal fun parsePerformanceSnapshot(raw: String, cpuName: String, gpuName: String): PerformanceReadout? {
    val parts = raw.split('\n', limit = 4)
    if (parts.size < 4) return null
    val fps = parts[0].toFloatOrNull() ?: return null
    val vps = parts[1].toFloatOrNull() ?: return null
    val speed = parts[2].toFloatOrNull() ?: return null
    return PerformanceReadout(
        fps = "%.1f".format(fps),
        vps = "%.1f".format(vps),
        text = replacePerformanceGpuName(replacePerformanceCpuName(parts[3], cpuName), gpuName),
        speedPercent = speed
    )
}

internal fun replacePerformanceCpuName(text: String, cpuName: String): String {
    if (cpuName.isBlank() || cpuName == "Unknown") return text
    return text.lineSequence().joinToString("\n") { line ->
        if (!line.startsWith("CPU:")) return@joinToString line
        val valuesStart = line.indexOf(" | ")
        if (valuesStart < 0) "CPU:$cpuName" else "CPU:$cpuName${line.substring(valuesStart)}"
    }
}

internal fun replacePerformanceGpuName(text: String, gpuName: String): String {
    if (gpuName.isBlank() || gpuName == "Unknown") return text
    return text.lineSequence().joinToString("\n") { line ->
        if (!line.contains("GPU:")) return@joinToString line
        line.split(" | ").joinToString(" | ") { segment ->
            if (segment.startsWith("GPU:")) "GPU:$gpuName" else segment
        }
    }
}
