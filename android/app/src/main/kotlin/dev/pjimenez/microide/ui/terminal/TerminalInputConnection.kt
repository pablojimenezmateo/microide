package dev.pjimenez.microide.ui.terminal

import android.view.KeyEvent
import android.view.inputmethod.BaseInputConnection

const val MAX_DELETED_AT_ONCE = 1024

interface TerminalTyping {
    fun sendText(value: String)

    fun sendKey(keycode: Int, times: Int = 1)

    fun showComposing(value: String)
}

class ComposedText(private val terminal: TerminalTyping) {
    private var composing = ""

    fun compose(text: String) {
        composing = text
        terminal.showComposing(text)
    }

    fun composeRegion(start: Int, end: Int) {
        if (start == end) {
            finish()
        }
    }

    fun finish() = commit(composing)

    fun commit(text: String) {
        if (composing.isNotEmpty()) {
            composing = ""
            terminal.showComposing("")
        }
        if (text.isNotEmpty()) {
            terminal.sendText(text)
        }
    }

    fun delete(before: Int, after: Int) {
        press(KeyEvent.KEYCODE_DEL, before)
        press(KeyEvent.KEYCODE_FORWARD_DEL, after)
    }

    private fun press(keycode: Int, times: Int) {
        if (times > 0) {
            terminal.sendKey(keycode, minOf(times, MAX_DELETED_AT_ONCE))
        }
    }
}

class TerminalInputConnection(private val view: TerminalView) : BaseInputConnection(view, false) {
    private val text = ComposedText(view)

    override fun setComposingText(text: CharSequence, newCursorPosition: Int): Boolean {
        this.text.compose(text.toString())
        return true
    }

    override fun setComposingRegion(start: Int, end: Int): Boolean {
        text.composeRegion(start, end)
        return true
    }

    override fun finishComposingText(): Boolean {
        text.finish()
        return true
    }

    override fun commitText(text: CharSequence, newCursorPosition: Int): Boolean {
        this.text.commit(text.toString())
        return true
    }

    override fun deleteSurroundingText(beforeLength: Int, afterLength: Int): Boolean {
        text.delete(beforeLength, afterLength)
        return true
    }

    override fun deleteSurroundingTextInCodePoints(beforeLength: Int, afterLength: Int): Boolean {
        text.delete(beforeLength, afterLength)
        return true
    }

    override fun sendKeyEvent(event: KeyEvent): Boolean = view.dispatchKeyEvent(event) || super.sendKeyEvent(event)
}
