package dev.pjimenez.microide.ui

import androidx.activity.compose.BackHandler
import androidx.compose.foundation.background
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.imePadding
import androidx.compose.foundation.layout.navigationBarsPadding
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.remember
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalContext
import dev.pjimenez.microide.bridge.Bridge
import dev.pjimenez.microide.bridge.KeyKind
import dev.pjimenez.microide.bridge.KeyRing
import dev.pjimenez.microide.bridge.Notes
import dev.pjimenez.microide.reminders.attendReminders
import dev.pjimenez.microide.ui.terminal.HostTerminal
import dev.pjimenez.microide.ui.terminal.StartedTerminal
import dev.pjimenez.microide.ui.terminal.RecordingTerminal
import dev.pjimenez.microide.ui.terminal.TerminalHeaderActions
import dev.pjimenez.microide.ui.terminal.recordingAvailable
import dev.pjimenez.microide.ui.theme.Header
import dev.pjimenez.microide.ui.theme.LocalPalette
import dev.pjimenez.microide.ui.theme.Question
import dev.pjimenez.microide.ui.theme.TextAction

sealed interface Screen {
    data object Hosts : Screen

    data object Keys : Screen

    data class Notes(val folder: String) : Screen

    data object NotesSync : Screen

    data object DeletedNotes : Screen

    data class Note(val path: String) : Screen

    data object ShareTo : Screen

    data class NoteEditor(val path: String) : Screen

    data class NotesEntry(val path: String, val folder: Boolean) : Screen

    data class EditHost(val id: String?) : Screen

    data class HostDetail(val id: String) : Screen

    data object Recording : Screen

    data class HostTerminal(val id: String, val terminal: Long, val name: String) : Screen

    data class NewTerminal(val id: String) : Screen

    data class StartedTerminal(val id: String, val folder: String, val command: String) : Screen
}

private fun Screen.title(): String =
    when (this) {
        Screen.Hosts -> "Hosts"
        Screen.Keys -> "Keys"
        is Screen.Notes -> if (folder.isEmpty()) "Notes" else folder.substringAfterLast('/')
        Screen.NotesSync -> "Notes sync"
        Screen.DeletedNotes -> "Recently deleted"
        Screen.ShareTo -> "Add to a note"
        is Screen.Note -> entryName(path, folder = false)
        is Screen.NoteEditor -> entryName(path, folder = false)
        is Screen.NotesEntry -> entryName(path, folder)
        is Screen.EditHost -> if (id == null) "Add host" else "Edit host"
        is Screen.HostDetail -> "Host"
        Screen.Recording -> "Recording"
        is Screen.HostTerminal, is Screen.StartedTerminal -> "Terminal"
        is Screen.NewTerminal -> "New terminal"
    }

fun Screen.isWithinNotes(path: String): Boolean {
    val here = when (this) {
        is Screen.Notes -> folder
        is Screen.Note -> this.path
        is Screen.NoteEditor -> this.path
        is Screen.NotesEntry -> this.path
        else -> return false
    }
    return here == path || here.startsWith("$path/")
}

fun Screen.isOfHost(id: String): Boolean =
    when (this) {
        is Screen.EditHost -> this.id == id
        is Screen.HostDetail -> this.id == id
        is Screen.HostTerminal -> this.id == id
        is Screen.NewTerminal -> this.id == id
        is Screen.StartedTerminal -> this.id == id
        else -> false
    }

private fun Screen.shownNote(): String? =
    when (this) {
        is Screen.Note -> path
        is Screen.NoteEditor -> path
        else -> null
    }

private fun Screen.terminalName(): String? =
    when (this) {
        is Screen.HostTerminal -> name
        is Screen.StartedTerminal -> startedName(folder, command)
        else -> null
    }

