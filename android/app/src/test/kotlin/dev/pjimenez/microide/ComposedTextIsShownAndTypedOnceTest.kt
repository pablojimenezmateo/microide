package dev.pjimenez.microide

import android.view.KeyEvent
import dev.pjimenez.microide.ui.terminal.ComposedText
import dev.pjimenez.microide.ui.terminal.MAX_DELETED_AT_ONCE
import dev.pjimenez.microide.ui.terminal.TerminalTyping
import org.junit.Assert.assertEquals
import org.junit.Test

class ComposedTextIsShownAndTypedOnceTest {
    private val seen = ArrayList<String>()
    private val keyboard = ComposedText(
        object : TerminalTyping {
            override fun sendText(value: String) {
                seen += "sent $value"
            }

            override fun sendKey(keycode: Int, times: Int) {
                seen += "key $keycode x$times"
            }

            override fun showComposing(value: String) {
                seen += "shown [$value]"
            }
        },
    )

    @Test
    fun whatIsBeingComposedIsShownAndTheChosenTextIsTypedOnce() {
        keyboard.compose("n")
        keyboard.compose("ni")
        keyboard.commit("你")
        keyboard.finish()
        assertEquals(listOf("shown [n]", "shown [ni]", "shown []", "sent 你"), seen)
    }

    @Test
    fun composedTextFinishedWithoutAChoiceIsTypedOnce() {
        keyboard.compose("abc")
        keyboard.finish()
        keyboard.finish()
        assertEquals(listOf("shown [abc]", "shown []", "sent abc"), seen)
    }

    @Test
    fun anEmptyRegionFinishesWhatIsComposedAndAnotherKeepsIt() {
        keyboard.compose("abc")
        keyboard.composeRegion(0, 3)
        assertEquals("the same word is composed on", listOf("shown [abc]"), seen)
        keyboard.composeRegion(3, 3)
        keyboard.compose("d")
        assertEquals(listOf("shown [abc]", "shown []", "sent abc", "shown [d]"), seen)
    }

    @Test
    fun textTypedWithoutComposingShowsNothing() {
        keyboard.commit("x")
        assertEquals(listOf("sent x"), seen)
    }

    @Test
    fun aDeletionIsOneBatchOfKeysEachWay() {
        keyboard.delete(3, 2)
        keyboard.delete(0, 0)
        assertEquals(listOf("key ${KeyEvent.KEYCODE_DEL} x3", "key ${KeyEvent.KEYCODE_FORWARD_DEL} x2"), seen)
    }

    @Test
    fun aKeyboardThatDeletesEverythingDoesNotHoldTheScreen() {
        keyboard.delete(Int.MAX_VALUE, 0)
        assertEquals(listOf("key ${KeyEvent.KEYCODE_DEL} x$MAX_DELETED_AT_ONCE"), seen)
    }
}
