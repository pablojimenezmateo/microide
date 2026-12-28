package dev.pjimenez.microide.bridge

import java.io.File

enum class NotesState(val wire: String) {
    Syncing("syncing"),
    Synced("synced"),
    Offline("offline"),
    Stopped("stopped"),
}

data class SyncConditions(val inBackground: Boolean, val onWifi: Boolean)

data class KeptTwice(val path: String, val copy: String)

data class BlockedNote(val path: String, val reason: String)

data class NotesStatus(
    val state: NotesState,
    val hub: String,
    val reason: String = "",
    val waiting: Int = 0,
    val heldDeletes: Int = 0,
    val blocked: List<BlockedNote> = emptyList(),
    val trashError: String = "",
    val unkeptVersions: Int = 0,
    val unkeptVersionError: String = "",
    val unreadable: Int = 0,
    val firstUnreadable: String = "",
    val refusedHubPaths: Int = 0,
    val firstRefusedHubPath: String = "",
    val stateSetAside: String = "",
    val otherHubSetAside: String = "",
    val changesRefused: String = "",
)

data class NotesNews(val sync: NotesStatus?, val keptTwice: List<KeptTwice>, val revision: Long)

data class NoteEntry(val name: String, val modifiedMillis: Long)

data class FolderListing(val folders: List<String>, val notes: List<NoteEntry>)

data class FoundNote(val folder: String, val name: String, val modifiedMillis: Long, val line: String)

enum class BlockKind(val wire: String) {
    Paragraph("paragraph"),
    Heading("heading"),
    Code("code"),
    FrontMatter("front_matter"),
    Rule("rule"),
    Table("table"),
    Image("image"),
}

enum class BlockMarker(val wire: String) {
    None("none"),
    Bullet("bullet"),
    Ordered("ordered"),
    TaskOpen("task_open"),
    TaskDone("task_done"),
}

data class NoteRun(
    val text: String,
    val strong: Boolean = false,
    val emphasis: Boolean = false,
    val code: Boolean = false,
    val strike: Boolean = false,
    val link: String = "",
)

data class NoteBlock(
    val kind: BlockKind,
    val lines: List<List<NoteRun>> = emptyList(),
    val level: Int = 0,
    val quote: Int = 0,
    val indent: Int = 0,
    val marker: BlockMarker = BlockMarker.None,
    val ordinal: Int = 0,
    val aligns: List<String> = emptyList(),
    val image: String = "",
    val sourceLine: Int = 0,
    val sourceText: String = "",
)

data class DeletedNote(val id: String, val name: String, val folder: String, val isFolder: Boolean, val deletedMillis: Long)

data class SavedNote(val text: String, val copy: String)

data class NoteReading(val text: String, val blocks: List<NoteBlock>)

const val QUICK_NOTE = "notes.md"

fun childPath(folder: String, name: String): String = if (folder.isEmpty()) name else "$folder/$name"

fun notePath(folder: String, name: String): String = childPath(folder, "$name.md")

fun parentOf(path: String): String = path.substringBeforeLast('/', "")

fun Notes.holds(path: String, isFolder: Boolean): Boolean {
    val listing = list(parentOf(path))
    val name = path.substringAfterLast('/')
    return if (isFolder) name in listing.folders else listing.notes.any { "${it.name}.md" == name }
}

class Notes internal constructor(internal val handle: Long) {
    val wakeFd: Int get() = NativeBridge.notesWakeFd(handle)

    fun news(): NotesNews = notesNewsFrom(answer(NativeBridge.notesStatus(handle)))

    fun sync() = NativeBridge.notesSync(handle)

    fun unlink() = NativeBridge.notesUnlink(handle)

    fun syncUnder(conditions: SyncConditions) = NativeBridge.notesSyncUnder(handle, conditions.inBackground, conditions.onWifi)

    fun keepHeldDeletes() = NativeBridge.notesKeepHeldDeletes(handle)

    fun approveHeldDeletes() = NativeBridge.notesApproveHeldDeletes(handle)

    fun list(folder: String): FolderListing = folderListingFrom(answer(NativeBridge.notesList(handle, folder)))

    fun folders(): List<String> = notesFoldersFrom(answer(NativeBridge.notesFolders(handle)))

    fun find(query: String): List<FoundNote> = foundNotesFrom(answer(NativeBridge.notesFind(handle, query)))

    fun createNote(folder: String, name: String) {
        answer(NativeBridge.notesCreate(handle, folder, name))
    }

    fun createFolder(parent: String, name: String) {
        answer(NativeBridge.notesCreateFolder(handle, parent, name))
    }

    fun rename(path: String, newName: String) {
        answer(NativeBridge.notesRename(handle, path, newName))
    }

    fun move(path: String, destination: String) {
        answer(NativeBridge.notesMove(handle, path, destination))
    }

    fun delete(path: String) {
        answer(NativeBridge.notesDelete(handle, path))
    }

    fun deleted(): List<DeletedNote> = deletedNotesFrom(answer(NativeBridge.notesDeleted(handle)))

    fun restore(id: String) {
        answer(NativeBridge.notesRestore(handle, id))
    }

    fun read(path: String): NoteReading = noteReadingFrom(answer(NativeBridge.notesRead(handle, path)))

    fun attach(note: String, source: File, name: String): String =
        answer(NativeBridge.notesAttach(handle, note, source.path, name)).getString("link")

    fun append(path: String, text: String) {
        answer(NativeBridge.notesAppend(handle, path, text))
    }

    fun save(path: String, base: String, text: String): SavedNote =
        answer(NativeBridge.notesSave(handle, path, base, text)).let { SavedNote(it.getString("text"), it.getString("copy")) }

    fun wasSaved(path: String, base: String, text: String): Boolean = NativeBridge.notesWasSaved(handle, path, base, text)

    fun toggleTask(path: String, line: Int, shown: String) {
        answer(NativeBridge.notesToggleTask(handle, path, line, shown))
    }

    fun reminders(now: Long): Map<String, NoteReminder> =
        noteRemindersFrom(answer(NativeBridge.notesReminders(handle, now))).associateBy { it.note }

    fun remind(path: String, typed: String, now: Long) {
        answer(NativeBridge.notesRemind(handle, path, typed, now))
    }

    fun removeReminder(path: String, now: Long) {
        answer(NativeBridge.notesRemoveReminder(handle, path, now))
    }

    fun snoozeReminder(path: String, now: Long) {
        answer(NativeBridge.notesSnoozeReminder(handle, path, now))
    }

    fun seeReminder(path: String, now: Long) {
        answer(NativeBridge.notesSeeReminder(handle, path, now))
    }

    fun ringDue(now: Long): ReminderRound = reminderRoundFrom(answer(NativeBridge.notesRingDue(handle, now)))

    fun close() = NativeBridge.notesClose(handle)
}
