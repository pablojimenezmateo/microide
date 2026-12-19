package dev.pjimenez.microide.ui

import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.material3.Button
import androidx.compose.material3.HorizontalDivider
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.remember
import androidx.compose.ui.Modifier
import androidx.compose.ui.unit.dp
import dev.pjimenez.microide.bridge.Bridge
import dev.pjimenez.microide.bridge.BridgeError
import dev.pjimenez.microide.bridge.Endpoint
import dev.pjimenez.microide.bridge.Host

fun Endpoint.label(): String = "$user@$address" + if (port != 22) ":$port" else ""

@Composable
fun HostsScreen(bridge: Bridge, onOpen: (String) -> Unit, onAdd: () -> Unit) {
    val loaded = remember { runCatching { bridge.hosts() } }
    loaded.exceptionOrNull()?.let { Text(it.message ?: "The hosts list could not be read", color = MaterialTheme.colorScheme.error) }
    val hosts = loaded.getOrDefault(emptyList())
    if (loaded.isSuccess && hosts.isEmpty()) {
        Text("No hosts yet. Add the machines that run microide.")
    }
    Button(onClick = onAdd) { Text("Add host") }
    LazyColumn {
        items(hosts, key = Host::id) { host ->
            Column(Modifier.fillMaxWidth().clickable { onOpen(host.id) }.padding(vertical = 12.dp)) {
                Text(host.name.ifEmpty { host.target.address }, style = MaterialTheme.typography.titleMedium)
                Text(
                    host.target.label() + (host.jump?.let { " through ${it.label()}" } ?: ""),
                    style = MaterialTheme.typography.bodyMedium,
                )
                if (host.notesHub) {
                    Text("Notes hub", style = MaterialTheme.typography.labelMedium)
                }
            }
            HorizontalDivider()
        }
    }
}

fun Throwable.shown(): String = if (this is BridgeError) message.orEmpty() else (message ?: javaClass.simpleName)
