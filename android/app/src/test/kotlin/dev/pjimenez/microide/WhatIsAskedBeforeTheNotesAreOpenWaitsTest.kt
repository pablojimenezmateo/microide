package dev.pjimenez.microide

import dev.pjimenez.microide.ui.Loaded
import dev.pjimenez.microide.ui.OnceOpen
import java.io.IOException
import kotlinx.coroutines.CoroutineStart
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.async
import kotlinx.coroutines.runBlocking
import org.junit.Assert.assertEquals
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
}
