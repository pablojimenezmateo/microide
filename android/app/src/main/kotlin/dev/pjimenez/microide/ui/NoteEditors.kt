package dev.pjimenez.microide.ui

import androidx.compose.foundation.layout.Column
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import dev.pjimenez.microide.ui.theme.Line
import dev.pjimenez.microide.ui.theme.ListRow
import dev.pjimenez.microide.ui.theme.Tone

class NoteEditors(private val make: (String) -> NoteEditor) {
    private var kept by mutableStateOf<List<NoteEditor>>(emptyList())

    val refused: List<NoteEditor> get() = kept.filter { it.hasUnsaved && it.problem != null }

    fun open(path: String): NoteEditor {
        kept.find { it.path == path }?.let { return it }
        return make(path).also { made -> kept = kept.filter { it.hasUnsaved || it.isAttaching } + made }
    }
}

@Composable
fun UnsavedNotes(editors: NoteEditors, shown: String?, onOpen: (String) -> Unit) {
    Column {
        for (editor in editors.refused.filter { it.path != shown }) {
            ListRow(onClick = { onOpen(editor.path) }) {
                Line("“${entryName(editor.path, folder = false)}” is not saved. Open it to try again.", Tone.Error)
                Line(editor.problem.orEmpty(), Tone.Muted, small = true)
            }
        }
    }
}
