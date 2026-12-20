package dev.pjimenez.microide.ui

import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import androidx.lifecycle.ViewModel
import dev.pjimenez.microide.bridge.TerminalNative
import dev.pjimenez.microide.ui.terminal.RetainedTerminal

class AppState : ViewModel() {
    private var stack: List<Screen> by mutableStateOf(listOf(Screen.Hosts))
    private val terminals = HashMap<Screen, RetainedTerminal>()
    val links = HostLinks()

    val screen: Screen get() = stack.last()
    val canGoBack: Boolean get() = stack.size > 1

    fun open(next: Screen) = moveTo(stack + next)

    fun back() {
        if (canGoBack) moveTo(stack.dropLast(1))
    }

    fun home() = moveTo(listOf(Screen.Hosts))

    private fun moveTo(next: List<Screen>) {
        stack = next
        for (owner in terminals.keys.filter { it !in next }) {
            terminals.remove(owner)?.let { TerminalNative.close(it.handle) }
        }
    }

    fun terminal(owner: Screen, open: () -> Long): RetainedTerminal? =
        terminals[owner] ?: open().takeIf { it != 0L }?.let { handle -> RetainedTerminal(handle).also { terminals[owner] = it } }

    override fun onCleared() {
        links.closeAll()
        terminals.values.forEach { TerminalNative.close(it.handle) }
        terminals.clear()
    }
}
