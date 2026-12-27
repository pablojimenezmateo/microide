package dev.pjimenez.microide

import dev.pjimenez.microide.bridge.Endpoint
import dev.pjimenez.microide.bridge.Host
import dev.pjimenez.microide.bridge.KeyKind
import dev.pjimenez.microide.bridge.NotesState
import dev.pjimenez.microide.bridge.NotesStatus
import dev.pjimenez.microide.bridge.SavedKey
import dev.pjimenez.microide.sync.ScheduleStep
import dev.pjimenez.microide.sync.countsAsWifi
import dev.pjimenez.microide.sync.periodicSyncIsWanted
import dev.pjimenez.microide.sync.scheduleStep
import dev.pjimenez.microide.ui.BackgroundSync
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

class PeriodicSyncIsScheduledOnlyWhenItCanSyncTest {
    private val plain = Host(name = "desk", target = Endpoint("192.0.2.10", user = "me"))
    private val hub = plain.copy(notesHub = true)
    private val key = SavedKey("ssh-ed25519 AAAA", "microide.background")
    private val bothKeys = mapOf(KeyKind.Terminal to key, KeyKind.Background to key)

    @Test
    fun itIsWantedWithTheSettingOnAHubAndTheBackgroundKey() {
        assertTrue(periodicSyncIsWanted(true, listOf(plain, hub), bothKeys))
    }

    @Test
    fun withTheSettingOffNothingIsScheduled() {
        assertFalse(periodicSyncIsWanted(false, listOf(hub), bothKeys))
    }

    @Test
    fun withoutAHubOrTheBackgroundKeyNothingWakesThePhone() {
        assertFalse(periodicSyncIsWanted(true, listOf(plain), bothKeys))
        assertFalse(periodicSyncIsWanted(true, emptyList(), bothKeys))
        assertFalse(periodicSyncIsWanted(true, listOf(hub), mapOf(KeyKind.Terminal to key, KeyKind.Background to null)))
    }

    @Test
    fun aScheduledJobIsLeftSoItsHourIsNotStartedAgain() {
        assertEquals(ScheduleStep.Leave, scheduleStep(wanted = true, scheduled = true))
        assertEquals(ScheduleStep.Schedule, scheduleStep(wanted = true, scheduled = false))
        assertEquals(ScheduleStep.Cancel, scheduleStep(wanted = false, scheduled = true))
        assertEquals(ScheduleStep.Leave, scheduleStep(wanted = false, scheduled = false))
    }

    @Test
    fun onlyUnmeteredWifiCountsAsWifi() {
        assertTrue(countsAsWifi(overWifi = true, metered = false))
        assertFalse(countsAsWifi(overWifi = true, metered = true))
        assertFalse(countsAsWifi(overWifi = false, metered = false))
    }

    @Test
    fun aBackgroundSyncIsOverOnceItsLinkSettles() {
        val run = BackgroundSync {}
        assertFalse("the status of the link before is not this run's", run.isOver(null, NotesStatus(NotesState.Synced, "desk")))
        run.linked = true
        assertFalse(run.isOver(null, NotesStatus(NotesState.Syncing, "desk")))
        assertTrue(run.isOver(null, NotesStatus(NotesState.Synced, "desk")))
        assertTrue(run.isOver(null, NotesStatus(NotesState.Offline, "desk")))
        assertTrue(run.isOver(null, NotesStatus(NotesState.Stopped, "desk")))
        assertTrue("a link that could not be made ends it", run.isOver("No host is the notes hub", null))
    }
}
