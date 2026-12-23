package dev.pjimenez.microide.ui

import android.os.Bundle
import androidx.compose.foundation.layout.Column
import androidx.compose.runtime.Composable
import dev.pjimenez.microide.ui.theme.Line
import dev.pjimenez.microide.ui.theme.ListRow
import dev.pjimenez.microide.ui.theme.Tone

private const val PATHS = "paths"
private const val BASES = "bases"
private const val TEXTS = "texts"

fun List<UnsavedText>.toBundle(): Bundle = Bundle().also { bundle ->
    bundle.putStringArray(PATHS, map { it.path }.toTypedArray())
    bundle.putStringArray(BASES, map { it.base }.toTypedArray())
    bundle.putStringArray(TEXTS, map { it.text }.toTypedArray())
}

fun Bundle.unsavedTexts(): List<UnsavedText> {
    val bases = getStringArray(BASES).orEmpty()
    val texts = getStringArray(TEXTS).orEmpty()
    return getStringArray(PATHS).orEmpty().mapIndexed { index, path -> UnsavedText(path, bases[index], texts[index]) }
}

@Composable
fun UnsavedNotes(editors: NoteEditors, shown: String?, onOpen: (String) -> Unit) {
    Column {
        for (editor in editors.refused.filter { it.path != shown }) {
            ListRow(onClick = { onOpen(editor.path) }) {
                Line("“${entryName(editor.path, folder = false)}” is not saved. Open it to try again.", Tone.Error)
                RefusedSave(editors, editor)
            }
        }
    }
}

@Composable
fun RefusedSave(editors: NoteEditors, editor: NoteEditor) {
    Line(editor.problem.orEmpty(), Tone.Error, small = true)
    if (editor.hasUnsaved && !editors.outlivesTheApp(editor)) {
        Line("The text is too long to be kept if Android ends the app.", Tone.Error, small = true)
    }
}
