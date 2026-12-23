package com.sbro.emucorer.core

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertTrue
import org.junit.Test

class EcrCoreOptionsTest {

    private val cardTypeKeys = listOf(
        "ecr_MemoryCards_Card1Type",
        "ecr_MemoryCards_Card2Type"
    )

    @Test
    fun `memory card type keys are managed by the app`() {
        cardTypeKeys.forEach { key ->
            assertTrue("$key must be managed", EcrCoreOptions.isManagedKey(key))
        }
        assertTrue(
            EcrCoreOptions.isManagedKey("ecr_MemoryCards_UsePlaylistTitle")
        )
    }

    @Test
    fun `memory card type keys stay in the catalogue for the core bridge`() {
        cardTypeKeys.forEach { key ->
            assertNotNull("$key must stay in the catalogue", EcrCoreOptions.option(key))
        }
    }

    @Test
    fun `rendered option lists never offer memory card types`() {
        val renderedLists = listOf(
            EcrCoreOptions.controlsOptions(),
            EcrCoreOptions.graphicsOptions(),
            EcrCoreOptions.emulationOptions(),
            EcrCoreOptions.audioOptions(),
            EcrCoreOptions.gameMenuControlsOptions(),
            EcrCoreOptions.gameMenuGraphicsOptions()
        )

        renderedLists.forEach { options ->
            options.forEach { option ->
                assertFalse(
                    "memory card option must not be rendered: ${option.key}",
                    option.key in cardTypeKeys || option.key == "ecr_MemoryCards_UsePlaylistTitle"
                )
            }
        }
    }

    @Test
    fun `the catalogue no longer exposes any rendered memory card entry`() {
        val renderedKeys = listOf(
            EcrCoreOptions.controlsOptions(),
            EcrCoreOptions.graphicsOptions(),
            EcrCoreOptions.emulationOptions(),
            EcrCoreOptions.audioOptions()
        ).flatten().map { it.key }

        assertTrue(renderedKeys.none { it.startsWith("ecr_MemoryCards") })
    }

    @Test
    fun `normalizeOptionKey rewrites legacy prefix while keeping ecr prefix unchanged`() {
        assertEquals("ecr_GPU_TextureFilter", EcrOptions.normalizeOptionKey("swanstation_GPU_TextureFilter"))
        assertEquals("ecr_CPU_ExecutionMode", EcrOptions.normalizeOptionKey("ecr_CPU_ExecutionMode"))
        assertEquals("other_key", EcrOptions.normalizeOptionKey("other_key"))
    }

    @Test
    fun `migrateEntriesMap copies legacy keys without overriding newer ecr values`() {
        val legacy = mapOf<String, Any?>(
            "swanstation_GPU_TextureFilter" to "xBR",
            "swanstation_CPU_ExecutionMode" to "Interpreter",
            "ignored_int" to 42,
            "__internal" to "skip"
        )
        val existingTarget = mapOf<String, Any?>(
            "ecr_GPU_TextureFilter" to "Nearest",
            "__migrated_from_swanstation" to true
        )

        val migrated = EcrOptions.migrateEntriesMap(legacy, existingTarget)

        assertEquals("Nearest", migrated["ecr_GPU_TextureFilter"])
        assertEquals("Interpreter", migrated["ecr_CPU_ExecutionMode"])
        assertFalse(migrated.containsKey("swanstation_GPU_TextureFilter"))
        assertFalse(migrated.containsKey("ignored_int"))
        assertFalse(migrated.containsKey("__internal"))
        assertFalse(migrated.containsKey("__migrated_from_swanstation"))
    }

