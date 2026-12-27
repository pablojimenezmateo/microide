package dev.pjimenez.microide.ui.terminal

import android.view.KeyCharacterMap
import android.view.KeyEvent
import dev.pjimenez.microide.bridge.TerminalNative

sealed interface KeyAction {
    data object AccentHeld : KeyAction

    data class Text(val text: String) : KeyAction

    data class Press(val metaState: Int, val character: Int, val base: Int, val typedBefore: String = "") : KeyAction
}

private const val COMMAND_MODIFIERS = KeyEvent.META_CTRL_MASK or KeyEvent.META_ALT_MASK or KeyEvent.META_META_MASK
private const val ALT_GR = KeyEvent.META_ALT_ON or KeyEvent.META_ALT_RIGHT_ON

private fun codePoints(vararg points: Int): String = String(points, 0, points.size)

fun withHeldShift(metaState: Int, held: TerminalKeyState): Int =
    if ((held.armed or held.locked) and TerminalNative.MODIFIER_SHIFT != 0) metaState or KeyEvent.META_SHIFT_ON else metaState

fun pressed(metaState: Int, characterFor: (Int) -> Int): KeyAction.Press {
    val typing = metaState and COMMAND_MODIFIERS.inv()
    val character = characterFor(typing)
    val base = characterFor(0)
    if (metaState and KeyEvent.META_ALT_RIGHT_ON != 0) {
        val third = characterFor(typing or ALT_GR)
        if (third != 0 && third != character) {
            val leftAlt = if (metaState and KeyEvent.META_ALT_LEFT_ON != 0) KeyEvent.META_ALT_ON else 0
            return KeyAction.Press((metaState and ALT_GR.inv()) or leftAlt, third, base)
        }
    }
    return KeyAction.Press(metaState, character, base)
}

class HardwareKeys(private val combine: (accent: Int, character: Int) -> Int = KeyCharacterMap::getDeadChar) {
    private var accent = 0

    val heldAccent: String get() = if (accent != 0) codePoints(accent) else ""

    fun press(metaState: Int, characterFor: (Int) -> Int): KeyAction {
        val key = pressed(metaState, characterFor)
        val held = accent
        accent = 0
        val isAccent = key.character and KeyCharacterMap.COMBINING_ACCENT != 0
        val character = key.character and KeyCharacterMap.COMBINING_ACCENT_MASK
        val isCommand = key.metaState and COMMAND_MODIFIERS != 0
        return when {
            isAccent && !isCommand -> accentPressed(held, character)
            held == 0 -> key.copy(character = character)
            isCommand || character == 0 -> key.copy(character = character, typedBefore = codePoints(held))
            else -> KeyAction.Text(combine(held, character).let { if (it != 0) codePoints(it) else codePoints(held, character) })
        }
    }

    private fun accentPressed(held: Int, pressed: Int): KeyAction {
        if (held == pressed) {
            return KeyAction.Text(codePoints(held))
        }
        accent = pressed
        return if (held == 0) KeyAction.AccentHeld else KeyAction.Text(codePoints(held))
    }
}
