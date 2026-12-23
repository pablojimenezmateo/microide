package dev.pjimenez.microide.ui

import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.setValue
import dev.pjimenez.microide.bridge.DeletedNote
import dev.pjimenez.microide.ui.theme.Line
import dev.pjimenez.microide.ui.theme.LocalPalette
import dev.pjimenez.microide.ui.theme.Page
import dev.pjimenez.microide.ui.theme.TextAction
import dev.pjimenez.microide.ui.theme.Tone
import java.time.ZonedDateTime
import kotlinx.coroutines.launch

@Composable
fun DeletedNotesScreen(notes: NotesPlace) {
    var deleted by remember { mutableStateOf<Loaded<List<DeletedNote>>?>(null) }
    var problem by remember { mutableStateOf<String?>(null) }
    val scope = rememberCoroutineScope()
    LaunchedEffect(notes.revision) { deleted = notes.read { it.deleted() } }
    when (val current = deleted) {
        null -> Unit
        is Loaded.Failed -> Page { Line(current.message, Tone.Error) }
        is Loaded.Ready -> DeletedNotes(current.value, problem) { id -> scope.launch { problem = notes.change { it.restore(id) } } }
    }
}

@Composable
fun DeletedNotes(deleted: List<DeletedNote>, problem: String?, onRestore: (String) -> Unit) {
    Page {
        problem?.let { Line(it, Tone.Error) }
        if (deleted.isEmpty()) {
            Line("Nothing was deleted in the last 30 days.", Tone.Muted)
        } else {
            Line("Kept for 30 days.", Tone.Muted, small = true)
        }
        for (note in deleted) {
            Text(note.name, color = LocalPalette.current.textPrimary, style = MaterialTheme.typography.titleMedium)
            val kind = if (note.isFolder) "Folder in" else "In"
            Line("$kind ${folderDisplay(note.folder)} · deleted ${changedAt(note.deletedMillis, ZonedDateTime.now())}", Tone.Muted, small = true)
            TextAction("Restore") { onRestore(note.id) }
        }
    }
}
