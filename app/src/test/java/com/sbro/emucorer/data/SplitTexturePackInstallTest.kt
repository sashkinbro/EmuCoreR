package com.sbro.emucorer.data

import com.sbro.emucorer.core.EmulatorStorage
import java.io.File
import java.util.zip.ZipEntry
import java.util.zip.ZipOutputStream
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
import org.robolectric.annotation.Config

/**
 * Catalog packs that ship as "Part N of M" must add up in the game folder: installing part 2
 * used to wipe part 1 and forget that it was installed.
 */
@RunWith(RobolectricTestRunner::class)
@Config(manifest = Config.NONE, sdk = [35])
class SplitTexturePackInstallTest {
    private val context = RuntimeEnvironment.getApplication()
    private val serial = "SLUS-00664"
    private val part1 = "curse-arms-xenogears-slus-00664-20260915-p1of2"
    private val part2 = "curse-arms-xenogears-slus-00664-20260915-p2of2"

    @Test
    fun setKeyGroupsPartsOfOnePackOnly() {
        assertEquals(splitTexturePackSetKey(part1), splitTexturePackSetKey(part2))
        assertEquals("curse-arms-xenogears-slus-00664-20260915", splitTexturePackSetKey(part1))
        assertNull(splitTexturePackSetKey("curse-arms-chrono-cross-slus-01041-20260915"))
        assertFalse(splitTexturePackSetKey(part1) == splitTexturePackSetKey("other-pack-p1of2"))
    }

    @Test
    fun secondPartMergesAndFirstStaysRecorded() {
        val repository = TexturePackRepository(context, AppPreferences(context))
        val state = RemoteContentInstallState(context)
        state.removeTexturesForSerial(serial)

        install(repository, state, part1, zip("a.png"))
        install(repository, state, part2, zip("b.png"))

        val folder = gameFolder()
        assertTrue(File(folder, "a.png").isFile)
        assertTrue(File(folder, "b.png").isFile)
        val installed = state.installedTextures()
        assertTrue(part1 in installed)
        assertTrue(part2 in installed)
    }

    @Test
    fun wholePackStillReplacesTheFolder() {
        val repository = TexturePackRepository(context, AppPreferences(context))
        val state = RemoteContentInstallState(context)
        state.removeTexturesForSerial(serial)

        install(repository, state, part1, zip("a.png"))
        install(repository, state, "someone-else-xenogears-slus-00664", zip("c.png"))

        val folder = gameFolder()
        assertFalse(File(folder, "a.png").exists())
        assertTrue(File(folder, "c.png").isFile)
        val installed = state.installedTextures()
        assertFalse(part1 in installed)
        assertTrue("someone-else-xenogears-slus-00664" in installed)
    }

    @Test
    fun archiveInSeveralFilesIsReadAsOne() {
        val whole = zip("a.png").readBytes()
        val parts = listOf(0 to 40, 40 to 41, 41 to whole.size).map { (from, to) ->
            File.createTempFile("part", null, context.cacheDir).apply { writeBytes(whole.copyOfRange(from, to)) }
        }

        val result = TexturePackRepository(context, AppPreferences(context)).installRemotePack(parts, serial)

        assertTrue(result.success)
        assertEquals(1, result.importedFiles)
        assertEquals(listOf<Byte>(1, 2, 3), File(gameFolder(), "a.png").readBytes().toList())
    }

    @Test
    fun whatAnInterruptedImportLeftIsCleanedUp() {
        val repository = TexturePackRepository(context, AppPreferences(context))
        val root = gameFolder().parentFile!!
        gameFolder().deleteRecursively()
        val other = File(root, "SLUS-00402").apply { mkdirs() }
        File(other, "new.png").writeText("new")
        fun folder(name: String) = File(root, name).apply { mkdirs() }.also { File(it, "old.png").writeText("old") }
        val staging = folder(".texture-import-1234")
        val onlyCopy = folder(".texture-backup-$serial-1234")
        val replaced = folder(".texture-backup-SLUS-00402-1234")
        val unknown = folder(".texture-backup-1234")

        repository.removeLeftovers()

        assertFalse(staging.exists() || onlyCopy.exists() || replaced.exists() || unknown.exists())
        assertTrue(File(gameFolder(), "old.png").isFile)
        assertEquals(listOf("new.png"), other.list()!!.toList())
    }

    /** Mirrors TextureDownloadManager's install step. */
    private fun install(repository: TexturePackRepository, state: RemoteContentInstallState, id: String, archive: File) {
        val merge = state.hasInstalledSiblingPart(id, serial)
        assertTrue(repository.installRemotePack(listOf(archive), serial, mergeIntoExisting = merge).success)
        state.removeTexturesForSerial(serial, keepSetOf = if (merge) id else null)
        state.recordTexture(id, "1", serial)
    }

    private fun gameFolder(): File {
        val preferences = AppPreferences(context)
        return File(EmulatorStorage.texturesDir(context, preferences.getEmulatorDataPathSync()), serial)
    }

    private fun zip(name: String): File {
        val file = File.createTempFile("pack", ".zip", context.cacheDir)
        ZipOutputStream(file.outputStream()).use { out ->
            out.putNextEntry(ZipEntry("$serial/replacements/$name"))
            out.write(byteArrayOf(1, 2, 3))
            out.closeEntry()
        }
        return file
    }
}
