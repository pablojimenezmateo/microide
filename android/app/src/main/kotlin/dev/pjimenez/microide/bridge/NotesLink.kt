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
    val keptTwice: List<KeptTwice> = emptyList(),
    val trashError: String = "",
    val unreadable: Int = 0,
    val firstUnreadable: String = "",
    val refusedHubPaths: Int = 0,
    val firstRefusedHubPath: String = "",
    val stateSetAside: String = "",
    val otherHubSetAside: String = "",
)

class NotesLink internal constructor(private val handle: Long) {
    val wakeFd: Int get() = NativeBridge.notesWakeFd(handle)

    fun status(): NotesStatus = notesStatusFrom(answer(NativeBridge.notesStatus(handle)))

    fun sync() = NativeBridge.notesSync(handle)

    fun keepHeldDeletes() = NativeBridge.notesKeepHeldDeletes(handle)

    fun approveHeldDeletes() = NativeBridge.notesApproveHeldDeletes(handle)

    fun close() = NativeBridge.notesClose(handle)
}
