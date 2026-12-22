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

data class TerminalGroup(val root: String, val rows: List<HostTerminal>)

fun List<HostTerminal>.groupedByRoot(): List<TerminalGroup> =
    sortedByDescending { it.handle }.groupBy { it.root }.map { (root, rows) -> TerminalGroup(root, rows) }

fun folderLabel(root: String): String = root.ifEmpty { "Home" }

fun TerminalGroup.heading(): String = folderLabel(root)

data class StartFolder(val path: String, val label: String)

fun startFolders(served: List<String>, terminals: List<HostTerminal>): List<StartFolder> =
    (listOf("") + (served + terminals.map { it.root }).filter { it.isNotEmpty() }.distinct().sorted())
        .map { StartFolder(it, folderLabel(it)) }

fun startedName(folder: String, command: String): String =
    listOf(folderLabel(folder), command.ifEmpty { "Shell" }).joinToString(" · ")

fun HostTerminal.name(): String = listOf(folderLabel(root), label()).joinToString(" · ")

fun endQuestion(name: String): String = "End $name on the host? It ends for every device, the desktop included."

const val CANNOT_END = "The host is not connected, so the terminal cannot be ended now."

fun HostTerminal.label(): String {
    val where = when {
        root.isNotEmpty() && cwd == root -> ""
        root.isNotEmpty() && cwd.startsWith(root.trimEnd('/') + "/") -> cwd.removePrefix(root.trimEnd('/') + "/")
        else -> cwd
    }
    val parts = listOfNotNull(where.ifEmpty { null }, command.ifEmpty { null })
    return (parts.ifEmpty { listOf("Shell") } + listOfNotNull("ended".takeIf { exited })).joinToString(" · ")
}

@Composable
fun HostTerminalList(links: HostLinks, id: String, onOpen: (HostTerminal) -> Unit, onNew: () -> Unit) {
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
            for (group in current.value.rows.groupedByRoot()) {
                Line(group.heading(), Tone.Muted, small = true)
                for (terminal in group.rows) {
                    TextAction(terminal.label()) { onOpen(terminal) }
                }
            }
            if (!current.value.complete) {
                Line("The host has more terminals than it lists.", Tone.Muted)
            }
        }
    }
    TextAction("New terminal") { onNew() }
    TextAction("Refresh") { generation++ }
}
