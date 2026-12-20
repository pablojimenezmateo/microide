package dev.pjimenez.microide.ui

import androidx.activity.compose.BackHandler
import androidx.compose.foundation.background
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.imePadding
import androidx.compose.foundation.layout.navigationBarsPadding
import androidx.compose.runtime.Composable
import androidx.compose.runtime.remember
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalContext
import dev.pjimenez.microide.bridge.Bridge
import dev.pjimenez.microide.bridge.KeyRing
import dev.pjimenez.microide.ui.terminal.HostTerminal
import dev.pjimenez.microide.ui.terminal.RecordingTerminal
import dev.pjimenez.microide.ui.terminal.TerminalHeaderActions
import dev.pjimenez.microide.ui.terminal.recordingAvailable
import dev.pjimenez.microide.ui.theme.Header
import dev.pjimenez.microide.ui.theme.LocalPalette
import dev.pjimenez.microide.ui.theme.TextAction

sealed interface Screen {
    data object Hosts : Screen

    data object Keys : Screen

    data class EditHost(val id: String?) : Screen

    data class HostDetail(val id: String) : Screen

    data object Recording : Screen

    data class HostTerminal(val id: String, val terminal: Long) : Screen
}

private fun Screen.title(): String =
    when (this) {
        Screen.Hosts -> "Hosts"
        Screen.Keys -> "Keys"
        is Screen.EditHost -> if (id == null) "Add host" else "Edit host"
        is Screen.HostDetail -> "Host"
        Screen.Recording -> "Recording"
        is Screen.HostTerminal -> "Terminal"
    }

@Composable
fun App(state: AppState, bridge: Bridge, keys: KeyRing, device: String, unlock: suspend () -> Boolean) {
    val screen = state.screen
    val context = LocalContext.current
    val showRecording = remember(context) { recordingAvailable(context) }
    BackHandler(enabled = state.canGoBack) { state.back() }
    Column(Modifier.fillMaxSize().background(LocalPalette.current.windowBackground)) {
        Header(screen.title(), back = if (state.canGoBack) ({ state.back() }) else null) {
            when (val current = screen) {
                Screen.Hosts -> {
                    if (showRecording) {
                        TextAction("Recording") { state.open(Screen.Recording) }
                    }
                    TextAction("Keys") { state.open(Screen.Keys) }
                    TextAction("Add") { state.open(Screen.EditHost(null)) }
                }
                Screen.Recording, is Screen.HostTerminal -> TerminalHeaderActions()
                is Screen.HostDetail -> TextAction("Edit") { state.open(Screen.EditHost(current.id)) }
                else -> Unit
            }
        }
        Column(Modifier.weight(1f).navigationBarsPadding().imePadding()) {
            when (val current = screen) {
                Screen.Hosts -> HostsScreen(bridge, state.links, onOpen = { state.open(Screen.HostDetail(it)) }, onAdd = { state.open(Screen.EditHost(null)) })
                Screen.Keys -> KeysScreen(keys, unlock)
                is Screen.EditHost -> EditHostScreen(bridge, current.id, onDone = { state.back() }, onRemoved = {
                    current.id?.let { state.links.close(it) }
                    state.home()
                })
                is Screen.HostDetail -> HostScreen(
                    bridge,
                    keys,
                    state.links,
                    current.id,
                    device,
                    unlock,
                    onKeys = { state.open(Screen.Keys) },
                    onTerminal = { state.open(Screen.HostTerminal(current.id, it)) },
                )
                Screen.Recording -> RecordingTerminal(state)
                is Screen.HostTerminal -> HostTerminal(state, current)
            }
        }
    }
}
