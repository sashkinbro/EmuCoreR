package com.sbro.emucorer.ui.settings

import com.sbro.emucorer.data.CustomTouchControlLibrary
import com.sbro.emucorer.data.DisplayCrop
import com.sbro.emucorer.data.KeyboardMouseSettings
import com.sbro.emucorer.data.PerGameSettings
import com.sbro.emucorer.data.TouchControlsLayoutProfile
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNotEquals
import org.junit.Assert.assertTrue
import org.junit.Test
import java.lang.reflect.Modifier

/** The game manager reads a profile back through [resolveAgainst]: a field left out there is lost with the next change. */
class GameProfileValuesTest {
    private val app = PerGameSettings(gameKey = "a.cue", gameTitle = "A", updatedAt = 1)

    /** Not values a profile overrides: what it belongs to, and the bookkeeping. */
    private val notValues = setOf("gameKey", "gameTitle", "gameSerial", "interfaceSettings", "providedKeys", "updatedAt")

    private fun PerGameSettings.with(field: java.lang.reflect.Field, value: Any?) = copy().also { field.set(it, value) }

    private fun changed(field: java.lang.reflect.Field, current: Any?): Any = when (field.type) {
        Int::class.javaPrimitiveType -> current as Int + 1
        Float::class.javaPrimitiveType -> current as Float + 1f
        Boolean::class.javaPrimitiveType -> !(current as Boolean)
        java.lang.Boolean::class.java -> true
        String::class.java -> "changed"
        List::class.java -> listOf("changed")
        Set::class.java -> setOf("changed")
        Map::class.java -> if (field.name == "gamepadBindingsByPad") mapOf(0 to mapOf("r2" to 105)) else mapOf("a" to "b")
        DisplayCrop::class.java -> DisplayCrop(left = 3)
        KeyboardMouseSettings::class.java -> KeyboardMouseSettings(mouseEnabled = false)
        TouchControlsLayoutProfile::class.java -> TouchControlsLayoutProfile(stickScale = 77)
        CustomTouchControlLibrary::class.java -> CustomTouchControlLibrary.Empty
        else -> field.type.enumConstants?.first { it != current } ?: error("a value for ${field.name}: ${field.type}")
    }

    @Test
    fun everyValueOfAProfileSurvivesReopeningTheManager() {
        val fields = PerGameSettings::class.java.declaredFields
            .filter { !Modifier.isStatic(it.modifiers) && it.name !in notValues }
            .onEach { it.isAccessible = true }
        assertTrue("${fields.size} fields", fields.size >= 50)
        val lost = fields.filter { field ->
            val value = changed(field, field.get(app))
            assertNotEquals(field.name, field.get(app), value)
            val stored = app.with(field, value).copy(providedKeys = setOf(field.name))
            field.get(stored.resolveAgainst(app)) != value
        }
        assertEquals(emptyList<String>(), lost.map { it.name })
    }

    @Test
    fun aValueTheProfileDoesNotOwnFollowsTheApp() {
        val stored = app.copy(gamepadBindingsByPad = mapOf(0 to mapOf("r2" to 105)), providedKeys = emptySet())
        val global = app.copy(renderer = app.renderer + 1)
        val opened = stored.resolveAgainst(global)
        assertEquals(global.renderer, opened.renderer)
        assertEquals(emptyMap<Int, Map<String, Int>>(), opened.gamepadBindingsByPad)
    }
}
