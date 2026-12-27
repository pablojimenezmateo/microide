package dev.pjimenez.microide

import dev.pjimenez.microide.ui.LinkStep
import dev.pjimenez.microide.ui.linkStep
import org.junit.Assert.assertEquals
import org.junit.Test

class AStoppedAppHoldsNoNotesLinkTest {
    @Test
    fun onTheScreenTheLinkIsKeptWhateverTheSyncDoes() {
        assertEquals(LinkStep.Keep, linkStep(shown = true, linked = true, syncIsOver = true))
        assertEquals(LinkStep.Keep, linkStep(shown = true, linked = true, syncIsOver = false))
    }

    @Test
    fun offTheScreenTheLinkIsKeptOnlyUntilItsSyncIsOver() {
        assertEquals(LinkStep.Keep, linkStep(shown = false, linked = true, syncIsOver = false))
        assertEquals(LinkStep.Drop, linkStep(shown = false, linked = true, syncIsOver = true))
    }

    @Test
    fun aLinkThatIsGoneIsNotDroppedAgain() {
        assertEquals(LinkStep.Keep, linkStep(shown = false, linked = false, syncIsOver = true))
        assertEquals(LinkStep.Keep, linkStep(shown = false, linked = false, syncIsOver = false))
    }

    @Test
    fun backOnTheScreenTheNotesAreLinkedAgain() {
        assertEquals(LinkStep.Relink, linkStep(shown = true, linked = false, syncIsOver = true))
        assertEquals(LinkStep.Relink, linkStep(shown = true, linked = false, syncIsOver = false))
    }
}
