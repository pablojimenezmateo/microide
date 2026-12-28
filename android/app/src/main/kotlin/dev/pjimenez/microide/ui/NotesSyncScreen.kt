package dev.pjimenez.microide.ui

import androidx.compose.runtime.Composable
import androidx.compose.ui.platform.LocalContext
import dev.pjimenez.microide.bridge.KeptTwice
import dev.pjimenez.microide.bridge.NotesState
import dev.pjimenez.microide.bridge.NotesStatus
import dev.pjimenez.microide.sync.PeriodicSync
import dev.pjimenez.microide.ui.theme.Line
import dev.pjimenez.microide.ui.theme.Page
import dev.pjimenez.microide.ui.theme.Question
import dev.pjimenez.microide.ui.theme.SectionTitle
import dev.pjimenez.microide.ui.theme.TextAction
import dev.pjimenez.microide.ui.theme.TextToggle
import dev.pjimenez.microide.ui.theme.Tone

internal fun count(number: Int, one: String, many: String): String = "$number ${if (number == 1) one else many}"

private fun noteName(path: String): String = path.substringAfterLast('/').removeSuffix(".md")

fun NotesStatus.headline(): Pair<String, Tone> =
    when (state) {
        NotesState.Syncing -> "Syncing with $hub…" to Tone.Muted
        NotesState.Synced ->
            if (waiting == 0) "Synced with $hub." to Tone.Ready
            else "${count(waiting, "change waits", "changes wait")} to reach $hub." to Tone.Muted
        NotesState.Offline -> "Offline: ${sentence(reason)} Your notes are on this phone; changes sync later." to Tone.Warning
        NotesState.Stopped -> "Not syncing: ${sentence(reason)}" to Tone.Error
    }

fun NotesStatus.warnings(): List<String> = buildList {
    blocked.forEach { add("${noteName(it.path)} could not be saved on $hub: ${sentence(it.reason)}") }
    if (unreadable > 0) add("$hub could not read ${count(unreadable, "note", "notes")}, such as $firstUnreadable.")
    if (trashError.isNotEmpty()) add("A note removed on the hub could not be moved to Recently deleted: ${sentence(trashError)}")
    if (unkeptVersions > 0) {
        add("${count(unkeptVersions, "note was", "notes were")} not updated from the hub, because the text here could not be kept first: ${sentence(unkeptVersionError)}")
    }
    if (refusedHubPaths > 0) {
        add("The hub listed ${count(refusedHubPaths, "file", "files")} inside its sync folder, such as $firstRefusedHubPath; nothing of them was written here.")
    }
    if (stateSetAside.isNotEmpty()) add("The notes sync state could not be read. It was set aside in $stateSetAside and the notes are linked again.")
    if (otherHubSetAside.isNotEmpty()) {
        add("These notes were last synced with another hub. That sync state was set aside in $otherHubSetAside, and the notes are linked with $hub as new.")
    }
    if (changesRefused.isNotEmpty()) {
        add("The hub refused to report changes made there: ${sentence(changesRefused)} They arrive only when notes sync connects again.")
    }
}

fun KeptTwice.message(): String =
    "This phone and the hub both changed ${noteName(path)}. The hub's text is in the note; this phone's is in ${noteName(copy)}."

fun heldDeletesQuestion(held: Int): String = "The hub removed ${count(held, "note", "notes")} at once. Remove them here too?"

private const val LINKING = "Starting to sync…"

fun NotesPlace.syncLine(): Pair<String, Tone> = when {
    (sync?.heldDeletes ?: 0) > 0 -> heldDeletesQuestion(sync?.heldDeletes ?: 0) to Tone.Warning
    keptTwice.isNotEmpty() -> "${count(keptTwice.size, "note was", "notes were")} kept twice." to Tone.Warning
    else -> syncProblem?.let { "Not syncing: ${sentence(it)}" to Tone.Muted } ?: sync?.headline() ?: (LINKING to Tone.Muted)
}

class NotesActions(val sync: () -> Unit, val relink: () -> Unit, val deleteHeld: () -> Unit, val keepHeld: () -> Unit, val forgetCopies: () -> Unit)

@Composable
fun NotesSyncScreen(notes: NotesPlace, relink: () -> Unit) {
    val context = LocalContext.current
    NotesSyncPage(
        notes.sync,
        notes.syncProblem,
        notes.keptTwice,
        NotesActions(notes::syncNow, relink, notes::approveHeldDeletes, notes::keepHeldDeletes, notes::forgetCopies),
        WhileClosed(PeriodicSync.isOn(context)) { PeriodicSync.setOn(context, it) },
    )
}

class WhileClosed(val on: Boolean, val onChange: (Boolean) -> Unit)

const val WHILE_CLOSED = "Sync while closed"
const val WHILE_CLOSED_MEANS =
    "About hourly, on any network. With the app closed an attachment over 5 MB waits for Wi-Fi."

@Composable
fun NotesSyncPage(status: NotesStatus?, problem: String?, keptTwice: List<KeptTwice>, actions: NotesActions, whileClosed: WhileClosed) {
    Page {
        when {
            problem != null -> {
                Line(sentence(problem), Tone.Warning)
                Line("Notes sync with the host whose settings have Notes hub on, using the background key.", Tone.Muted, small = true)
                TextAction("Try again", onClick = actions.relink)
            }
            status == null -> Line(LINKING, Tone.Muted)
            else -> {
                val (text, tone) = status.headline()
                Line(text, tone)
                TextAction(if (status.state == NotesState.Stopped) "Try again" else "Sync now", onClick = actions.sync)
                HeldDeletes(status.heldDeletes, actions)
                status.warnings().forEach { Line(it, Tone.Warning) }
            }
        }
        if (keptTwice.isNotEmpty()) {
            SectionTitle("Kept twice")
            keptTwice.forEach { Line(it.message(), Tone.Warning) }
            TextAction("Got it", onClick = actions.forgetCopies)
        }
        TextToggle(WHILE_CLOSED, whileClosed.on, whileClosed.onChange)
        Line(WHILE_CLOSED_MEANS, Tone.Muted, small = true)
    }
}

@Composable
private fun HeldDeletes(held: Int, actions: NotesActions) {
    if (held == 0) {
        return
    }
    Question(heldDeletesQuestion(held), "Delete them", onConfirm = actions.deleteHeld, onKeep = actions.keepHeld)
}
