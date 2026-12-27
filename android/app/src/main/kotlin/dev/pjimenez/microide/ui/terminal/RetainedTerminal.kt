package dev.pjimenez.microide.ui.terminal

import dev.pjimenez.microide.bridge.TerminalNative

class RetainedTerminal(val handle: Long, private val close: (Long) -> Unit = { TerminalNative.close(it) }) {
    var textSize = 0f
    private var views = 0
    private var ended = false
    private var closed = false

    fun hold() {
        views++
    }

    fun letGo() {
        views--
        closeWhenUnused()
    }

    fun end() {
        ended = true
        closeWhenUnused()
    }

    private fun closeWhenUnused() {
        if (ended && views == 0 && !closed) {
            closed = true
            close(handle)
        }
    }
}
