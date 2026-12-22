package dev.pjimenez.microide.bridge

enum class NotesState(val wire: String) {
    Syncing("syncing"),
    Synced("synced"),
    Offline("offline"),
    Stopped("stopped"),
}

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
    val unreadable: Int = 0,
    val firstUnreadable: String = "",
    val refusedHubPaths: Int = 0,
    val firstRefusedHubPath: String = "",
    val stateSetAside: String = "",
    val otherHubSetAside: String = "",
)

data class NotesNews(val sync: NotesStatus?, val keptTwice: List<KeptTwice>, val revision: Long)

data class NoteEntry(val name: String, val modifiedMillis: Long)

data class FolderListing(val folders: List<String>, val notes: List<NoteEntry>)

data class FoundNote(val folder: String, val name: String, val modifiedMillis: Long, val line: String)

fun childPath(folder: String, name: String): String = if (folder.isEmpty()) name else "$folder/$name"

fun notePath(folder: String, name: String): String = childPath(folder, "$name.md")

class Notes internal constructor(internal val handle: Long) {
    val wakeFd: Int get() = NativeBridge.notesWakeFd(handle)

    fun news(): NotesNews = notesNewsFrom(answer(NativeBridge.notesStatus(handle)))

    fun sync() = NativeBridge.notesSync(handle)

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

    fun close() = NativeBridge.notesClose(handle)
}
