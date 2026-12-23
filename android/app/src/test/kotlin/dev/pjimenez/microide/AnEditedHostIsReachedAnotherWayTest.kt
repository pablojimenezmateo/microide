package dev.pjimenez.microide

import dev.pjimenez.microide.bridge.Endpoint
import dev.pjimenez.microide.bridge.Host
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

class AnEditedHostIsReachedAnotherWayTest {
    private val target = Endpoint("10.0.0.1", 22, "dev", pinnedKey = "key")
    private val host = Host(id = "1", name = "build", target = target, jump = Endpoint("jump", 22, "dev", pinnedKey = "key"))

    @Test
    fun aNameACommandAndAKeyChangeNothing() {
        val typed = host.copy(name = "other", notesHub = true, commands = listOf("ls"), target = target.copy(pinnedKey = ""))
        assertTrue(host.isReachedLike(typed))
    }

    @Test
    fun theAddressPortUserAndJumpHostDo() {
        val moved = listOf(
            host.copy(target = target.copy(address = "10.0.0.2")),
            host.copy(target = target.copy(port = 23)),
            host.copy(target = target.copy(user = "root")),
            host.copy(jump = null),
            host.copy(jump = target),
        )
        moved.forEach { assertFalse(it.toString(), host.isReachedLike(it)) }
    }
}
