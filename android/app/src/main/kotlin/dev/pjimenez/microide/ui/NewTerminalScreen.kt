package dev.pjimenez.microide.ui

import androidx.compose.foundation.layout.Row
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import dev.pjimenez.microide.bridge.Bridge
import dev.pjimenez.microide.ui.theme.Line
import dev.pjimenez.microide.ui.theme.Page
import dev.pjimenez.microide.ui.theme.SectionTitle
import dev.pjimenez.microide.ui.theme.TextAction
import dev.pjimenez.microide.ui.theme.Tone
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.withContext

data class StartChoices(val folders: List<StartFolder>, val commands: List<String>)

@Composable
fun NewTerminalScreen(bridge: Bridge, links: HostLinks, id: String, onStart: (folder: String, command: String) -> Unit) {
    var choices by remember { mutableStateOf<Loaded<StartChoices>?>(null) }
    var folder by rememberSaveable { mutableStateOf<String?>(null) }
    LaunchedEffect(id) {
        val link = links.link(id)
        choices = if (link == null) {
            Loaded.Failed("The host is not connected.")
        } else {
            withContext(Dispatchers.IO) {
                load {
                    StartChoices(
                        startFolders(link.folders(), link.terminals().rows),
                        bridge.hosts().firstOrNull { it.id == id }?.commands.orEmpty(),
                    )
                }
            }
        }
    }
    Page {
        when (val current = choices) {
            null -> Line("Asking the host…", Tone.Muted)
            is Loaded.Failed -> Line(current.message, Tone.Error)
            is Loaded.Ready -> {
                val chosen = folder
                if (chosen == null) {
                    SectionTitle("Start in")
                    for (option in current.value.folders) {
                        TextAction(option.label) { folder = option.path }
                    }
                } else {
                    Line(folderLabel(chosen), Tone.Muted)
                    SectionTitle("Run")
                    TextAction("Login shell") { onStart(chosen, "") }
                    for (command in current.value.commands) {
                        TextAction(command) { onStart(chosen, command) }
                    }
                    if (current.value.commands.isEmpty()) {
                        Line("Save commands for this host on its edit page to start them here.", Tone.Muted, small = true)
                    }
                    TextAction("Another folder") { folder = null }
                }
            }
        }
    }
}

@Composable
fun EndQuestion(name: String, refused: Boolean, onEnd: () -> Unit, onKeep: () -> Unit) {
    Line(endQuestion(name))
    if (refused) {
        Line(CANNOT_END, Tone.Error)
    }
    Row {
        TextAction("End") { onEnd() }
        TextAction("Keep") { onKeep() }
    }
}
