package dev.pjimenez.microide.reminders

import android.app.AlarmManager
import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.PendingIntent
import android.content.ComponentName
import android.content.Context
import android.content.Intent
import android.content.pm.PackageManager
import android.net.Uri
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import androidx.core.content.edit
import dev.pjimenez.microide.MainActivity
import dev.pjimenez.microide.R
import dev.pjimenez.microide.bridge.Notes
import dev.pjimenez.microide.bridge.UnseenReminder
import dev.pjimenez.microide.bridge.secondsNow

const val ACTION_RING = "dev.pjimenez.microide.RING_REMINDERS"
const val ACTION_SNOOZE = "dev.pjimenez.microide.SNOOZE_REMINDER"
const val ACTION_SEE = "dev.pjimenez.microide.SEE_REMINDER"
const val ACTION_OPEN_NOTE = "dev.pjimenez.microide.OPEN_NOTE"

private const val NOTE_SCHEME = "note"

private fun noteUri(note: String): Uri = Uri.fromParts(NOTE_SCHEME, note, null)

fun noteOf(intent: Intent): String? = intent.data?.takeIf { it.scheme == NOTE_SCHEME }?.schemeSpecificPart

fun attendReminders(context: Context, notes: Notes) = AndroidReminderPhone(context).carryOut(notes.ringDue(secondsNow()))

class AndroidReminderPhone(private val context: Context) : ReminderPhone {
    companion object {
        const val CHANNEL = "reminders"
        const val NOTIFICATION_ID = 1
        private const val FILE = "reminders"
        private const val TOLD = "told"
        private const val QUIET_GROUP = "quiet"

        var trouble by mutableStateOf<ReminderTrouble?>(null)
            private set
    }

    private val alarms = context.getSystemService(AlarmManager::class.java)
    private val notifications = context.getSystemService(NotificationManager::class.java)
    private val kept = context.getSharedPreferences(FILE, Context.MODE_PRIVATE)

    override val canShow: Boolean
        get() = notifications.areNotificationsEnabled() &&
            notifications.getNotificationChannel(CHANNEL)?.importance != NotificationManager.IMPORTANCE_NONE

    override val canRingOnTime: Boolean get() = alarms.canScheduleExactAlarms()

    override val shown: Set<String>
        get() = notifications.activeNotifications.filter { it.id == NOTIFICATION_ID }.mapNotNull { it.tag }.toSet()

    override var told: ReminderTrouble?
        get() = kept.getString(TOLD, null)?.let { name -> ReminderTrouble.entries.find { it.name == name } }
        set(value) = kept.edit { putString(TOLD, value?.name) }

    private fun broadcast(action: String, note: String?, flags: Int): PendingIntent? =
        PendingIntent.getBroadcast(
            context,
            0,
            Intent(context, ReminderReceiver::class.java).setAction(action).setData(note?.let(::noteUri)),
            flags or PendingIntent.FLAG_IMMUTABLE,
        )

    private fun opened(note: String): PendingIntent =
        PendingIntent.getActivity(
            context,
            0,
            Intent(context, MainActivity::class.java).setAction(ACTION_OPEN_NOTE).setData(noteUri(note)),
            PendingIntent.FLAG_IMMUTABLE,
        )

    override fun arm(due: Long, onTime: Boolean) {
        val ring = broadcast(ACTION_RING, null, 0)!!
        if (onTime) {
            alarms.setExactAndAllowWhileIdle(AlarmManager.RTC_WAKEUP, due * 1000, ring)
        } else {
            alarms.setAndAllowWhileIdle(AlarmManager.RTC_WAKEUP, due * 1000, ring)
        }
    }

    override fun disarm() {
        val armed = broadcast(ACTION_RING, null, PendingIntent.FLAG_NO_CREATE) ?: return
        alarms.cancel(armed)
        armed.cancel()
    }

    override fun wakeForReminders(wanted: Boolean) =
        context.packageManager.setComponentEnabledSetting(
            ComponentName(context, ReminderReceiver::class.java),
            if (wanted) PackageManager.COMPONENT_ENABLED_STATE_ENABLED else PackageManager.COMPONENT_ENABLED_STATE_DEFAULT,
            PackageManager.DONT_KILL_APP,
        )

    override fun show(reminder: UnseenReminder) {
        notifications.createNotificationChannel(NotificationChannel(CHANNEL, "Reminders", NotificationManager.IMPORTANCE_HIGH))
        val open = opened(reminder.note)
        val notification = Notification.Builder(context, CHANNEL)
            .setSmallIcon(R.drawable.ic_reminder)
            .setContentTitle(reminder.title)
            .setContentText(reminder.line)
            .setCategory(Notification.CATEGORY_REMINDER)
            .setContentIntent(open)
            .setDeleteIntent(broadcast(ACTION_SEE, reminder.note, 0))
            .addAction(Notification.Action.Builder(null, "Snooze 15 min", broadcast(ACTION_SNOOZE, reminder.note, 0)).build())
            .addAction(Notification.Action.Builder(null, "Open Note", open).build())
        if (!reminder.rings) {
            notification.setGroup(QUIET_GROUP).setGroupAlertBehavior(Notification.GROUP_ALERT_SUMMARY)
        }
        notifications.notify(reminder.note, NOTIFICATION_ID, notification.build())
    }

    override fun takeDown(note: String) = notifications.cancel(note, NOTIFICATION_ID)

    override fun report(trouble: ReminderTrouble?) {
        Companion.trouble = trouble?.takeIf { it != told }
    }

    fun acknowledge(trouble: ReminderTrouble) {
        told = trouble
        report(trouble)
    }
}
