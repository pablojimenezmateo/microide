package dev.pjimenez.microide

import dev.pjimenez.microide.bridge.HostTerminal
import dev.pjimenez.microide.ui.groupedByRoot
import dev.pjimenez.microide.ui.heading
import dev.pjimenez.microide.ui.label
import org.junit.Assert.assertEquals
import org.junit.Test

class AHostTerminalRowSaysWhereItRunsTest {
    private val row = HostTerminal(handle = 3, root = "/srv/app", cwd = "/srv/app/src", command = "vim", clients = 1, exited = false)

    @Test
    fun itNamesItsDirectoryUnderItsFolderAndWhatRunsInIt() {
        assertEquals("src · vim", row.label())
    }

    @Test
    fun aShellAtItsPromptShowsOnlyWhere() {
        assertEquals("src", row.copy(command = "").label())
    }

    @Test
    fun aShellAtItsFolderIsAShellAndAnEndedOneSaysSo() {
        assertEquals("Shell · ended", row.copy(cwd = "/srv/app", command = "", exited = true).label())
    }

    @Test
    fun aDirectoryOutsideItsFolderIsShownWhole() {
        assertEquals("/srv/application · make", row.copy(cwd = "/srv/application", command = "make").label())
        assertEquals("/tmp", row.copy(root = "", cwd = "/tmp", command = "").label())
    }

    @Test
    fun terminalsAreGroupedByFolderNewestFirst() {
        val groups = listOf(
            row.copy(handle = 1),
            row.copy(handle = 2, root = "/srv/docs", cwd = "/srv/docs"),
            row.copy(handle = 5),
            row.copy(handle = 4, root = "", cwd = "/tmp"),
        ).groupedByRoot()
        assertEquals(listOf("/srv/app", "Home", "/srv/docs"), groups.map { it.heading() })
        assertEquals(listOf(5L, 1L), groups.first().rows.map { it.handle })
    }
}
