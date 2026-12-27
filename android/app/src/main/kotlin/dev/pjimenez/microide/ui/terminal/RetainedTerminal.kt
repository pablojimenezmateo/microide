package dev.pjimenez.microide.ui.terminal

import dev.pjimenez.microide.bridge.CountedHandle
import dev.pjimenez.microide.bridge.TerminalNative

class RetainedTerminal(val handle: Long, close: (Long) -> Unit = { TerminalNative.close(it) }) {
    var textSize = 0f
    private val views = CountedHandle(handle, close)

    fun hold() {
        views.hold()
    }

    fun letGo() = views.letGo()

    fun end() = views.end()
}
