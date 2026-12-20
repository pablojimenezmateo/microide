package dev.pjimenez.microide.ui

import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.remember
import dev.pjimenez.microide.bridge.Bridge
import dev.pjimenez.microide.bridge.BridgeError
import dev.pjimenez.microide.bridge.Endpoint
import dev.pjimenez.microide.bridge.Host
import dev.pjimenez.microide.ui.theme.Line
import dev.pjimenez.microide.ui.theme.ListRow
import dev.pjimenez.microide.ui.theme.LocalPalette
import dev.pjimenez.microide.ui.theme.Page
import dev.pjimenez.microide.ui.theme.TextAction
import dev.pjimenez.microide.ui.theme.Tone

fun Endpoint.label(): String = "$user@$address" + if (port != 22) ":$port" else ""

fun Host.title(): String = name.ifEmpty { target.address }

fun Host.route(): String = target.label() + (jump?.let { " through ${it.label()}" } ?: "")

@Composable
fun HostsScreen(bridge: Bridge, links: HostLinks, onOpen: (String) -> Unit, onAdd: () -> Unit) {
    val loaded = remember { runCatching { bridge.hosts() } }
    val hosts = loaded.getOrDefault(emptyList())
    if (loaded.isFailure || hosts.isEmpty()) {
        Page {
            loaded.exceptionOrNull()?.let { Line(it.message ?: "The hosts list could not be read", Tone.Error) }
            if (loaded.isSuccess) {
                Line("No hosts yet. Add the machines that run microide.", Tone.Muted)
                TextAction("Add host", onClick = onAdd)
            }
        }
        return
    }
    val palette = LocalPalette.current
    LazyColumn {
        items(hosts, key = Host::id) { host ->
            ListRow(onClick = { onOpen(host.id) }) {
                Text(host.title(), color = palette.textPrimary, style = MaterialTheme.typography.titleMedium)
                Line(host.route(), Tone.Muted)
                links.status(host.id)?.let { status ->
                    val (text, tone) = status.headline()
                    Line(text, tone, small = true)
                }
                if (host.notesHub) {
                    Line("Notes hub", Tone.Accent, small = true)
                }
            }
        }
    }
}

fun Throwable.shown(): String = if (this is BridgeError) message.orEmpty() else (message ?: javaClass.simpleName)
