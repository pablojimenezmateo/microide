package dev.pjimenez.microide.reminders

import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import dev.pjimenez.microide.bridge.Bridge
import dev.pjimenez.microide.bridge.Notes
import dev.pjimenez.microide.bridge.secondsNow
import dev.pjimenez.microide.deviceName
import dev.pjimenez.microide.ui.NotesPlace
import dev.pjimenez.microide.ui.load
import kotlin.coroutines.cancellation.CancellationException
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext

fun reminderAct(action: String?, note: String?, now: Long): (Notes) -> Unit = { notes ->
    when {
        note == null -> Unit
        action == ACTION_SNOOZE -> notes.snoozeReminder(note, now)
        action == ACTION_SEE -> notes.seeReminder(note, now)
    }
}

class ReminderReceiver : BroadcastReceiver() {
    private companion object {
        val scope = CoroutineScope(SupervisorJob() + Dispatchers.Main)
    }

    override fun onReceive(context: Context, intent: Intent) {
        val act = reminderAct(intent.action, noteOf(intent), secondsNow())
        val app = context.applicationContext
        val pending = goAsync()
        scope.launch {
            try {
                if (!changedByTheOpenApp(act)) {
                    load { changeInTheClosedApp(app, act) }
                }
            } finally {
                pending.finish()
            }
        }
    }

    private suspend fun changedByTheOpenApp(act: (Notes) -> Unit): Boolean {
        val place = NotesPlace.open ?: return false
        return try {
            place.change(act)
            true
        } catch (_: CancellationException) {
            false
        }
    }

    private suspend fun changeInTheClosedApp(app: Context, act: (Notes) -> Unit) = withContext(Dispatchers.IO) {
        val notes = Bridge(app.filesDir, app.noBackupFilesDir).openNotes(deviceName(app))
        try {
            act(notes)
        } finally {
            try {
                attendReminders(app, notes)
            } finally {
                notes.close()
            }
        }
    }
}
