package dev.pjimenez.microide

import dev.pjimenez.microide.ui.AppState
import dev.pjimenez.microide.ui.HostChanges
import dev.pjimenez.microide.ui.Screen
import java.io.IOException
import java.util.concurrent.CountDownLatch
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.cancelAndJoin
import kotlinx.coroutines.job
import kotlinx.coroutines.launch
import kotlinx.coroutines.runBlocking
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test

class AHostChangeIsFinishedAfterItsScreenIsLeftTest {
    private val done = mutableListOf<String>()
    private val app = CoroutineScope(SupervisorJob() + Dispatchers.Unconfined)
    private val changes = HostChanges(app, closeLink = { done += "close $it" }, relinkNotes = { done += "relink" })

    private val leave: () -> Unit = { done += "leave the page" }

    private fun whatIsLeftRunning(): List<Job> = app.coroutineContext.job.children.toList()

    @Test
    fun aScreenThatEndsWhileTheHostIsWrittenStillFinishesTheChange() = runBlocking {
        val writing = CountDownLatch(1)
        val mayFinish = CountDownLatch(1)
        val screen = CoroutineScope(Job() + Dispatchers.Unconfined)
        val tap = screen.launch {
            changes.make("build", endsLink = true, leave) {
                writing.countDown()
                mayFinish.await()
            }
        }
        writing.await()
        tap.cancel()
        mayFinish.countDown()
        tap.cancelAndJoin()
        whatIsLeftRunning().forEach { it.join() }
        assertEquals(listOf("relink", "close build", "leave the page"), done)
    }

    @Test
    fun aRenamedHostKeepsItsLink() = runBlocking {
        changes.make("build", endsLink = false, leave) { done += "write" }
        assertEquals(listOf("write", "relink", "leave the page"), done)
    }

    @Test
    fun aRefusedWriteReachesTheScreenAndChangesNothingElse() = runBlocking {
        val refused = runCatching { changes.make("build", endsLink = true, leave) { throw IOException("full") } }
        assertTrue(refused.exceptionOrNull() is IOException)
        assertEquals(emptyList<String>(), done)
    }

    @Test
    fun aSecondTapWhileTheHostIsWrittenWritesNothing() = runBlocking {
        val mayFinish = CountDownLatch(1)
        val first = launch(Dispatchers.Unconfined) {
            changes.make(null, endsLink = false, leave) {
                mayFinish.await()
                done += "write"
            }
        }
        val isRunning = changes.isRunning
        val second = launch(Dispatchers.Unconfined) { changes.make(null, endsLink = false, leave) { done += "write again" } }
        mayFinish.countDown()
        first.join()
        second.join()
        assertTrue("Save shows that it is running", isRunning)
        assertEquals(listOf("write", "relink", "leave the page"), done)
        assertTrue("until the host is written", !changes.isRunning)
    }

    @Test
    fun aPageThatWasLeftMeanwhileTakesNoOtherPageWithIt() {
        val state = AppState()
        state.open(Screen.HostDetail("build"))
        state.open(Screen.EditHost("build"))
        state.leave(Screen.EditHost("build"))
        assertEquals(Screen.HostDetail("build"), state.screen)
        state.leave(Screen.EditHost("build"))
        assertEquals(Screen.HostDetail("build"), state.screen)
        state.open(Screen.Notes(""))
        state.leaveHost("build")
        assertEquals("only the pages of the removed host go", Screen.Notes(""), state.screen)
        state.back()
        assertEquals(Screen.Hosts, state.screen)
    }
}
