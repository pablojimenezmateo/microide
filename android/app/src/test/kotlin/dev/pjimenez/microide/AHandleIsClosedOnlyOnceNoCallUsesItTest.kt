package dev.pjimenez.microide

import dev.pjimenez.microide.bridge.CountedHandle
import java.util.Collections
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit
import kotlin.concurrent.thread
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test

class AHandleIsClosedOnlyOnceNoCallUsesItTest {
    private val closed = Collections.synchronizedList(ArrayList<Long>())
    private val handle = CountedHandle(9) { closed += it }

    @Test
    fun aCallInFlightKeepsTheHandleUntilItReturns() {
        val entered = CountDownLatch(1)
        val mayReturn = CountDownLatch(1)
        var closedDuringTheCall: List<Long>? = null
        var answer: String? = null
        val caller = thread {
            answer = handle.use({ "gone" }) {
                entered.countDown()
                mayReturn.await(10, TimeUnit.SECONDS)
                closedDuringTheCall = closed.toList()
                "answered by $it"
            }
        }
        assertTrue(entered.await(10, TimeUnit.SECONDS))

        handle.end()
        assertEquals("the call still uses the handle", emptyList<Long>(), closed)

        mayReturn.countDown()
        caller.join()
        assertEquals(emptyList<Long>(), closedDuringTheCall)
        assertEquals("answered by 9", answer)
        assertEquals(listOf(9L), closed)
    }

    @Test
    fun aCallAfterTheEndTouchesNothing() {
        handle.end()

        assertEquals("gone", handle.use({ "gone" }) { "called with a closed handle" })
        assertEquals(listOf(9L), closed)
    }
}
