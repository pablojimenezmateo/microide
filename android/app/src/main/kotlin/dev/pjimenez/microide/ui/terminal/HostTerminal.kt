package dev.pjimenez.microide.ui.terminal

import androidx.compose.runtime.Composable
import dev.pjimenez.microide.ui.AppState
import dev.pjimenez.microide.ui.Screen

@Composable
fun HostTerminal(state: AppState, screen: Screen.HostTerminal) {
    TerminalScreen(state.terminal(screen) { state.links.link(screen.id)?.attach(screen.terminal, 24, 80) ?: 0L })
}

@Composable
fun StartedTerminal(state: AppState, screen: Screen.StartedTerminal) {
    TerminalScreen(state.terminal(screen) { state.links.link(screen.id)?.start(screen.folder, screen.command, 24, 80) ?: 0L })
}
