package dev.pjimenez.microide

import dev.pjimenez.microide.bridge.BridgeError
import dev.pjimenez.microide.ui.attempt
import kotlin.coroutines.cancellation.CancellationException
import org.junit.Assert.assertEquals
import org.junit.Assert.assertThrows
import org.junit.Test

class AnAttemptShowsItsFailureTest {
    @Test
    fun aSucceedingBlockGivesItsValue() {
        assertEquals("done", attempt({ "failed: $it" }) { "done" })
    }

    @Test
    fun aFailureReachesTheUserAsItsText() {
        assertEquals("failed: The host refused", attempt({ "failed: $it" }) { throw BridgeError("The host refused") })
        assertEquals("failed: IllegalStateException", attempt({ "failed: $it" }) { throw IllegalStateException() })
    }

    @Test
    fun aCancelledCoroutineStaysCancelled() {
        assertThrows(CancellationException::class.java) { attempt<Unit>({ error("shown: $it") }) { throw CancellationException("left the screen") } }
    }
}
