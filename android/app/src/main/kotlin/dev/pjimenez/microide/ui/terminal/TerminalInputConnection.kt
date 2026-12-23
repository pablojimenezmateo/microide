package dev.pjimenez.microide.ui.terminal

import android.view.KeyEvent
import android.view.inputmethod.BaseInputConnection

class TerminalInputConnection(private val view: TerminalView) : BaseInputConnection(view, false) {
    private var composing = ""

    override fun setComposingText(text: CharSequence, newCursorPosition: Int): Boolean {
        composing = text.toString()
        return true
    }

    override fun setComposingRegion(start: Int, end: Int): Boolean = true

    override fun finishComposingText(): Boolean {
        send(composing)
        return true
    }

    override fun commitText(text: CharSequence, newCursorPosition: Int): Boolean {
        send(text.toString())
        return true
    }

    override fun deleteSurroundingText(beforeLength: Int, afterLength: Int): Boolean {
        repeat(beforeLength) { view.sendKey(KeyEvent.KEYCODE_DEL) }
        repeat(afterLength) { view.sendKey(KeyEvent.KEYCODE_FORWARD_DEL) }
        return true
    }

    private fun send(text: String) {
        composing = ""
        if (text.isNotEmpty()) {
            view.sendText(text)
        }
    }
}
