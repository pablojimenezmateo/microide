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

fun keptInCopy(copy: String): String =
    "This note changed elsewhere in the same place. Your text is kept in “${entryName(copy, folder = false)}”."

@Composable
fun EditorNotices(editors: NoteEditors, shown: String?, onOpen: (String) -> Unit) {
    Column {
        for (editor in editors.withNotice.filter { it.path != shown }) {
            val name = entryName(editor.path, folder = false)
            ListRow(onClick = { onOpen(editor.path) }) {
                if (editor.isRefused) {
                    Line("“$name” is not saved. Open it to try again.", Tone.Error)
                    RefusedSave(editors, editor)
                }
                editor.pictureProblem?.let {
                    Line("A picture was not added to “$name”.", Tone.Error)
                    Line(it, Tone.Error, small = true)
                }
                editor.copy?.let {
                    Line("“$name”", Tone.Warning)
                    Line(keptInCopy(it), Tone.Warning, small = true)
                }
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
