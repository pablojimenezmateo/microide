package dev.pjimenez.microide.ui

import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.foundation.text.input.rememberTextFieldState
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalContext
import dev.pjimenez.microide.bridge.QUICK_NOTE
import dev.pjimenez.microide.ui.theme.Field
import dev.pjimenez.microide.ui.theme.GapL
import dev.pjimenez.microide.ui.theme.GapM
import dev.pjimenez.microide.ui.theme.Line
import dev.pjimenez.microide.ui.theme.PrimaryAction
import dev.pjimenez.microide.ui.theme.Tone
import java.time.ZonedDateTime

fun Shared.describe(): String = listOfNotNull(
    text.lineSequence().first().take(80).ifEmpty { null },
    pictures.size.takeIf { it > 0 }?.let { count(it, "picture", "pictures") },
).joinToString(" · ")

@Composable
fun ShareToScreen(state: AppState) {
    val notes = state.notes
    val shared = state.shared
    if (shared == null) {
        Column(Modifier.padding(GapL)) { Line("There is nothing left to add.", Tone.Muted) }
        return
    }
    val context = LocalContext.current.applicationContext
    val filter = rememberTextFieldState()
    val query = filter.text.trim().toString()
    var found by remember { mutableStateOf<Loaded<List<NotesRow>>?>(null) }
    LaunchedEffect(query, notes.revision) { found = notes.read { it.foundRows(query, ZonedDateTime.now()) } }

    LazyColumn {
        item {
            Column(Modifier.padding(GapL), verticalArrangement = Arrangement.spacedBy(GapM)) {
                Line(shared.describe(), Tone.Muted)
                (state.sharedProblem ?: (found as? Loaded.Failed)?.message)?.let { Line(it, Tone.Error) }
                PrimaryAction("Add to the quick note", enabled = !state.isAddingShared && found is Loaded.Ready) { state.addShared(context, QUICK_NOTE) }
                Field("Or find another note", filter)
            }
        }
        items((found as? Loaded.Ready)?.value.orEmpty(), key = { it.path }) { row -> NoteRow(row) { state.addShared(context, row.path) } }
    }
}
