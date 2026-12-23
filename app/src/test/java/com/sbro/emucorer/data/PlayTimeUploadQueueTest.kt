package com.sbro.emucorer.data

import kotlinx.coroutines.runBlocking
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNotEquals
import org.junit.Assert.assertNull
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
import org.robolectric.annotation.Config

@RunWith(RobolectricTestRunner::class)
@Config(manifest = Config.NONE, sdk = [35])
class PlayTimeUploadQueueTest {

    // A new repository each time: the app may have been killed in between.
    private val queue get() = PlayTimeSyncCacheRepository(RuntimeEnvironment.getApplication())

    private fun played(ms: Long, at: Long) = PlayerPlayTimeDelta("/g/a.chd", "A", "SLUS-1", null, ms, 1L, at)

    @Test
    fun `a batch stays with its id until it is confirmed`() = runBlocking {
        queue.add(played(5_000L, 10L))
        val first = requireNotNull(queue.beginUpload())
        queue.add(played(2_000L, 20L))

        val retry = requireNotNull(queue.beginUpload())
        assertEquals(first, retry)
        assertEquals(5_000L, retry.entries.single().durationMs)
        assertEquals(7_000L, queue.snapshotUnflushed().sumOf { it.durationMs })

        queue.completeUpload(first.id, 100L)
        val next = requireNotNull(queue.beginUpload())
        assertNotEquals(first.id, next.id)
        assertEquals(2_000L, next.entries.single().durationMs)
        // A late confirmation of the first batch does not remove the second.
        queue.completeUpload(first.id, 100L)
        assertEquals(next, queue.beginUpload())
        queue.completeUpload(next.id, 200L)
        assertNull(queue.beginUpload())
        assertEquals(200L, queue.getLastCloudSyncAtMs())
    }

    @Test
    fun `the pause grows with failures and ends with a success`() = runBlocking {
        assertEquals(0L, queue.getNextUploadAtMs())
        queue.recordUploadFailure(1_000L)
        assertEquals(61_000L, queue.getNextUploadAtMs())
        queue.recordUploadFailure(1_000L)
        assertEquals(121_000L, queue.getNextUploadAtMs())
        queue.completeUpload("any", 5_000L)
        assertEquals(0L, queue.getNextUploadAtMs())
        assertEquals(3_600_000L, playTimeUploadPauseMs(7))
        assertEquals(3_600_000L, playTimeUploadPauseMs(500))
    }
}
