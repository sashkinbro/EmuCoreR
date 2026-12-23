package com.sbro.emucorer.core

import android.content.Context
import org.json.JSONObject
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
import org.robolectric.annotation.Config

@RunWith(RobolectricTestRunner::class)
@Config(manifest = Config.NONE, sdk = [35])
class EcrOptionsBackupTest {
    private val context: Context = RuntimeEnvironment.getApplication()

    @Test fun backupRoundTripsGlobalCoreOptionsAsAFullRestore() {
        EcrOptions.initialize(context)
        EcrOptions.set("ecr_GPU_TextureFilter", "Nearest")
        val exported = EcrOptions.exportJson(context)
        assertEquals("Nearest", exported.getString("ecr_GPU_TextureFilter"))

        EcrOptions.set("ecr_GPU_TrueColor", "true")
        // A backup from another build: an unknown key is ignored, a legacy key is renamed.
        val incoming = JSONObject(exported.toString())
            .put("not_a_core_option", "x")
            .put("swanstation_GPU_ScaledDithering", "false")
        EcrOptions.importJson(context, incoming)

        assertEquals("Nearest", EcrOptions.value("ecr_GPU_TextureFilter"))
        assertEquals("false", EcrOptions.value("ecr_GPU_ScaledDithering"))
        // Options absent from the backup go back to their defaults (a full restore, not a merge).
        assertNull(EcrOptions.persistedEntries()["ecr_GPU_TrueColor"])
        assertNull(EcrOptions.persistedEntries()["not_a_core_option"])
    }

    @Test fun oldFastmemChoiceBecomesTheModeTheCoreUsedForIt() {
        EcrOptions.initialize(context)
        EcrOptions.importJson(context, JSONObject().put("ecr_CPU_FastmemMode", "Enabled"))
        assertEquals("MMap", EcrOptions.value("ecr_CPU_FastmemMode"))

        val choices = EcrCoreOptions.option("ecr_CPU_FastmemMode")?.choices?.map { it.value }
        assertEquals(listOf("Disabled", "LUT", "MMap"), choices)
    }

    @Test fun importSurvivesARestartFromSharedPreferences() {
        EcrOptions.initialize(context)
        EcrOptions.importJson(context, JSONObject().put("ecr_GPU_TrueColor", "false"))
        EcrOptions.initialize(context)
        assertEquals("false", EcrOptions.value("ecr_GPU_TrueColor"))
        assertFalse(EcrOptions.exportJson(context).has("ecr_GPU_TextureFilter"))
    }

    /** The app offers none of these, but the core reads them and backups of earlier versions hold them. */
    @Test fun optionsOnlyEarlierVersionsOfferedAreStillImported() {
        val keys = listOf("GPU_ScaledDithering", "GPU_TrueColor", "GPU_DisableInterlacing")
        listOf("ecr_", "swanstation_").forEach { prefix ->
            EcrOptions.initialize(context)
            val backup = JSONObject()
            keys.forEach { backup.put(prefix + it, "true") }
            EcrOptions.importJson(context, backup)

            keys.forEach {
                assertNull("$it is not in the catalogue", EcrCoreOptions.option("ecr_$it"))
                assertEquals(prefix + it, "true", EcrOptions.value("ecr_$it"))
            }
        }
    }
}
