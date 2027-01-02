// SPDX-FileCopyrightText: 2026 EmuCore Team
// SPDX-License-Identifier: GPL-3.0-or-later

package com.sbro.emucorer.data

import android.content.Context
import kotlinx.coroutines.flow.first
import kotlinx.coroutines.runBlocking
import org.json.JSONObject
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
import org.robolectric.annotation.Config

/** One test for all that touches the settings file: it stays open for the whole process. */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [35])
class HomeSwipesTest {
    private val context: Context = RuntimeEnvironment.getApplication()
    private val preferences = AppPreferences(context)

    @Test fun offUntilAskedForThenKeptAndBackedUp() = runBlocking {
        assertEquals(
            HomeSwipes(on = false, left = DrawerItemId.HUB, right = DrawerItemId.APP_SETTINGS),
            preferences.homeSwipes.first()
        )
        val chosen = HomeSwipes(on = true, left = DrawerItemId.PROFILE, right = null)
        preferences.setHomeSwipes(chosen)
        assertEquals(chosen, AppPreferences(context).homeSwipes.first())
        val saved = preferences.exportJson().toString()
        assertTrue(saved, "homeSwipeLeft" in saved)
        preferences.setHomeSwipes(HomeSwipes())
        preferences.importJson(JSONObject(saved))
        assertEquals(chosen, preferences.homeSwipes.first())
        preferences.importJson(JSONObject(saved.replace("homeSwipe", "unknown")))
        assertEquals("a backup of a version without them changes nothing", chosen, preferences.homeSwipes.first())
    }

    @Test fun everyPlaceCanBeChosenAndAnUnknownOneIsTheUsual() {
        for (place in HomeSwipes.TARGETS) assertEquals(place, HomeSwipes.target(place.name, null))
        assertNull(HomeSwipes.target(HomeSwipes.NOTHING, DrawerItemId.HUB))
        assertEquals(DrawerItemId.HUB, HomeSwipes.target("A_SCREEN_OF_LATER", DrawerItemId.HUB))
        assertEquals(DrawerItemId.HUB, HomeSwipes.target(null, DrawerItemId.HUB))
        assertTrue("the usual places are among those to choose", HomeSwipes.TARGETS.containsAll(listOfNotNull(HomeSwipes().left, HomeSwipes().right)))
    }
}