@Composable
fun App(state: AppState, bridge: Bridge, keys: KeyRing, device: String, unlock: suspend () -> Boolean) {
    val screen = state.screen
    val context = LocalContext.current
    val showRecording = remember(context) { recordingAvailable(context) }
    val linkNotes = { notes: Notes -> bridge.linkNotes(notes, keys.keystoreKey(KeyKind.Background)) }
    LaunchedEffect(state) { state.notes.start({ bridge.openNotes(device) }, linkNotes) { attendReminders(context.applicationContext, it) } }
    val shownNote = screen.shownNote()
    LaunchedEffect(shownNote) { shownNote?.let { state.notes.seen(it) } }
    BackHandler(enabled = state.canGoBack) { state.back() }
    Column(Modifier.fillMaxSize().background(LocalPalette.current.windowBackground)) {
        Header(screen.title(), back = if (state.canGoBack) ({ state.back() }) else null) {
            when (val current = screen) {
                Screen.Hosts -> {
                    if (showRecording) {
                        TextAction("Recording") { state.open(Screen.Recording) }
                    }
                    TextAction("Notes") { state.open(Screen.Notes("")) }
                    TextAction("Keys") { state.open(Screen.Keys) }
                    TextAction("Add") { state.open(Screen.EditHost(null)) }
                }
                Screen.Recording -> TerminalHeaderActions()
                is Screen.HostTerminal, is Screen.StartedTerminal -> {
                    TerminalHeaderActions()
                    TextAction("Close") { state.askToEnd() }
                }
                is Screen.Notes -> if (current.folder.isEmpty()) {
                    TextAction("Deleted") { state.open(Screen.DeletedNotes) }
                } else {
                    TextAction("Manage") { state.open(Screen.NotesEntry(current.folder, folder = true)) }
                }
                is Screen.Note -> {
                    TextAction("Manage") { state.open(Screen.NotesEntry(current.path, folder = false)) }
                    TextAction("Edit") { state.open(Screen.NoteEditor(current.path)) }
                }
                is Screen.HostDetail -> TextAction("Edit") { state.open(Screen.EditHost(current.id)) }
                else -> Unit
            }
        }
        Column(Modifier.weight(1f).navigationBarsPadding().imePadding()) {
            val name = screen.terminalName()
            if (name != null && state.ending != Ending.No) {
                Question(
                    endQuestion(name),
                    "End",
                    problem = if (state.ending == Ending.Refused) CANNOT_END else null,
                    onConfirm = { state.endTerminal() },
                    onKeep = { state.keepTerminal() },
                )
            }
            EditorNotices(state.notes.editors, (screen as? Screen.NoteEditor)?.path) { state.open(Screen.NoteEditor(it)) }
            ReminderNotice()
            when (val current = screen) {
                Screen.Hosts -> HostsScreen(bridge, state.links, onOpen = { state.open(Screen.HostDetail(it)) }, onAdd = { state.open(Screen.EditHost(null)) })
                Screen.Keys -> KeysScreen(keys, unlock)
                is Screen.Notes -> NotesListScreen(
                    state.notes,
                    current.folder,
                    onSync = { state.open(Screen.NotesSync) },
                    onFolder = { state.open(Screen.Notes(it)) },
                    onNote = { state.open(Screen.Note(it)) },
                )
                Screen.NotesSync -> NotesSyncScreen(state.notes, state.notes::relink)
                Screen.ShareTo -> ShareToScreen(state)
                Screen.DeletedNotes -> DeletedNotesScreen(state.notes)
                is Screen.Note -> NoteScreen(state.notes, current.path)
                is Screen.NoteEditor -> {
                    val editor = state.notes.editors.shown(current.path)
                    LaunchedEffect(current.path, editor) {
                        if (editor == null) {
                            state.notes.editors.open(current.path)
                        }
                    }
                    editor?.let { NoteEditorScreen(state.notes, it) }
                }
                is Screen.NotesEntry -> NotesEntryScreen(state.notes, current.path, current.folder)
                is Screen.EditHost -> EditHostScreen(
                    bridge,
                    state.hostChanges,
                    current.id,
                    onDone = { state.leave(current) },
                    onRemoved = { current.id?.let { state.leaveHost(it) } },
                )
                is Screen.HostDetail -> HostScreen(
                    bridge,
                    keys,
                    state.links,
                    current.id,
                    device,
                    unlock,
                    onKeys = { state.open(Screen.Keys) },
                    onTerminal = { state.open(Screen.HostTerminal(current.id, it.handle, it.name())) },
                    onNewTerminal = { state.open(Screen.NewTerminal(current.id)) },
                )
                is Screen.NewTerminal -> NewTerminalScreen(bridge, state.links, current.id) { folder, command ->
                    state.replace(Screen.StartedTerminal(current.id, folder, command))
                }
                is Screen.StartedTerminal -> StartedTerminal(state, current)
                Screen.Recording -> RecordingTerminal(state)
                is Screen.HostTerminal -> HostTerminal(state, current)
            }
        }
    }
}