    @Test
    fun `an option has an effect only with the switches it needs`() {
        val on = mutableSetOf<String>()
        fun works(name: String): Boolean {
            assertNotNull("$name must be in the catalogue", EcrCoreOptions.option("ecr_GPU_$name"))
            return EcrCoreOptions.hasEffect("ecr_GPU_$name") { option -> (option.key in on).toString() }
        }
        val alone = listOf("PGXPEnable", "MSAA", "TextureFilter")
        val withPgxp = EcrCoreOptions.gameMenuGraphicsOptions().map { it.key.removePrefix("ecr_GPU_") }
            .filter { it.startsWith("PGXP") } - alone.toSet() - setOf("PGXPTransparentDepthTest", "PGXPDepthClearThreshold")
        val withDepth = listOf("PGXPTransparentDepthTest", "PGXPDepthClearThreshold")
        assertEquals(9, withPgxp.size)

        assertTrue(alone.all(::works))
        assertFalse((withPgxp + withDepth).any(::works))
        on += "ecr_GPU_PGXPDepthBuffer"
        assertFalse((withPgxp + withDepth).any(::works))
        on += "ecr_GPU_PGXPEnable"
        assertTrue((alone + withPgxp + withDepth).all(::works))
        on -= "ecr_GPU_PGXPDepthBuffer"
        assertTrue(withPgxp.all(::works))
        assertFalse(withDepth.any(::works))
    }

    /** Rows without an entry in the maps would show the English text of the catalogue in every language. */
    @Test
    fun `every option a screen shows has its label, description and choices in the translations`() {
        val shown = listOf(
            EcrCoreOptions.controlsOptions(),
            EcrCoreOptions.graphicsOptions(),
            EcrCoreOptions.emulationOptions(),
            EcrCoreOptions.audioOptions(),
            EcrCoreOptions.gameMenuControlsOptions(),
            EcrCoreOptions.gameMenuGraphicsOptions(),
            // Shown on their own beside the lists.
            listOfNotNull(EcrCoreOptions.option("ecr_Display_CropMode"))
        ).onEach { assertTrue(it.isNotEmpty()) }.flatten().distinctBy { it.key }

        val missing = shown.flatMap { option ->
            buildList {
                if (option.key !in EcrCoreOptionStrings.optionLabelRes) add("${option.key}: label")
                if (option.key !in EcrCoreOptionStrings.optionDescriptionRes) add("${option.key}: description")
                if (!option.isBooleanToggle) {
                    // Bare numbers and names of filters read the same in every language.
                    option.choices.map { it.label }
                        .filter { it.any(Char::isLetter) && it != "JINC2" && it != "xBR" }
                        .filter { it !in EcrCoreOptionStrings.choiceLabelRes }
                        .forEach { add("${option.key}: choice $it") }
                }
            }
        }
        assertEquals(emptyList<String>(), missing)
    }

    @Test
    fun `controller options without a device that reads them are in the catalogue but not offered`() {
        val keys = listOf("ecr_Controller_ShowCrosshair") + listOf(1, 2).flatMap { port ->
            listOf("XScale", "YScale", "SteeringDeadzone", "TwistResponse").map { "ecr_Controller${port}_$it" }
        }
        val offered = EcrCoreOptions.controlsOptions().map { it.key }
        keys.forEach { key ->
            assertNotNull("$key must stay in the catalogue", EcrCoreOptions.option(key))
            assertFalse("$key must not be offered", key in offered)
        }
        // The neighbours that do work stay.
        listOf(1, 2).forEach { port ->
            listOf("ForceAnalog", "AnalogDPadInDigitalMode", "AxisScale", "VibrationBias").forEach {
                assertTrue("$it must be offered", "ecr_Controller${port}_$it" in offered)
            }
        }
    }

    @Test
    fun `widescreen has one switch, the one of the app`() {
        assertNotNull(EcrCoreOptions.option("ecr_GPU_WidescreenHack"))
        assertTrue(EcrCoreOptions.isManagedKey("ecr_GPU_WidescreenHack"))
        val offered = EcrCoreOptions.graphicsOptions() + EcrCoreOptions.gameMenuGraphicsOptions()
        assertTrue(offered.none { it.key == "ecr_GPU_WidescreenHack" })
    }
}
