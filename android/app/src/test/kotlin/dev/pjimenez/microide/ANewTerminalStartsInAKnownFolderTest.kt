package dev.pjimenez.microide

import dev.pjimenez.microide.bridge.HostTerminal
import dev.pjimenez.microide.ui.StartFolder
import dev.pjimenez.microide.ui.endQuestion
import dev.pjimenez.microide.ui.name
import dev.pjimenez.microide.ui.savedCommandsFrom
import dev.pjimenez.microide.ui.startFolders
import dev.pjimenez.microide.ui.startedName
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test

class ANewTerminalStartsInAKnownFolderTest {
    private val row = HostTerminal(handle = 3, root = "/srv/app", cwd = "/srv/app/src", command = "vim", clients = 1, exited = false)

    @Test
    fun homeComesFirstThenEveryFolderTheHostKnowsOnce() {
        val folders = startFolders(
            served = listOf("/srv/docs", "/srv/app"),
            terminals = listOf(row, row.copy(handle = 4, root = "/srv/tools"), row.copy(handle = 5, root = "")),
        )
        assertEquals(
            listOf(StartFolder("", "Home"), StartFolder("/srv/app", "/srv/app"), StartFolder("/srv/docs", "/srv/docs"),
                StartFolder("/srv/tools", "/srv/tools")),
            folders,
        )
    }

    @Test
    fun aHostWithNoFoldersStillOffersHome() {
        assertEquals(listOf(StartFolder("", "Home")), startFolders(emptyList(), emptyList()))
    }

    @Test
    fun aStartedTerminalIsNamedByWhereAndWhat() {
        assertEquals("/srv/app · make -j8", startedName("/srv/app", "make -j8"))
        assertEquals("Home · Shell", startedName("", ""))
    }

    @Test
    fun theCloseQuestionNamesTheTerminalAndSaysItEndsForTheDesktopToo() {
        val question = endQuestion(row.name())
        assertTrue(question, question.contains("/srv/app · src · vim"))
        assertTrue(question, question.contains("the desktop"))
    }

    @Test
    fun savedCommandsAreTheNonEmptyLinesTrimmed() {
        assertEquals(listOf("make -j8", "htop"), savedCommandsFrom("  make -j8 \n\n htop\n"))
        assertEquals(emptyList<String>(), savedCommandsFrom(""))
    }
}
