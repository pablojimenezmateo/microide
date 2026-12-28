package dev.pjimenez.microide.bridge

data class ReminderChoice(val label: String, val typed: String)

data class NoteReminder(val note: String, val label: String, val unseen: Boolean) {
    val isPending: Boolean get() = label.isNotEmpty()
}

data class UnseenReminder(val note: String, val title: String, val line: String, val rings: Boolean)

data class ReminderRound(val unseen: List<UnseenReminder>, val nextDue: Long?)

fun secondsNow(): Long = System.currentTimeMillis() / 1000

fun reminderChoices(): List<ReminderChoice> = reminderChoicesFrom(answer(NativeBridge.reminderChoices()))

fun reminderPreview(note: String, typed: String, now: Long): String =
    answer(NativeBridge.reminderPreview(note, typed, now)).getString("text")
