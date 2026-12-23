package dev.pjimenez.microide.ui

import androidx.compose.foundation.layout.Row
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import dev.pjimenez.microide.bridge.Notes
import dev.pjimenez.microide.ui.theme.AskFirst
import dev.pjimenez.microide.ui.theme.Line
import dev.pjimenez.microide.ui.theme.Page
import dev.pjimenez.microide.ui.theme.SectionTitle
import dev.pjimenez.microide.ui.theme.TextAction
import dev.pjimenez.microide.ui.theme.Tone
import kotlinx.coroutines.launch

private enum class Doing { Nothing, Renaming, Moving }

fun entryName(path: String, folder: Boolean): String = path.substringAfterLast('/').let { if (folder) it else it.removeSuffix(".md") }

private fun parentOf(path: String): String = path.substringBeforeLast('/', "")

fun moveDestinations(path: String, isFolder: Boolean, folders: List<String>): List<String> =
    (listOf("") + folders).filter { it != parentOf(path) && !(isFolder && (it == path || it.startsWith("$path/"))) }

@Composable
fun NotesEntryScreen(notes: NotesPlace, path: String, isFolder: Boolean, onGone: () -> Unit) {
    var doing by rememberSaveable { mutableStateOf(Doing.Nothing) }
    var problem by rememberSaveable { mutableStateOf<String?>(null) }
    val scope = rememberCoroutineScope()

    fun change(act: (Notes) -> Unit) {
        scope.launch {
            problem = notes.change(act)
            if (problem == null) {
                onGone()
            }
        }
    }

    Page {
        Line("In ${folderDisplay(parentOf(path))}", Tone.Muted)
        when (doing) {
            Doing.Renaming -> NameEditor("New name", entryName(path, isFolder), "Rename", onDone = { doing = Doing.Nothing }) { name ->
                notes.change { it.rename(path, name) }.also { if (it == null) onGone() }
            }
            Doing.Moving -> {
                Destinations(notes, path, isFolder) { destination -> change { it.move(path, destination) } }
                TextAction("Cancel") { doing = Doing.Nothing }
            }
            Doing.Nothing -> {
                Row {
                    TextAction("Rename") { doing = Doing.Renaming }
                    TextAction("Move") { doing = Doing.Moving }
                }
                if (isFolder) {
                    AskFirst("Delete", "Delete this folder and every note in it?", "Delete") { change { it.delete(path) } }
                } else {
                    TextAction("Delete") { change { it.delete(path) } }
                }
            }
        }
        problem?.let { Line(it, Tone.Error) }
    }
}

@Composable
private fun Destinations(notes: NotesPlace, path: String, isFolder: Boolean, onPick: (String) -> Unit) {
    var folders by remember { mutableStateOf<Loaded<List<String>>?>(null) }
    LaunchedEffect(path) { folders = notes.read { moveDestinations(path, isFolder, it.folders()) } }
    SectionTitle("Move to")
    when (val current = folders) {
        null -> Unit
        is Loaded.Failed -> Line(current.message, Tone.Error)
        is Loaded.Ready -> {
            if (current.value.isEmpty()) {
                Line("There is no other folder.", Tone.Muted)
            }
            current.value.forEach { TextAction(folderDisplay(it)) { onPick(it) } }
        }
    }
}
