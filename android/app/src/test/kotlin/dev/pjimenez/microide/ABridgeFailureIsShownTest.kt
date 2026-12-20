package dev.pjimenez.microide

import dev.pjimenez.microide.bridge.BridgeError
import dev.pjimenez.microide.bridge.Endpoint
import dev.pjimenez.microide.bridge.Host
import dev.pjimenez.microide.ui.EditTarget
import dev.pjimenez.microide.ui.Loaded
import dev.pjimenez.microide.ui.editTarget
import dev.pjimenez.microide.ui.load
import org.junit.Assert.assertEquals
import org.junit.Test

class ABridgeFailureIsShownTest {
    private val host = Host(id = "h1", name = "build", target = Endpoint("10.0.2.2", 22, "dev"))
    private val unreadable: () -> List<Host> = { throw BridgeError("The hosts file could not be read") }

    @Test
    fun aFailedReadIsItsTextNeverAnEmptyAnswer() {
        assertEquals(Loaded.Failed("The hosts file could not be read"), load(unreadable))
        assertEquals(Loaded.Ready(emptyList<Host>()), load { emptyList<Host>() })
    }

    @Test
    fun editingAHostTellsAFailedReadFromAHostThatIsGone() {
        assertEquals(EditTarget.Failed("The hosts file could not be read"), editTarget("h1", unreadable))
        assertEquals(EditTarget.Gone, editTarget("h1") { emptyList() })
        assertEquals(EditTarget.Existing(host), editTarget("h1") { listOf(host) })
    }

    @Test
    fun addingAHostReadsNothing() {
        assertEquals(EditTarget.New, editTarget(null, unreadable))
    }
}
