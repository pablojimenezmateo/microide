package dev.pjimenez.microide

import dev.pjimenez.microide.bridge.HostCancel
import dev.pjimenez.microide.bridge.untilLeft
import dev.pjimenez.microide.ui.handedOver
import java.util.Collections
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.cancelAndJoin
import kotlinx.coroutines.job
import kotlinx.coroutines.launch
import kotlinx.coroutines.runBlocking
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test

class LeavingEndsWhatTheHostWasAskedTest {
    private val events = Collections.synchronizedList(ArrayList<String>())
    private val cancelled = CountDownLatch(1)
    private val cancel = object : HostCancel {
        override val handle = 5L

        override fun cancel() {
            events += "cancel"
            cancelled.countDown()
        }

        override fun close() {
            events += "close"
        }
    }
    private val screen = CoroutineScope(Job())

    @Test
    fun aQuestionTheHostDoesNotAnswerIsCancelledWhenItsScreenIsLeft() = runBlocking {
        val asked = CountDownLatch(1)
        val asking = screen.launch {
            untilLeft(cancel) {
                asked.countDown()
                cancelled.await(5, TimeUnit.SECONDS)
            }
        }
        assertTrue(asked.await(10, TimeUnit.SECONDS))

        asking.cancelAndJoin()

        assertEquals("the native call was ended, and its cancel freed only after it returned", listOf("cancel", "close"), events)
    }

    @Test
    fun anAnsweredQuestionCancelsNothing() = runBlocking {
        assertEquals(12L, untilLeft(cancel) { it + 7 })
        assertEquals(listOf("close"), events)
    }

    @Test
    fun aLinkOpenedWhileItsScreenWasLeftIsClosedNotLost() = runBlocking {
        val opening = CountDownLatch(1)
        val mayOpen = CountDownLatch(1)
        val dropped = Collections.synchronizedList(ArrayList<String>())
        var adopted: String? = null
        val connecting = screen.launch {
            adopted = handedOver({
                opening.countDown()
                mayOpen.await(10, TimeUnit.SECONDS)
                "link"
            }, { dropped += it })
        }
        assertTrue(opening.await(10, TimeUnit.SECONDS))

        connecting.cancel()
        mayOpen.countDown()
        connecting.join()

        assertEquals(null, adopted)
        assertEquals(listOf("link"), dropped)
    }

    @Test
    fun aLinkThatOpensWithoutTheScreenEverWaitingIsClosedToo() = runBlocking {
        val dropped = ArrayList<String>()
        var adopted: String? = null
        screen.launch(Dispatchers.IO) {
            adopted = handedOver({ "link".also { coroutineContext.job.cancel() } }, { dropped += it })
        }.join()

        assertEquals(null, adopted)
        assertEquals(listOf("link"), dropped)
    }

    @Test
    fun aLinkOpenedOnItsScreenIsHandedOver() = runBlocking {
        val dropped = ArrayList<String>()
        assertEquals("link", handedOver({ "link" }, { dropped += it }))
        assertEquals(emptyList<String>(), dropped)
    }
}
