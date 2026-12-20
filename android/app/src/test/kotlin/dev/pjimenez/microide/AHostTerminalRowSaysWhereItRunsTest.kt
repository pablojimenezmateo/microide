package dev.pjimenez.microide

import dev.pjimenez.microide.bridge.HostTerminal
import dev.pjimenez.microide.ui.label
import org.junit.Assert.assertEquals
import org.junit.Test

class AHostTerminalRowSaysWhereItRunsTest {
    private val row = HostTerminal(handle = 3, root = "/srv/app", cwd = "/srv/app/src", command = "vim", clients = 1, exited = false)

    @Test
    fun itNamesItsDirectoryAndWhatRunsInIt() {
        assertEquals("/srv/app/src · vim", row.label())
    }

    @Test
    fun aShellAtItsPromptShowsOnlyWhere() {
        assertEquals("/srv/app/src", row.copy(command = "").label())
    }

    @Test
    fun withoutAKnownDirectoryItShowsItsProjectRootAndAnEndedOneSaysSo() {
        assertEquals("/srv/app · ended", row.copy(cwd = "", command = "", exited = true).label())
    }
}
