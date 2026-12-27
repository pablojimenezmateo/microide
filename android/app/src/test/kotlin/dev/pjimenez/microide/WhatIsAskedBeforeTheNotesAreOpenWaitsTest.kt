package dev.pjimenez.microide

import androidx.compose.runtime.snapshots.Snapshot
import dev.pjimenez.microide.ui.AppState
import dev.pjimenez.microide.ui.Loaded
import dev.pjimenez.microide.ui.OnceOpen
import dev.pjimenez.microide.ui.Screen
import dev.pjimenez.microide.ui.Shared
import java.io.IOException
import kotlinx.coroutines.CoroutineStart
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.async
import kotlinx.coroutines.runBlocking
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

class WhatIsAskedBeforeTheNotesAreOpenWaitsTest {
    private val notes = OnceOpen<String>(Dispatchers.Unconfined)

    @Test
    fun aQuestionIsAnsweredOnceTheNotesAreOpen() = runBlocking {
        val asked = async(start = CoroutineStart.UNDISPATCHED) { notes.ask { "$it answered" } }
        notes.end(Loaded.Ready("notes"))
        assertEquals(Loaded.Ready("notes answered"), asked.await())
        assertEquals("notes", notes.opened)
    }

    @Test
    fun aQuestionIsToldWhyTheNotesDidNotOpen() = runBlocking {
        val asked = async(start = CoroutineStart.UNDISPATCHED) { notes.ask { it } }
        notes.end(Loaded.Failed("no space"))
        assertEquals(Loaded.Failed("no space"), asked.await())
        notes.begin()
        val again = async(start = CoroutineStart.UNDISPATCHED) { notes.ask { it } }
        notes.end(Loaded.Ready("notes"))
        assertEquals("a second try to open is waited for", Loaded.Ready("notes"), again.await())
    }

    @Test
    fun aQuestionThatFailsSaysWhy() = runBlocking {
        notes.end(Loaded.Ready("notes"))
        assertEquals(Loaded.Failed("gone"), notes.ask<Unit> { throw IOException("gone") })
    }

    @Test
    fun aShareThatWasAddedOpensItsNoteOnlyWhereItsPageStillIs() {
        val shown = AppState()
        shown.open(Screen.Notes(""))
        shown.share(Shared("a line", emptyList()))
        shown.sharedInto("n.md")
        assertEquals(Screen.Note("n.md"), shown.screen)
        assertNull(shown.shared)

        val left = AppState()
        left.share(Shared("a line", emptyList()))
        left.back()
        left.sharedInto("n.md")
        assertEquals("the page that was left stays left", Screen.Hosts, left.screen)
        assertNull(left.shared)
    }

    @Test
    fun aSecondShareIsShownInPlaceOfTheOneThatWaits() {
        val state = AppState()
        state.share(Shared("first", emptyList()))
        val read = ArrayList<Any>()
        Snapshot.observe(readObserver = { read.add(it) }) { state.shared }
        val written = ArrayList<Any>()
        Snapshot.sendApplyNotifications()
        val watching = Snapshot.registerApplyObserver { changed, _ -> written.addAll(changed) }
        try {
            state.share(Shared("second", emptyList()))
            Snapshot.sendApplyNotifications()
        } finally {
            watching.dispose()
        }
        assertTrue("the page that shows the share is told of the next one", read.any { it in written })
        assertEquals("second", state.shared?.text)
    }
}
