package dev.pjimenez.microide.ui

import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.FlowRow
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.text.BasicTextField
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.foundation.text.input.TextFieldState
import androidx.compose.runtime.Composable
import androidx.compose.runtime.DisposableEffect
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.snapshotFlow
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.SolidColor
import androidx.compose.ui.semantics.contentDescription
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.text.TextRange
import androidx.compose.ui.text.input.KeyboardCapitalization
import androidx.lifecycle.Lifecycle
import androidx.lifecycle.compose.LifecycleEventEffect
import dev.pjimenez.microide.ui.theme.GapL
import dev.pjimenez.microide.ui.theme.GapM
import dev.pjimenez.microide.ui.theme.Line
import dev.pjimenez.microide.ui.theme.LocalPalette
import dev.pjimenez.microide.ui.theme.TextAction
import dev.pjimenez.microide.ui.theme.Tone
import dev.pjimenez.microide.ui.theme.Type
import kotlinx.coroutines.delay
import kotlinx.coroutines.flow.collectLatest

private const val SAVE_AFTER_MILLIS = 800L
const val NOTE_TEXT = "Note text"

private fun TextFieldState.shape(act: (String, Int, Int) -> Shaped) = edit {
    val shaped = act(toString(), selection.min, selection.max)
    replace(0, length, shaped.text)
    selection = TextRange(shaped.start, shaped.end)
}

@Composable
fun NoteEditorScreen(notes: NotesPlace, editor: NoteEditor) {
    LaunchedEffect(editor, notes.revision) { editor.refresh() }
    LaunchedEffect(editor) {
        snapshotFlow { editor.content.text.toString() }.collectLatest {
            delay(SAVE_AFTER_MILLIS)
            editor.save()
        }
    }
    LifecycleEventEffect(Lifecycle.Event.ON_PAUSE) { editor.save() }
    DisposableEffect(editor) { onDispose { editor.save() } }
    Column(Modifier.fillMaxSize()) {
        Column(Modifier.padding(horizontal = GapL)) {
            if (editor.problem != null) {
                RefusedSave(notes.editors, editor)
            }
            editor.pictureProblem?.let {
                Line("The picture was not added. $it", Tone.Error)
                TextAction("OK") { editor.forgetPictureProblem() }
            }
            editor.copy?.let { copy ->
                Line(keptInCopy(copy), Tone.Warning)
                TextAction("OK") { editor.forgetCopy() }
            }
        }
        if (editor.isLoaded) {
            Toolbar(editor.content) { PictureActions(notes, editor) }
            val palette = LocalPalette.current
            BasicTextField(
                state = editor.content,
                modifier = Modifier
                    .weight(1f)
                    .fillMaxWidth()
                    .semantics { contentDescription = NOTE_TEXT }
                    .padding(horizontal = GapL, vertical = GapM),
                textStyle = Type.Body.copy(color = palette.textPrimary),
                cursorBrush = SolidColor(palette.accent),
                keyboardOptions = KeyboardOptions(capitalization = KeyboardCapitalization.Sentences),
            )
        }
    }
}

@Composable
private fun Toolbar(field: TextFieldState, more: @Composable () -> Unit) {
    FlowRow {
        TextAction("Task") { field.shape { text, start, end -> toggleLinePrefix(text, start, end, LinePrefix.Task) } }
        TextAction("List") { field.shape { text, start, end -> toggleLinePrefix(text, start, end, LinePrefix.Bullet) } }
        TextAction("Heading") { field.shape { text, start, end -> toggleLinePrefix(text, start, end, LinePrefix.Heading) } }
        TextAction("Bold") { field.shape { text, start, end -> wrapSelection(text, start, end, "**") } }
        TextAction("Italic") { field.shape { text, start, end -> wrapSelection(text, start, end, "*") } }
        more()
    }
}
