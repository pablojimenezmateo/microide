package dev.pjimenez.microide

import androidx.lifecycle.SavedStateHandle
import dev.pjimenez.microide.ui.AppState
import dev.pjimenez.microide.ui.Screen
import dev.pjimenez.microide.ui.Shared
import dev.pjimenez.microide.ui.kept
import dev.pjimenez.microide.ui.screenFrom
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

class ThePlaceOutlivesTheAppTest {
    private var kept = SavedStateHandle()
    private val before = AppState(kept)

    private fun afterAndroidEndedTheApp(): AppState {
        kept = SavedStateHandle(kept.keys().associateWith { kept.get<Any?>(it) })
        return AppState(kept)
    }

    @Test
    fun aRemindedNoteIsOpenedOnceOverWhatIsShown() {
        before.open(Screen.Notes(""))
        before.openNote("plan.md")
        before.openNote("plan.md")
        assertEquals(Screen.Note("plan.md"), before.screen)
        before.back()
        assertEquals(Screen.Notes(""), before.screen)
    }

    @Test
    fun everyScreenThatCanBeShownAgainComesBackAsItWas() {
        val screens = listOf(
            Screen.Hosts,
            Screen.Keys,
            Screen.Notes(""),
            Screen.Notes("work/plans"),
            Screen.NotesSync,
            Screen.DeletedNotes,
            Screen.Note("work/a note.md"),
            Screen.ShareTo,
            Screen.NoteEditor("line\nbreak 🌱.md"),
            Screen.NotesEntry("work", folder = true),
            Screen.NotesEntry("work/n.md", folder = false),
            Screen.EditHost(null),
            Screen.EditHost("ab12"),
            Screen.HostDetail("ab12"),
            Screen.Recording,
        )
        assertEquals(screens, screens.map { screenFrom(it.kept()!!) })
    }

    @Test
    fun aTerminalIsNotOpenedOrStartedAgainByItself() {
        val terminals = listOf(
            Screen.HostTerminal("ab12", 3, "Home"),
            Screen.NewTerminal("ab12"),
            Screen.StartedTerminal("ab12", "/srv", "make deploy"),
        )
        assertEquals(listOf(null, null, null), terminals.map { it.kept() })
        assertEquals(null, screenFrom("something a later version kept"))
    }

    @Test
    fun theAppOpensWhereItWasWithTheWayBack() {
        before.open(Screen.Notes(""))
        before.open(Screen.Notes("work"))
        before.open(Screen.NoteEditor("work/n.md"))

        val after = afterAndroidEndedTheApp()

        assertEquals(Screen.NoteEditor("work/n.md"), after.screen)
        after.back()
        assertEquals(Screen.Notes("work"), after.screen)
        after.back()
        after.back()
        assertEquals(Screen.Hosts, after.screen)
        assertFalse(after.canGoBack)
    }

    @Test
    fun aTerminalThatWasShownLeavesItsHostsPage() {
        before.open(Screen.HostDetail("ab12"))
        before.open(Screen.HostTerminal("ab12", 3, "Home"))

        assertEquals(Screen.HostDetail("ab12"), afterAndroidEndedTheApp().screen)
    }

    @Test
    fun aShareThatWasBeingPlacedIsAskedForAgain() {
        before.open(Screen.Notes(""))
        before.share(Shared("a line", emptyList()))
        assertFalse("the share is in hand", before.awaitsShared)

        val after = afterAndroidEndedTheApp()

        assertEquals(Screen.ShareTo, after.screen)
        assertTrue(after.awaitsShared)
        after.share(Shared("a line", emptyList()))
        assertFalse(after.awaitsShared)
        after.sharedInto("quick.md")
        assertFalse("a share that was placed is not asked for again", afterAndroidEndedTheApp().awaitsShared)
    }
}
