package dev.pjimenez.microide

import dev.pjimenez.microide.bridge.BlockedNote
import dev.pjimenez.microide.bridge.KeptTwice
import dev.pjimenez.microide.bridge.NotesState
import dev.pjimenez.microide.bridge.NotesStatus
import dev.pjimenez.microide.ui.headline
import dev.pjimenez.microide.ui.heldDeletesQuestion
import dev.pjimenez.microide.ui.message
import dev.pjimenez.microide.ui.theme.Tone
import dev.pjimenez.microide.ui.warnings
import org.junit.Assert.assertEquals
import org.junit.Test

class TheNotesStatusSaysWhatHappensTest {
    @Test
    fun eachStateHasItsLine() {
        assertEquals("Syncing with desk…" to Tone.Muted, NotesStatus(NotesState.Syncing, "desk").headline())
        assertEquals("Synced with desk." to Tone.Ready, NotesStatus(NotesState.Synced, "desk").headline())
        assertEquals("1 change waits to reach desk." to Tone.Muted, NotesStatus(NotesState.Synced, "desk", waiting = 1).headline())
        assertEquals("2 changes wait to reach desk." to Tone.Muted, NotesStatus(NotesState.Synced, "desk", waiting = 2).headline())
        assertEquals(
            "Offline: Connection refused. Your notes are on this phone; changes sync later." to Tone.Warning,
            NotesStatus(NotesState.Offline, "desk", reason = "Connection refused").headline(),
        )
        assertEquals("Not syncing: No such host." to Tone.Error, NotesStatus(NotesState.Stopped, "desk", reason = "No such host").headline())
    }

    @Test
    fun aHealthyLinkWarnsAboutNothing() {
        assertEquals(emptyList<String>(), NotesStatus(NotesState.Synced, "desk").warnings())
    }

    @Test
    fun aRefusedSaveNamesItsNote() {
        val status = NotesStatus(NotesState.Synced, "desk", blocked = listOf(BlockedNote("Work/plan.md", "Permission denied")))
        assertEquals(listOf("plan could not be saved on desk: Permission denied."), status.warnings())
    }

    @Test
    fun aNoteThatWasNotUpdatedIsCountedWithTheReason() {
        val reason = "plan.md: cannot write in /data/notes/.history"
        assertEquals(
            listOf("1 note was not updated from the hub, because the text here could not be kept first: $reason."),
            NotesStatus(NotesState.Synced, "desk", unkeptVersions = 1, unkeptVersionError = reason).warnings(),
        )
        assertEquals(
            listOf("3 notes were not updated from the hub, because the text here could not be kept first: $reason."),
            NotesStatus(NotesState.Synced, "desk", unkeptVersions = 3, unkeptVersionError = reason).warnings(),
        )
    }

    @Test
    fun aHubThatRefusesToReportChangesIsTold() {
        assertEquals(
            listOf("The hub refused to report changes made there: no more watches. They arrive only when notes sync connects again."),
            NotesStatus(NotesState.Synced, "desk", changesRefused = "no more watches").warnings(),
        )
    }

    @Test
    fun aHeldDeletionAndACopyAreAskedAndToldLikeOnTheDesktop() {
        assertEquals("The hub removed 40 notes at once. Remove them here too?", heldDeletesQuestion(40))
        assertEquals(
            "This phone and the hub both changed plan. The hub's text is in the note; this phone's is in plan (copy).",
            KeptTwice("Work/plan.md", "Work/plan (copy).md").message(),
        )
    }
}
