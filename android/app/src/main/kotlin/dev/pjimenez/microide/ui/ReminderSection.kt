package dev.pjimenez.microide.ui

import android.Manifest
import android.content.Context
import android.content.Intent
import android.content.pm.PackageManager
import android.net.Uri
import android.provider.Settings
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.foundation.layout.Row
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.platform.LocalContext
import dev.pjimenez.microide.bridge.NoteReminder
import dev.pjimenez.microide.bridge.ReminderChoice
import dev.pjimenez.microide.bridge.reminderChoices
import dev.pjimenez.microide.bridge.reminderPreview
import dev.pjimenez.microide.bridge.secondsNow
import dev.pjimenez.microide.reminders.AndroidReminderPhone
import dev.pjimenez.microide.reminders.ReminderTrouble
import dev.pjimenez.microide.ui.theme.Line
import dev.pjimenez.microide.ui.theme.SectionTitle
import dev.pjimenez.microide.ui.theme.TextAction
import dev.pjimenez.microide.ui.theme.Tone
import kotlinx.coroutines.launch

fun NoteReminder.shown(): String =
    listOfNotNull("Reminder rang".takeIf { unseen }, "Reminder: $label".takeIf { isPending }).joinToString(" · ")

@Composable
fun ReminderLine(reminder: NoteReminder) = Line(reminder.shown(), if (reminder.unseen) Tone.Accent else Tone.Muted, small = true)

private data class ReminderPage(val choices: List<ReminderChoice>, val reminder: NoteReminder?)

@Composable
fun ReminderSection(notes: NotesPlace, path: String) {
    val context = LocalContext.current
    var page by remember { mutableStateOf<Loaded<ReminderPage>?>(null) }
    var typing by rememberSaveable { mutableStateOf(false) }
    var problem by rememberSaveable { mutableStateOf<String?>(null) }
    val scope = rememberCoroutineScope()
    val askToShow = rememberLauncherForActivityResult(ActivityResultContracts.RequestPermission()) { notes.attendReminders() }
    LaunchedEffect(path, notes.revision) {
        page = notes.read { ReminderPage(reminderChoices(), it.reminders(secondsNow())[path]) }
    }

    suspend fun remind(typed: String): String? = notes.change { it.remind(path, typed, secondsNow()) }.also { refused ->
        if (refused == null && context.checkSelfPermission(Manifest.permission.POST_NOTIFICATIONS) != PackageManager.PERMISSION_GRANTED) {
            askToShow.launch(Manifest.permission.POST_NOTIFICATIONS)
        }
    }

    SectionTitle("Reminder")
    when (val current = page) {
        null -> Unit
        is Loaded.Failed -> Line(current.message, Tone.Error)
        is Loaded.Ready -> {
            val (choices, reminder) = current.value
            reminder?.let { ReminderLine(it) }
            if (typing) {
                NameEditor("Remind me", "", "Remind", onDone = { typing = false }, preview = { WhenPreview(notes, path, it) }, submit = ::remind)
            } else {
                choices.forEach { choice -> TextAction(choice.label) { scope.launch { problem = remind(choice.typed) } } }
                TextAction("Remind Me…") {
                    problem = null
                    typing = true
                }
                if (reminder?.isPending == true) {
                    TextAction("Remove Reminder") { scope.launch { problem = notes.change { it.removeReminder(path, secondsNow()) } } }
                }
            }
        }
    }
    problem?.let { Line(it, Tone.Error) }
}

@Composable
private fun WhenPreview(notes: NotesPlace, path: String, typed: String) {
    var text by remember { mutableStateOf("") }
    LaunchedEffect(path, typed) { (notes.read { reminderPreview(path, typed, secondsNow()) } as? Loaded.Ready)?.let { text = it.value } }
    Line(text, Tone.Muted)
}

fun ReminderTrouble.told(): String =
    when (this) {
        ReminderTrouble.Hidden -> "Reminders cannot be shown: notifications are off for this app."
        ReminderTrouble.Late -> "Reminders may ring late: exact alarms are not allowed for this app."
    }

private fun ReminderTrouble.setting(context: Context): Intent =
    when (this) {
        ReminderTrouble.Hidden -> Intent(Settings.ACTION_APP_NOTIFICATION_SETTINGS).putExtra(Settings.EXTRA_APP_PACKAGE, context.packageName)
        ReminderTrouble.Late -> Intent(Settings.ACTION_REQUEST_SCHEDULE_EXACT_ALARM, Uri.fromParts("package", context.packageName, null))
    }

@Composable
fun ReminderNotice() {
    val trouble = AndroidReminderPhone.trouble ?: return
    val context = LocalContext.current
    Line(trouble.told(), Tone.Warning)
    Row {
        TextAction("Settings") { context.startActivity(trouble.setting(context)) }
        TextAction("Got it") { AndroidReminderPhone(context).acknowledge(trouble) }
    }
}
