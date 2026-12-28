package io.github.zidell.givoice

import android.app.ApplicationExitInfo
import org.junit.Assert.*
import org.junit.Test
import java.io.IOException

class DiagnosticsTest {
    @Test fun transcriptDetailsAreExcludedByDefaultAndBoundToTheSelectedPeriod() {
        val now = Diagnostics.DAY
        val older = now - 3_600_000L
        val snapshot = Diagnostics.Snapshot(now, listOf(
            Entry(now, Event.STT_RESULT), Entry(older, Event.STT_RESULT), Entry(now, Event.INPUT)
        ), emptyList())
        val details = mapOf(now to Diagnostics.detail("크크크\n", "ㅋㅋㅋ"), older to "previous")
        assertFalse(snapshot.log(24).contains("raw="))
        assertFalse(snapshot.log(1, details).contains("previous"))
        assertTrue(snapshot.log(6, details).contains("previous"))
        assertEquals(1, snapshot.log(1, details).lines().count { "크크크" in it && "ㅋㅋㅋ" in it })
        assertFalse(Diagnostics.detail("가".repeat(512) + "end", "").contains("end"))
    }

    @Test fun filtersEventsAndExitsWithoutChangingTheSnapshot() {
        val hour = 3_600_000L
        val now = 25 * hour
        val snapshot = Diagnostics.Snapshot(now, listOf(
            Entry(now, Event.INPUT), Entry(now - hour, Event.START),
            Entry(now - 24 * hour, Event.STOP), Entry(now + 1, Event.FAILED)
        ), listOf(Entry(now - 6 * hour, Event.ANR)))
        assertTrue(snapshot.log(1).contains("window=1h events=1"))
        assertTrue(snapshot.log(6).contains("window=6h events=2"))
        assertTrue(snapshot.log(24).contains("window=24h events=3"))
        assertTrue(snapshot.log(24).endsWith("event=ANR"))
        assertTrue(snapshot.log(1).endsWith("event=INPUT"))
        assertTrue(snapshot.log(24).all { it.code < 128 })
    }

    @Test fun limitsRepeatedDeletionEventsBeforeWriting() {
        val throttle = EventThrottle()
        assertTrue(throttle.accept(Event.DELETE_KEY, 0))
        repeat(100) { assertFalse(throttle.accept(Event.DELETE_KEY, it * 75L)) }
        assertTrue(throttle.accept(Event.DELETE_TEXT, 10000))
        assertFalse(throttle.accept(Event.DELETE_KEY, 299999))
        assertTrue(throttle.accept(Event.DELETE_KEY, 300000))
    }

    @Test fun rejectsExpiredFutureAndUnrecognizedValues() {
        val now = Diagnostics.DAY + 100
        val raw = "99 START\n100 START\n101 STOP\n102 unrelated\n103 START extra\n${now + 1} FAILED"
        assertEquals(listOf(Entry(101, Event.STOP)), Diagnostics.recent(raw, now))
    }

    @Test fun keepsOnlyLatestEvents() {
        val raw = (1..300).joinToString("\n") { "$it INPUT" }
        val items = Diagnostics.recent(raw, 300)
        assertEquals(128, items.size)
        assertEquals(173L, items.first().time)
        assertEquals(300L, items.last().time)
    }

    @Test fun reportsOnlyCategorizedFailures() {
        assertEquals(Event.AUTH, Diagnostics.failure(ServiceFailure(401)))
        assertEquals(Event.LIMIT, Diagnostics.failure(ServiceFailure(429)))
        assertEquals(Event.SERVER, Diagnostics.failure(ServiceFailure(503)))
        assertEquals(Event.NETWORK, Diagnostics.failure(IOException("arbitrary private detail")))
        assertEquals(Event.FAILED, Diagnostics.failure(IllegalArgumentException("arbitrary private detail")))
    }

    @Test fun distinguishesAbnormalExitFromNormalStop() {
        assertEquals(Event.CRASH, Diagnostics.exit(ApplicationExitInfo.REASON_CRASH))
        assertEquals(Event.NATIVE, Diagnostics.exit(ApplicationExitInfo.REASON_CRASH_NATIVE))
        assertEquals(Event.ANR, Diagnostics.exit(ApplicationExitInfo.REASON_ANR))
        assertEquals(Event.MEMORY, Diagnostics.exit(ApplicationExitInfo.REASON_LOW_MEMORY))
        assertNull(Diagnostics.exit(ApplicationExitInfo.REASON_USER_REQUESTED))
    }
}
