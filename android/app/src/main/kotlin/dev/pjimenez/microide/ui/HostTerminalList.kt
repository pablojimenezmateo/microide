package dev.pjimenez.microide.ui

import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import dev.pjimenez.microide.bridge.HostTerminal
import dev.pjimenez.microide.bridge.HostTerminals
import dev.pjimenez.microide.bridge.LinkState
import dev.pjimenez.microide.ui.theme.Line
import dev.pjimenez.microide.ui.theme.SectionTitle
import dev.pjimenez.microide.ui.theme.TextAction
import dev.pjimenez.microide.ui.theme.Tone
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.withContext

fun HostTerminal.label(): String =
    listOfNotNull(cwd.ifEmpty { root }, command.ifEmpty { null }, "ended".takeIf { exited }).joinToString(" · ")

@Composable
fun HostTerminalList(links: HostLinks, id: String, onOpen: (Long) -> Unit) {
    if (links.status(id)?.state != LinkState.Ready) {
        return
    }
    var generation by remember { mutableIntStateOf(0) }
    var listed by remember { mutableStateOf<Loaded<HostTerminals>?>(null) }
    LaunchedEffect(id, generation) {
        val link = links.link(id) ?: return@LaunchedEffect
        listed = withContext(Dispatchers.IO) { load { link.terminals() } }
    }
    SectionTitle("Terminals")
    when (val current = listed) {
        null -> Line("Listing…", Tone.Muted)
        is Loaded.Failed -> Line(current.message, Tone.Error)
        is Loaded.Ready -> {
            if (current.value.rows.isEmpty()) {
                Line("No terminals are open on this host.", Tone.Muted)
            }
            for (terminal in current.value.rows) {
                TextAction(terminal.label()) { onOpen(terminal.handle) }
            }
            if (!current.value.complete) {
                Line("The host has more terminals than it lists.", Tone.Muted)
            }
        }
    }
    TextAction("Refresh") { generation++ }
}
