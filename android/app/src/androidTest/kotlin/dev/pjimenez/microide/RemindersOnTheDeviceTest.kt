package dev.pjimenez.microide

import android.Manifest
import android.app.Notification
import android.app.NotificationManager
import android.app.PendingIntent
import android.content.ComponentName
import android.content.Context
import android.content.Intent
import android.content.pm.PackageManager
import android.os.ParcelFileDescriptor
import android.os.SystemClock
import androidx.test.ext.junit.runners.AndroidJUnit4
import androidx.test.platform.app.InstrumentationRegistry
import dev.pjimenez.microide.bridge.Bridge
import dev.pjimenez.microide.bridge.Notes
import dev.pjimenez.microide.bridge.secondsNow
import dev.pjimenez.microide.reminders.ACTION_RING
import dev.pjimenez.microide.reminders.AndroidReminderPhone
import dev.pjimenez.microide.reminders.ReminderReceiver
import dev.pjimenez.microide.reminders.attendReminders
import dev.pjimenez.microide.ui.NotesPlace
import java.io.File
import org.junit.After
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Before
import org.junit.Test
import org.junit.runner.RunWith

private const val NOTE = "reminder test #1 %41.md"
private const val HOUR = 60 * 60L

@RunWith(AndroidJUnit4::class)
class RemindersOnTheDeviceTest {
    private val instrumentation = InstrumentationRegistry.getInstrumentation()
    private val context: Context = instrumentation.targetContext
    private val notifications = context.getSystemService(NotificationManager::class.java)
    private val note = File(context.filesDir, "notes/$NOTE")
    private val reminder = File(context.filesDir, "notes/.reminders/$NOTE")
    private val now = secondsNow()

    private fun <T> withNotes(act: (Notes) -> T): T {
        val notes = Bridge(context.filesDir, context.noBackupFilesDir).openNotes("test phone")
        return try {
            act(notes)
        } finally {
            notes.close()
        }
    }

    private fun attend() = withNotes { attendReminders(context, it) }

    @Before
    fun oneNoteWithoutAReminder() {
        instrumentation.uiAutomation.grantRuntimePermission(context.packageName, Manifest.permission.POST_NOTIFICATIONS)
        instrumentation.runOnMainSync { NotesPlace.open?.shutDown() }
        note.parentFile!!.mkdirs()
        note.writeText("# Ship it\n")
        reminder.delete()
        attend()
    }

    @After
    fun leaveNoReminder() {
        reminder.delete()
        attend()
        note.delete()
    }

    private fun shown(): Notification? =
        notifications.activeNotifications.find { it.tag == NOTE && it.id == AndroidReminderPhone.NOTIFICATION_ID }?.notification

    private fun isArmed(): Boolean =
        PendingIntent.getBroadcast(
            context,
            0,
            Intent(context, ReminderReceiver::class.java).setAction(ACTION_RING),
            PendingIntent.FLAG_NO_CREATE or PendingIntent.FLAG_IMMUTABLE,
        ) != null

    private fun receiverIsEnabled(): Boolean =
        context.packageManager.getComponentEnabledSetting(ComponentName(context, ReminderReceiver::class.java)) ==
            PackageManager.COMPONENT_ENABLED_STATE_ENABLED

    private fun alarms(): String =
        ParcelFileDescriptor.AutoCloseInputStream(instrumentation.uiAutomation.executeShellCommand("dumpsys alarm"))
            .bufferedReader().use { it.readText() }

    private fun await(what: String, reached: () -> Boolean) {
        val deadline = SystemClock.uptimeMillis() + 10_000
        while (!reached()) {
            assertTrue(what, SystemClock.uptimeMillis() < deadline)
            SystemClock.sleep(20)
        }
    }

    private fun ring() {
        withNotes {
            it.remind(NOTE, "1h", now - 2 * HOUR)
            attendReminders(context, it)
        }
        await("the reminder is shown") { shown() != null }
    }

    @Test
    fun theNextDueTimeIsArmedAndARemovedReminderLeavesNoAlarm() {
        assertFalse("no reminder, no alarm", isArmed())
        assertFalse("and nothing listens", receiverIsEnabled())
        withNotes {
            it.remind(NOTE, "1h", now)
            attendReminders(context, it)
        }
        assertTrue(isArmed())
        assertTrue("a reboot is heard", receiverIsEnabled())
        assertTrue("the alarm is set for the due time", "${(now + HOUR) * 1000}" in alarms())
        withNotes {
            it.removeReminder(NOTE, now)
            attendReminders(context, it)
        }
        assertFalse(isArmed())
        assertFalse(receiverIsEnabled())
    }

    @Test
    fun anOverdueReminderShowsWhenItWasDueWithItsTwoActions() {
        ring()
        val extras = shown()!!.extras
        assertTrue(extras.getString(Notification.EXTRA_TITLE)!!.startsWith("Reminder: reminder test #1 %41, was due "))
        assertEquals("Ship it", extras.getString(Notification.EXTRA_TEXT))
        assertEquals(listOf("Snooze 15 min", "Open Note"), shown()!!.actions.map { it.title.toString() })
    }

    @Test
    fun aReminderSeenOnAPcTakesItsNotificationDown() {
        ring()
        assertTrue(reminder.delete())
        attend()
        await("the notification goes") { shown() == null }
    }

    @Test
    fun aSnoozeWithTheAppClosedArmsTheReminderAgain() {
        ring()
        shown()!!.actions[0].actionIntent.send()
        await("the notification goes and the snooze is armed") { shown() == null && isArmed() }
        assertTrue("the PC can follow", reminder.exists())
    }

    @Test
    fun aDismissedReminderIsAcknowledged() {
        ring()
        shown()!!.deleteIntent.send()
        await("the reminder's file goes") { !reminder.exists() }
        await("with nothing left to wake for") { !receiverIsEnabled() }
    }

    @Test
    fun theAlarmRingsWithTheAppClosed() {
        withNotes {
            it.remind(NOTE, "1h", secondsNow() - HOUR + 2)
            attendReminders(context, it)
        }
        await("the alarm rings it") { shown() != null }
    }
}
