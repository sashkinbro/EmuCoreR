package com.sbro.emucorer.data

import org.json.JSONObject
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertSame
import org.junit.Assert.assertTrue
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.annotation.Config
import java.io.File
import java.util.concurrent.Executor
import java.util.concurrent.Executors
import java.util.concurrent.TimeUnit

@RunWith(RobolectricTestRunner::class)
@Config(manifest = Config.NONE, sdk = [35])
class PerGameSettingsStoreTest {
    @get:Rule
    val folder = TemporaryFolder()

    private val file: File by lazy { File(folder.root, "state/per-game-settings.json") }
    private val queued = ArrayDeque<Runnable>()
    private val later = Executor { queued.addLast(it) }

    private fun runQueued() {
        while (queued.isNotEmpty()) queued.removeFirst().run()
    }

    private fun game(key: String, volume: Int = 90) =
        PerGameSettings(gameKey = key, gameTitle = "Game $key", audioVolume = volume)

    private fun inFile(): List<PerGameSettings> = JSONObject(file.readText()).toProfiles()

    @Test
    fun `changes from many threads are all kept`() {
        val pool = Executors.newFixedThreadPool(8)
        val writer = Executors.newSingleThreadExecutor()
        val store = PerGameSettingsStore(file, writer)
        repeat(200) { index ->
            pool.execute {
                // Each thread has its own repository, as the screens of the app do.
                val repository = PerGameSettingsRepository(store)
                repository.save(game("own$index", index % 100))
                repository.update("shared") { old ->
                    (old ?: game("shared")).let { it.copy(coreOptions = it.coreOptions + ("option$index" to "$index")) }
                }
            }
        }
        pool.shutdown()
        assertTrue(pool.awaitTermination(30, TimeUnit.SECONDS))
        store.flush()
        writer.shutdown()

        val written = inFile().associateBy { it.gameKey }
        assertEquals(201, written.size)
        assertEquals(200, written.getValue("shared").coreOptions.size)
        repeat(200) { assertEquals(it % 100, written.getValue("own$it").audioVolume) }
    }

    @Test
    fun `a change is seen before it is written and changes are written together`() {
        val repository = PerGameSettingsRepository(PerGameSettingsStore(file, later))
        repeat(50) { repository.save(game("a", it)) }

        assertEquals(49, repository.get("a")?.audioVolume)
        assertFalse(file.exists())
        assertEquals(1, queued.size)
        runQueued()
        assertEquals(49, inFile().single().audioVolume)
    }

    @Test
    fun `a damaged file is kept aside and good profiles come from the rest`() {
        file.parentFile!!.mkdirs()
        file.writeText("""{"profiles":[{"gameKey":"a",""")
        val repository = PerGameSettingsRepository(PerGameSettingsStore(file, later))

        assertNull(repository.get("a"))
        repository.save(game("b"))
        runQueued()

        assertEquals("""{"profiles":[{"gameKey":"a",""", File(file.path + ".damaged").readText())
        assertEquals("b", inFile().single().gameKey)
    }

    @Test
    fun `a file that can't be read is not replaced`() {
        // A folder in its place fails to read with an IOException on every system.
        assertTrue(file.mkdirs())
        val repository = PerGameSettingsRepository(PerGameSettingsStore(file, later))

        repository.save(game("a"))
        assertTrue(queued.isEmpty())
        assertTrue(file.delete())
        repository.save(game("b"))
        runQueued()
        assertEquals("b", inFile().single().gameKey)
    }

    @Test
    fun `a failed write is repeated by the next one`() {
        file.parentFile!!.parentFile!!.mkdirs()
        // No folder can be made where a file already is.
        file.parentFile!!.writeText("")
        val store = PerGameSettingsStore(file, later)
        val repository = PerGameSettingsRepository(store)
        repository.save(game("a"))
        runQueued()
        assertEquals("a", repository.get("a")?.gameKey)

        assertTrue(file.parentFile!!.delete())
        store.flush()
        assertEquals("a", inFile().single().gameKey)
    }

    @Test
    fun `an update that changes nothing writes nothing`() {
        val store = PerGameSettingsStore(file, later)
        val repository = PerGameSettingsRepository(store)
        val before = store.profiles()
        repository.update("missing") { null }
        assertSame(before, store.profiles())
        assertTrue(queued.isEmpty())
    }

    @Test
    fun `profiles without a game are left out`() {
        val json = JSONObject("""{"profiles":[{"gameTitle":"nobody"},5,{"gameKey":"a","gameTitle":"A"}]}""")
        assertEquals(listOf("a"), json.toProfiles().map { it.gameKey })
    }
}
