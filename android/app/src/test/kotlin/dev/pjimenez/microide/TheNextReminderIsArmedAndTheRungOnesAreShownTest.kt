package dev.pjimenez.microide

import dev.pjimenez.microide.bridge.NoteReminder
import dev.pjimenez.microide.bridge.ReminderRound
import dev.pjimenez.microide.bridge.UnseenReminder
import dev.pjimenez.microide.reminders.ReminderPhone
import dev.pjimenez.microide.reminders.ReminderTrouble
import dev.pjimenez.microide.reminders.carryOut
import dev.pjimenez.microide.ui.shown
import java.io.File
import javax.xml.parsers.DocumentBuilderFactory
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test
import org.w3c.dom.Element

class TheNextReminderIsArmedAndTheRungOnesAreShownTest {
    private class FakePhone : ReminderPhone {
        override var canShow = true
        override var canRingOnTime = true
        override val shown = mutableSetOf<String>()
        override var told: ReminderTrouble? = null
        var armed: Pair<Long, Boolean>? = null
        var isWoken = false
        var reported: ReminderTrouble? = null
        val alerted = mutableListOf<String>()
        val shownAgain = mutableListOf<String>()

        override fun arm(due: Long, onTime: Boolean) {
            armed = due to onTime
        }

        override fun disarm() {
            armed = null
        }

        override fun wakeForReminders(wanted: Boolean) {
            isWoken = wanted
        }

        override fun show(reminder: UnseenReminder) {
            shown += reminder.note
            (if (reminder.rings) alerted else shownAgain) += reminder.note
        }

        override fun takeDown(note: String) {
            shown -= note
        }

        override fun report(trouble: ReminderTrouble?) {
            reported = trouble?.takeIf { it != told }
        }
    }

    private val phone = FakePhone()

    private fun rung(note: String, rings: Boolean) = UnseenReminder(note, "Reminder: $note", "", rings)

    private fun carryOut(nextDue: Long?, vararg unseen: UnseenReminder) = phone.carryOut(ReminderRound(unseen.toList(), nextDue))

    @Test
    fun theNextDueTimeIsTheOneAlarmAndNoReminderMeansNoAlarm() {
        carryOut(200)
        carryOut(100)
        assertEquals("the alarm is moved, not added", 100L to true, phone.armed)
        assertTrue("a reboot or a new time zone wakes the app", phone.isWoken)
        carryOut(null)
        assertNull(phone.armed)
        assertEquals("and nothing wakes the app any more", false, phone.isWoken)
    }

    @Test
    fun aRungReminderAlertsOnceAndStaysUntilItIsSeen() {
        carryOut(null, rung("a.md", rings = true))
        carryOut(null, rung("a.md", rings = false))
        assertEquals(listOf("a.md"), phone.alerted)
        assertEquals("one that is shown is left as it is", emptyList<String>(), phone.shownAgain)
        assertTrue("its notification has to be answered", phone.isWoken)
        carryOut(null)
        assertEquals("seen here or on a PC, it goes", emptySet<String>(), phone.shown)
    }

    @Test
    fun aReminderThatRingsAgainWhileItIsShownAlertsAgain() {
        carryOut(200, rung("a.md", rings = true))
        carryOut(300, rung("a.md", rings = true))
        assertEquals(listOf("a.md", "a.md"), phone.alerted)
    }

    @Test
    fun afterARebootAnUnseenReminderIsShownAgainWithoutASound() {
        carryOut(null, rung("a.md", rings = false))
        assertEquals(setOf("a.md"), phone.shown)
        assertEquals(emptyList<String>(), phone.alerted)
    }

    @Test
    fun withoutExactAlarmsTheReminderIsStillArmedAndTheUserIsToldOnce() {
        phone.canRingOnTime = false
        carryOut(null)
        assertNull("without a reminder there is nothing to tell", phone.reported)
        carryOut(100)
        assertEquals(100L to false, phone.armed)
        assertEquals(ReminderTrouble.Late, phone.reported)
        phone.told = ReminderTrouble.Late
        carryOut(200)
        assertNull("it was told", phone.reported)

        phone.canRingOnTime = true
        carryOut(200)
        phone.canRingOnTime = false
        carryOut(200)
        assertEquals("allowed and taken away again, it is told again", ReminderTrouble.Late, phone.reported)
    }

    @Test
    fun withoutNotificationsTheUserIsToldThatRemindersCannotBeShown() {
        phone.canShow = false
        phone.canRingOnTime = false
        carryOut(100)
        assertEquals(ReminderTrouble.Hidden, phone.reported)
    }

    @Test
    fun aRowSaysWhatIsPendingAndWhatRang() {
        assertEquals("Reminder: 14:30", NoteReminder("a.md", "14:30", unseen = false).shown())
        assertEquals("Reminder rang", NoteReminder("a.md", "", unseen = true).shown())
        assertEquals("Reminder rang · Reminder: every day 09:00", NoteReminder("a.md", "every day 09:00", unseen = true).shown())
    }

    @Test
    fun theReceiverSleepsUntilThereIsAReminderAndHearsEveryChangeOfTheClock() {
        val manifest = DocumentBuilderFactory.newInstance().newDocumentBuilder().parse(File("src/main/AndroidManifest.xml"))
        val receiver = manifest.getElementsByTagName("receiver").item(0) as Element
        assertEquals("false", receiver.getAttribute("android:enabled"))
        assertEquals("false", receiver.getAttribute("android:exported"))
        val actions = receiver.getElementsByTagName("action")
        assertEquals(
            setOf(
                "android.intent.action.BOOT_COMPLETED",
                "android.intent.action.MY_PACKAGE_REPLACED",
                "android.intent.action.TIME_SET",
                "android.intent.action.TIMEZONE_CHANGED",
                "android.app.action.SCHEDULE_EXACT_ALARM_PERMISSION_STATE_CHANGED",
            ),
            (0 until actions.length).map { (actions.item(it) as Element).getAttribute("android:name") }.toSet(),
        )
    }
}
