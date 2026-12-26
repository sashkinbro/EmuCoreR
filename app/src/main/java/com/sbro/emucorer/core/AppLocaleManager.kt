// SPDX-FileCopyrightText: 2026 EmuCore Team
// SPDX-License-Identifier: GPL-3.0-or-later

package com.sbro.emucorer.core

import android.content.Context
import android.content.res.Configuration
import android.os.LocaleList
import com.sbro.emucorer.data.AppPreferences
import java.util.Locale

object AppLocaleManager {
    fun wrap(base: Context): Context {
        val languageTag = normalizeLanguageTag(AppPreferences(base).getStoredLanguageTagSync())
        if (languageTag.isNullOrBlank()) return base

        val locale = Locale.forLanguageTag(languageTag)
        Locale.setDefault(locale)

        // Only the language is overridden: everything else goes on following the system while the app runs.
        val configuration = Configuration()
        configuration.setLocales(LocaleList(locale))
        return base.createConfigurationContext(configuration)
    }

    private fun normalizeLanguageTag(tag: String?): String? {
        return when (tag?.trim()) {
            "zh-TW", "zh_HK", "zh-HK", "zh-Hant", "zh-Hant-TW" -> "zh"
            // Android versions before V keep Indonesian under the legacy ISO code "in".
            // Android V+ canonicalizes it back to "id", so this works on both paths.
            "id", "id-ID", "in", "in-ID" -> "in"
            "fa-IR" -> "fa"
            else -> tag
        }
    }
}
