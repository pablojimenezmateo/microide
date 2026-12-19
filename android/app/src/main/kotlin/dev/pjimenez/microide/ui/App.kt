package dev.pjimenez.microide.ui

import androidx.activity.compose.BackHandler
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.padding
import androidx.compose.material3.ExperimentalMaterial3Api
import androidx.compose.material3.Scaffold
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.material3.TopAppBar
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.unit.dp
import dev.pjimenez.microide.bridge.Bridge
import dev.pjimenez.microide.bridge.Host
import dev.pjimenez.microide.bridge.KeyRing

sealed interface Screen {
    data object Hosts : Screen

    data object Keys : Screen

    data class EditHost(val host: Host?) : Screen

    data class HostDetail(val id: String) : Screen
}

@OptIn(ExperimentalMaterial3Api::class)
@Composable
fun App(bridge: Bridge, keys: KeyRing, device: String, unlock: suspend () -> Boolean) {
    var screen by remember { mutableStateOf<Screen>(Screen.Hosts) }
    BackHandler(enabled = screen != Screen.Hosts) { screen = Screen.Hosts }
    Scaffold(
        topBar = {
            TopAppBar(
                title = {
                    Text(
                        when (val current = screen) {
                            Screen.Hosts -> "Hosts"
                            Screen.Keys -> "Keys"
                            is Screen.EditHost -> if (current.host == null) "Add host" else "Edit host"
                            is Screen.HostDetail -> "Host"
                        },
                    )
                },
                navigationIcon = {
                    if (screen != Screen.Hosts) {
                        TextButton(onClick = { screen = Screen.Hosts }) { Text("Back") }
                    }
                },
                actions = {
                    if (screen == Screen.Hosts) {
                        TextButton(onClick = { screen = Screen.Keys }) { Text("Keys") }
                    }
                },
            )
        },
    ) { padding ->
        Column(
            modifier = Modifier.fillMaxSize().padding(padding).padding(16.dp),
            verticalArrangement = Arrangement.spacedBy(12.dp),
        ) {
            when (val current = screen) {
                Screen.Hosts -> HostsScreen(bridge, onOpen = { screen = Screen.HostDetail(it) }, onAdd = { screen = Screen.EditHost(null) })
                Screen.Keys -> KeysScreen(keys, bridge, device, unlock)
                is Screen.EditHost -> EditHostScreen(bridge, current.host, onDone = { screen = Screen.Hosts })
                is Screen.HostDetail -> HostScreen(bridge, keys, current.id, unlock, onEdit = { screen = Screen.EditHost(it) })
            }
        }
    }
}
