package dev.pjimenez.microide.ui

import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.foundation.text.input.TextFieldState
import androidx.compose.foundation.text.input.rememberTextFieldState
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Modifier
import dev.pjimenez.microide.bridge.NoteReminder
import dev.pjimenez.microide.bridge.Notes
import dev.pjimenez.microide.bridge.childPath
import dev.pjimenez.microide.bridge.notePath
import dev.pjimenez.microide.ui.theme.Field
import dev.pjimenez.microide.ui.theme.GapL
import dev.pjimenez.microide.ui.theme.GapM
import dev.pjimenez.microide.ui.theme.Line
import dev.pjimenez.microide.ui.theme.ListRow
import dev.pjimenez.microide.ui.theme.LocalPalette
import dev.pjimenez.microide.ui.theme.PrimaryAction
import dev.pjimenez.microide.ui.theme.TextAction
import dev.pjimenez.microide.ui.theme.Tone
import dev.pjimenez.microide.ui.theme.Type
import java.time.Instant
import java.time.ZoneId
import java.time.ZonedDateTime
import java.time.format.DateTimeFormatter
import kotlinx.coroutines.launch

private const val HIERARCHY = " › "

fun folderDisplay(folder: String): String = if (folder.isEmpty()) "Notes" else folder.replace("/", HIERARCHY)

fun changedAt(millis: Long, now: ZonedDateTime): String {
    val at = Instant.ofEpochMilli(millis).atZone(now.zone)
    val pattern = when {
        at.toLocalDate() == now.toLocalDate() -> "HH:mm"
        at.year == now.year -> "d MMM"
        else -> "d MMM yyyy"
    }
    return DateTimeFormatter.ofPattern(pattern).format(at)
}

data class NotesRow(val title: String, val path: String, val isFolder: Boolean, val detail: String, val line: String = "", val reminder: NoteReminder? = null)

fun Notes.foundRows(query: String, now: ZonedDateTime): List<NotesRow> = find(query).map {
    NotesRow(it.name, notePath(it.folder, it.name), false, "${folderDisplay(it.folder)} · ${changedAt(it.modifiedMillis, now)}", it.line)
}

fun Notes.rows(folder: String, query: String, now: ZonedDateTime): List<NotesRow> {
    val reminders = reminders(now.toEpochSecond())
    if (query.isNotEmpty()) {
        return foundRows(query, now).map { it.copy(reminder = reminders[it.path]) }
    }
    val listing = list(folder)
    return listing.folders.map { NotesRow(it, childPath(folder, it), true, "Folder") } +
        listing.notes.map { note ->
            val path = notePath(folder, note.name)
            NotesRow(note.name, path, false, changedAt(note.modifiedMillis, now), reminder = reminders[path])
        }
}

@Composable
fun NotesListScreen(notes: NotesPlace, folder: String, onSync: () -> Unit, onFolder: (String) -> Unit, onNote: (String) -> Unit) {
    val filter = rememberTextFieldState()
    val query = filter.text.trim().toString()
    var shown by remember { mutableStateOf<Loaded<List<NotesRow>>?>(null) }
    LaunchedEffect(folder, query, notes.revision) {
        shown = notes.read { it.rows(folder, query, ZonedDateTime.now(ZoneId.systemDefault())) }
    }
    val (syncText, syncTone) = notes.syncLine()
    NotesList(
        NotesListing(shown, query, syncText to syncTone),
        filter,
        onSync,
        onFolder,
        onNote,
    ) { name, isFolder -> notes.change { if (isFolder) it.createFolder(folder, name) else it.createNote(folder, name) } }
}

data class NotesListing(val rows: Loaded<List<NotesRow>>?, val query: String, val sync: Pair<String, Tone>)

@Composable
fun NotesList(
    listing: NotesListing,
    filter: TextFieldState,
    onSync: () -> Unit,
    onFolder: (String) -> Unit,
    onNote: (String) -> Unit,
    create: suspend (String, Boolean) -> String?,
) {
    LazyColumn {
        item(key = "sync") { ListRow(onClick = onSync) { Line(listing.sync.first, listing.sync.second, small = true) } }
        item(key = "tools") {
            Column(Modifier.padding(horizontal = GapL, vertical = GapM), verticalArrangement = Arrangement.spacedBy(GapM)) {
                Field("Filter all notes", filter)
                if (listing.query.isEmpty()) {
                    CreateEntry(create)
                }
            }
        }
        when (val rows = listing.rows) {
            null -> Unit
            is Loaded.Failed -> item(key = "problem") { Message(rows.message, Tone.Error) }
            is Loaded.Ready -> {
                if (rows.value.isEmpty()) {
                    item(key = "empty") {
                        Message(if (listing.query.isEmpty()) "No notes here yet." else "No notes match “${listing.query}”.", Tone.Muted)
                    }
                }
                items(rows.value, key = { "${it.isFolder}:${it.path}" }) { row ->
                    NoteRow(row) { if (row.isFolder) onFolder(row.path) else onNote(row.path) }
                }
            }
        }
    }
}

@Composable
fun NoteRow(row: NotesRow, onClick: () -> Unit) {
    ListRow(onClick = onClick) {
        Text(row.title, color = LocalPalette.current.textPrimary, style = Type.Body)
        if (row.line.isNotEmpty()) {
            Line(row.line)
        }
        Line(row.detail, Tone.Muted, small = true)
        row.reminder?.let { ReminderLine(it) }
    }
}

@Composable
private fun Message(text: String, tone: Tone) {
    Column(Modifier.padding(GapL)) { Line(text, tone) }
}

@Composable
private fun CreateEntry(create: suspend (String, Boolean) -> String?) {
    var making by rememberSaveable { mutableStateOf<Boolean?>(null) }
    val folder = making
    if (folder == null) {
        Row {
            TextAction("New note") { making = false }
            TextAction("New folder") { making = true }
        }
        return
    }
    NameEditor(if (folder) "Name of the new folder" else "Name of the new note", "", "Create", onDone = { making = null }) { create(it, folder) }
}

@Composable
fun NameEditor(
    label: String,
    initial: String,
    action: String,
    onDone: () -> Unit,
    preview: @Composable (String) -> Unit = {},
    submit: suspend (String) -> String?,
) {
    val name = rememberTextFieldState(initial)
    var problem by rememberSaveable { mutableStateOf<String?>(null) }
    var running by remember { mutableStateOf(false) }
    val scope = rememberCoroutineScope()
    Field(label, name)
    preview(name.text.trim().toString())
    problem?.let { Line(it, Tone.Error) }
    Row {
        PrimaryAction(action, enabled = !running) {
            scope.launch {
                running = true
                problem = submit(name.text.trim().toString())
                running = false
                if (problem == null) {
                    onDone()
                }
            }
        }
        TextAction("Cancel", onClick = onDone)
    }
}
