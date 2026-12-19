package dev.pjimenez.microide.ui

import androidx.activity.compose.BackHandler
import androidx.compose.foundation.background
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.imePadding
import androidx.compose.foundation.layout.navigationBarsPadding
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Modifier
import dev.pjimenez.microide.bridge.Bridge
import dev.pjimenez.microide.bridge.Host
import dev.pjimenez.microide.bridge.KeyRing
import dev.pjimenez.microide.ui.theme.Header
import dev.pjimenez.microide.ui.theme.LocalPalette
import dev.pjimenez.microide.ui.theme.TextAction

sealed interface Screen {
    data object Hosts : Screen

    data object Keys : Screen

    data class EditHost(val host: Host?) : Screen

    data class HostDetail(val id: String) : Screen
}

private fun Screen.title(): String =
    when (this) {
        Screen.Hosts -> "Hosts"
        Screen.Keys -> "Keys"
        is Screen.EditHost -> if (host == null) "Add host" else "Edit host"
        is Screen.HostDetail -> "Host"
    }

@Composable
fun App(bridge: Bridge, keys: KeyRing, device: String, unlock: suspend () -> Boolean) {
    var screen by remember { mutableStateOf<Screen>(Screen.Hosts) }
    BackHandler(enabled = screen != Screen.Hosts) { screen = Screen.Hosts }
    Column(Modifier.fillMaxSize().background(LocalPalette.current.windowBackground)) {
        Header(screen.title(), back = if (screen == Screen.Hosts) null else ({ screen = Screen.Hosts })) {
            when (val current = screen) {
                Screen.Hosts -> {
                    TextAction("Keys") { screen = Screen.Keys }
                    TextAction("Add") { screen = Screen.EditHost(null) }
                }
                is Screen.HostDetail -> TextAction("Edit") {
                    runCatching { bridge.hosts().firstOrNull { it.id == current.id } }.getOrNull()?.let { screen = Screen.EditHost(it) }
                }
                else -> Unit
            }
        }
        Column(Modifier.weight(1f).navigationBarsPadding().imePadding()) {
            when (val current = screen) {
                Screen.Hosts -> HostsScreen(bridge, onOpen = { screen = Screen.HostDetail(it) }, onAdd = { screen = Screen.EditHost(null) })
                Screen.Keys -> KeysScreen(keys, unlock)
                is Screen.EditHost -> EditHostScreen(bridge, current.host, onDone = { screen = Screen.Hosts })
                is Screen.HostDetail -> HostScreen(
                    bridge,
                    keys,
                    current.id,
                    device,
                    unlock,
                    onKeys = { screen = Screen.Keys },
                )
            }
        }
    }
}
