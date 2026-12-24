// SPDX-FileCopyrightText: 2026 SBRO
// SPDX-License-Identifier: GPL-3.0-or-later

package com.sbro.emucorer.data

import androidx.datastore.preferences.core.Preferences
import androidx.datastore.preferences.core.booleanPreferencesKey
import androidx.datastore.preferences.core.floatPreferencesKey
import androidx.datastore.preferences.core.intPreferencesKey
import androidx.datastore.preferences.core.mutablePreferencesOf
import kotlinx.coroutines.runBlocking
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

class DefaultResolutionTest {
    private val onboarded = booleanPreferencesKey("onboarding_completed")
    private val upscale = floatPreferencesKey("upscale_multiplier_v2")
    private val oldUpscale = intPreferencesKey("upscale_multiplier")
    private val kept = booleanPreferencesKey("native_resolution_kept")

    private fun migrate(prefs: Preferences): Preferences = runBlocking {
        assertTrue(AppPreferences.KeepNativeResolution.shouldMigrate(prefs))
        AppPreferences.KeepNativeResolution.migrate(prefs).also {
            assertFalse(AppPreferences.KeepNativeResolution.shouldMigrate(it))
        }
    }

    @Test
    fun newInstallationGetsTheNewDefault() {
        assertEquals(2f, SettingsSnapshot().upscaleMultiplier)
        assertNull(migrate(mutablePreferencesOf())[upscale])
    }

    @Test
    fun formerUserWithoutAChoiceKeepsTheNativeResolution() {
        assertEquals(1f, migrate(mutablePreferencesOf(onboarded to true))[upscale])
    }

    @Test
    fun aChoiceStays() {
        assertEquals(4f, migrate(mutablePreferencesOf(onboarded to true, upscale to 4f))[upscale])
        val old = migrate(mutablePreferencesOf(onboarded to true, oldUpscale to 3))
        assertNull(old[upscale])
        assertEquals(3, old[oldUpscale])
    }

    @Test
    fun aResetDoesNotBringTheOldDefaultBack() {
        assertTrue(AppPreferences.survivesSettingsReset(kept))
        assertFalse(AppPreferences.survivesSettingsReset(upscale))
    }
}
