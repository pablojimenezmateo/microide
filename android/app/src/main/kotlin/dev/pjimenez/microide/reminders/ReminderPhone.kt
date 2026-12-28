package dev.pjimenez.microide.reminders

import dev.pjimenez.microide.bridge.ReminderRound
import dev.pjimenez.microide.bridge.UnseenReminder

enum class ReminderTrouble { Hidden, Late }

interface ReminderPhone {
    val canShow: Boolean
    val canRingOnTime: Boolean
    val shown: Set<String>
    var told: ReminderTrouble?

    fun arm(due: Long, onTime: Boolean)

    fun disarm()

    fun wakeForReminders(wanted: Boolean)

    fun show(reminder: UnseenReminder)

    fun takeDown(note: String)

    fun report(trouble: ReminderTrouble?)
}

fun ReminderPhone.carryOut(round: ReminderRound) {
    val hasReminders = round.nextDue != null || round.unseen.isNotEmpty()
    wakeForReminders(hasReminders)

    val shownBefore = shown
    (shownBefore - round.unseen.map { it.note }.toSet()).forEach(::takeDown)
    round.unseen.filter { it.rings || it.note !in shownBefore }.forEach(::show)

    if (round.nextDue == null) disarm() else arm(round.nextDue, canRingOnTime)

    val trouble = when {
        !canShow -> ReminderTrouble.Hidden
        !canRingOnTime -> ReminderTrouble.Late
        else -> null
    }
    if (told != trouble) {
        told = null
    }
    report(trouble.takeIf { hasReminders })
}
