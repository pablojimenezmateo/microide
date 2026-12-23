package dev.pjimenez.microide

import android.view.KeyCharacterMap
import android.view.KeyEvent
import dev.pjimenez.microide.ui.terminal.HardwareKeys
import dev.pjimenez.microide.ui.terminal.KeyAction
import org.junit.Assert.assertEquals
import org.junit.Test

private const val ALT_GR = KeyEvent.META_ALT_ON or KeyEvent.META_ALT_RIGHT_ON
private const val LEFT_ALT = KeyEvent.META_ALT_ON or KeyEvent.META_ALT_LEFT_ON
private const val CTRL = KeyEvent.META_CTRL_ON or KeyEvent.META_CTRL_LEFT_ON
private const val ACUTE = 0xB4
private const val GRAVE = 0x60

class AHardwareKeyTypesWhatItsLayoutSaysTest {
    private val keys = HardwareKeys { accent, character ->
        when {
            character == ' '.code -> accent
            accent == ACUTE && character == 'e'.code -> 'é'.code
            else -> 0
        }
    }

    private val germanQ = { meta: Int -> if (meta and KeyEvent.META_ALT_RIGHT_ON != 0) '@'.code else 'q'.code }

    private fun plain(character: Char) = { _: Int -> character.code }

    private fun accent(character: Int) = { _: Int -> character or KeyCharacterMap.COMBINING_ACCENT }

    private fun press(meta: Int, character: Char, base: Char) = KeyAction.Press(meta, character.code, base.code)

    @Test
    fun altGrTypesTheThirdCharacterAndIsNotAlt() {
        assertEquals(press(0, '@', 'q'), keys.press(ALT_GR, germanQ))
        assertEquals(press(CTRL, '@', 'q'), keys.press(ALT_GR or CTRL, germanQ))
        assertEquals("the left Alt stays Alt", press(LEFT_ALT, 'q', 'q'), keys.press(LEFT_ALT, germanQ))
        assertEquals(press(LEFT_ALT, '@', 'q'), keys.press(ALT_GR or LEFT_ALT, germanQ))
        assertEquals("without a third character the right Alt is Alt", press(ALT_GR, 'x', 'x'), keys.press(ALT_GR, plain('x')))
    }

    @Test
    fun anAccentJoinsTheNextCharacter() {
        assertEquals(KeyAction.AccentHeld, keys.press(0, accent(ACUTE)))
        assertEquals(KeyAction.Text("é"), keys.press(0, plain('e')))
        assertEquals("it is used once", press(0, 'e', 'e'), keys.press(0, plain('e')))
        keys.press(0, accent(ACUTE))
        assertEquals(KeyAction.Text("´"), keys.press(0, plain(' ')))
        keys.press(0, accent(ACUTE))
        assertEquals("what does not join comes after it", KeyAction.Text("´x"), keys.press(0, plain('x')))
    }

    @Test
    fun twoAccentsAndCommandsLoseNothingTyped() {
        keys.press(0, accent(ACUTE))
        assertEquals(KeyAction.Text("´"), keys.press(0, accent(ACUTE)))
        assertEquals(press(0, 'e', 'e'), keys.press(0, plain('e')))
        keys.press(0, accent(ACUTE))
        assertEquals(KeyAction.Text("´"), keys.press(0, accent(GRAVE)))
        assertEquals(KeyAction.Text("`x"), keys.press(0, plain('x')))
        keys.press(0, accent(ACUTE))
        assertEquals("a command drops the accent", press(CTRL, 'c', 'c'), keys.press(CTRL, plain('c')))
        assertEquals(press(0, 'e', 'e'), keys.press(0, plain('e')))
    }
}
