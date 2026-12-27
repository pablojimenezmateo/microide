package dev.pjimenez.microide

import dev.pjimenez.microide.ui.terminal.RetainedTerminal
import org.junit.Assert.assertEquals
import org.junit.Test

class ATerminalIsClosedOnlyOnceNoViewShowsItTest {
    private val closed = ArrayList<Long>()
    private val terminal = RetainedTerminal(7) { closed += it }

    @Test
    fun endedWithNoViewItIsClosedAtOnce() {
        terminal.end()

        assertEquals(listOf(7L), closed)
    }

    @Test
    fun endedWhileAViewShowsItItIsClosedWhenTheViewLetsGo() {
        terminal.hold()

        terminal.end()
        assertEquals("the view still reads the terminal", emptyList<Long>(), closed)

        terminal.letGo()
        assertEquals(listOf(7L), closed)
    }

    @Test
    fun aViewThatLetsGoLeavesATerminalItsScreenStillOwnsOpenForTheNextView() {
        terminal.hold()
        terminal.letGo()
        terminal.hold()

        assertEquals(emptyList<Long>(), closed)

        terminal.end()
        terminal.letGo()
        assertEquals(listOf(7L), closed)
    }

    @Test
    fun itIsClosedOnce() {
        terminal.hold()
        terminal.hold()
        terminal.end()
        terminal.end()
        terminal.letGo()
        assertEquals("the second view still reads it", emptyList<Long>(), closed)

        terminal.letGo()
        terminal.end()
        assertEquals(listOf(7L), closed)
    }
}
