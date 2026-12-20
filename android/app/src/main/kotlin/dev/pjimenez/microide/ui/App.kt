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
import dev.pjimenez.microide.bridge.Host
import dev.pjimenez.microide.bridge.KeyRing
import dev.pjimenez.microide.ui.terminal.RecordingTerminal
import dev.pjimenez.microide.ui.terminal.TerminalHeaderActions
import dev.pjimenez.microide.ui.terminal.recordingAvailable
import dev.pjimenez.microide.ui.theme.Header
import dev.pjimenez.microide.ui.theme.LocalPalette
import dev.pjimenez.microide.ui.theme.TextAction

sealed interface Screen {
    data object Hosts : Screen

    data object Keys : Screen

    data class EditHost(val host: Host?) : Screen

    data class HostDetail(val id: String) : Screen

    data object Recording : Screen
}

private fun Screen.title(): String =
    when (this) {
        Screen.Hosts -> "Hosts"
        Screen.Keys -> "Keys"
        is Screen.EditHost -> if (host == null) "Add host" else "Edit host"
        is Screen.HostDetail -> "Host"
        Screen.Recording -> "Recording"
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
                Screen.Recording -> TerminalHeaderActions()
                is Screen.HostDetail -> TextAction("Edit") {
                    runCatching { bridge.hosts().firstOrNull { it.id == current.id } }.getOrNull()?.let { state.open(Screen.EditHost(it)) }
                }
                else -> Unit
            }
        }
        Column(Modifier.weight(1f).navigationBarsPadding().imePadding()) {
            when (val current = screen) {
                Screen.Hosts -> HostsScreen(bridge, state.links, onOpen = { state.open(Screen.HostDetail(it)) }, onAdd = { state.open(Screen.EditHost(null)) })
                Screen.Keys -> KeysScreen(keys, unlock)
                is Screen.EditHost -> EditHostScreen(bridge, current.host, onDone = { state.back() }, onRemoved = {
                    current.host?.let { state.links.close(it.id) }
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
                )
                Screen.Recording -> RecordingTerminal(state)
            }
        }
    }
}
