package com.sbro.emucorer.ui.emulation

import android.content.Context
import android.content.ContextWrapper
import android.net.Uri
import androidx.test.core.app.ApplicationProvider
import androidx.test.ext.junit.runners.AndroidJUnit4
import com.sbro.emucorer.data.AppPreferences
import java.io.File
import java.util.UUID
import java.util.zip.ZipEntry
import java.util.zip.ZipOutputStream
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.cancel
import kotlinx.coroutines.flow.first
import kotlinx.coroutines.runBlocking
import kotlinx.coroutines.withTimeout
import org.junit.After
import org.junit.Assert.assertEquals
import org.junit.Test
import org.junit.runner.RunWith

/** The pack buttons of the game menu's Shaders tab say what really happened. */
@RunWith(AndroidJUnit4::class)
class EmulationShadersInstrumentedTest {
    private val app = ApplicationProvider.getApplicationContext<Context>()
    private val directory = File(app.cacheDir, "menu-shaders-${UUID.randomUUID()}").apply { mkdirs() }

    /** Keeps the packs of the app itself out of the test. */
    private val context = object : ContextWrapper(app) {
        override fun getFilesDir() = File(directory, "files").apply { mkdirs() }
        override fun getCacheDir() = File(directory, "cache").apply { mkdirs() }
    }
    private val scope = CoroutineScope(SupervisorJob() + Dispatchers.Default)
    private val shaders = EmulationShaders(
        context = context,
        preferences = AppPreferences(app),
        scope = scope,
        hasGame = { true },
        profile = { null },
        saveToProfile = {}
    )

    @After
    fun cleanUp() {
        scope.cancel()
        directory.deleteRecursively()
    }

    @Test
    fun aPackThatIsNotAnArchiveIsReportedAsFailed() {
        val broken = File(directory, "broken.zip").apply { writeText("not an archive") }
        assertEquals(ShaderPackMessage.Failed, import(broken).message)
    }

    @Test
    fun aPackThatInstallsIsReportedAndListed() {
        val pack = File(directory, "pack.zip")
        ZipOutputStream(pack.outputStream()).use { zip ->
            mapOf(
                "crt/one.slangp" to "shaders = 1\nshader0 = \"one.slang\"\n",
                "crt/one.slang" to "#version 450\nvoid main() {}\n"
            ).forEach { (name, content) ->
                zip.putNextEntry(ZipEntry(name))
                zip.write(content.toByteArray())
                zip.closeEntry()
            }
        }
        val state = import(pack)
        assertEquals(ShaderPackMessage.Installed, state.message)
        assertEquals(1, state.presetCount)

        // A pack that fails later leaves the first one alone.
        val broken = File(directory, "broken.zip").apply { writeText("not an archive") }
        val after = import(broken)
        assertEquals(ShaderPackMessage.Failed, after.message)
        assertEquals(1, after.presetCount)
    }

    @Test
    fun withoutAGameTheSwitchKeepsThePresetOfTheApp() = runBlocking {
        val preferences = AppPreferences(app)
        val before = preferences.settingsSnapshot.first()
        val menu = EmulationShaders(context, preferences, scope, hasGame = { false }, profile = { null }, saveToProfile = {})
        suspend fun saved(enabled: Boolean) = withTimeout(20_000) {
            preferences.settingsSnapshot.first { it.shaderChainEnabled == enabled }.shaderChainPreset
        }
        try {
            preferences.setShaderChain(true, "/crt/one.slangp")
            menu.refreshSelection()
            menu.setEnabled(false)
            assertEquals("/crt/one.slangp", saved(enabled = false))
            withTimeout(20_000) { menu.state.first { !it.selection.effectiveEnabled } }
            menu.setEnabled(true)
            assertEquals("/crt/one.slangp", saved(enabled = true))
            menu.select("")
            assertEquals("", saved(enabled = false))
        } finally {
            preferences.setShaderChain(before.shaderChainEnabled, before.shaderChainPreset)
        }
    }

    private fun import(file: File): ShaderBrowserState {
        shaders.importPack(Uri.fromFile(file))
        return runBlocking { withTimeout(20_000) { shaders.state.first { !it.busy && it.message != null } } }
    }
}
