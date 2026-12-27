package dev.pjimenez.microide

import android.view.KeyCharacterMap
import android.view.KeyEvent
import dev.pjimenez.microide.ui.terminal.HardwareKeys
import dev.pjimenez.microide.bridge.TerminalNative
import dev.pjimenez.microide.ui.terminal.KeyAction
import dev.pjimenez.microide.ui.terminal.TerminalKeyState
import dev.pjimenez.microide.ui.terminal.withHeldShift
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
        assertEquals("´", keys.heldAccent)
        assertEquals("an accent is typed before the command it cannot join", KeyAction.Press(CTRL, 'c'.code, 'c'.code, "´"), keys.press(CTRL, plain('c')))
        assertEquals("", keys.heldAccent)
        assertEquals(press(0, 'e', 'e'), keys.press(0, plain('e')))
        keys.press(0, accent(ACUTE))
        assertEquals("and before a key that types nothing", KeyAction.Press(0, 0, 0, "´"), keys.press(0) { 0 })
        assertEquals(press(0, 'e', 'e'), keys.press(0, plain('e')))
    }

    @Test
    fun shiftHeldOnTheKeyRowShiftsWhatTheLayoutSays() {
        val one = { meta: Int -> if (meta and KeyEvent.META_SHIFT_ON != 0) '!'.code else '1'.code }
        val armed = TerminalKeyState(armed = TerminalNative.MODIFIER_SHIFT)
        val locked = TerminalKeyState(locked = TerminalNative.MODIFIER_SHIFT)
        assertEquals(press(KeyEvent.META_SHIFT_ON, '!', '1'), keys.press(withHeldShift(0, armed), one))
        assertEquals(press(KeyEvent.META_SHIFT_ON, '!', '1'), keys.press(withHeldShift(0, locked), one))
        assertEquals(press(0, '1', '1'), keys.press(withHeldShift(0, TerminalKeyState(armed = TerminalNative.MODIFIER_CTRL)), one))
    }
}
