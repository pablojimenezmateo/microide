package dev.pjimenez.microide.ui

private const val FIELD = '\u0000'

private fun place(kind: String, vararg fields: String): String = (listOf(kind) + fields).joinToString(FIELD.toString())

fun Screen.kept(): String? =
    when (this) {
        Screen.Hosts -> place("hosts")
        Screen.Keys -> place("keys")
        is Screen.Notes -> place("notes", folder)
        Screen.NotesSync -> place("notes-sync")
        Screen.DeletedNotes -> place("deleted-notes")
        is Screen.Note -> place("note", path)
        Screen.ShareTo -> place("share-to")
        is Screen.NoteEditor -> place("note-editor", path)
        is Screen.NotesEntry -> place("notes-entry", path, folder.toString())
        is Screen.EditHost -> if (id == null) place("add-host") else place("edit-host", id)
        is Screen.HostDetail -> place("host", id)
        Screen.Recording -> place("recording")
        is Screen.HostTerminal, is Screen.NewTerminal, is Screen.StartedTerminal -> null
    }

fun screenFrom(kept: String): Screen? {
    val fields = kept.split(FIELD)
    val first = fields.getOrNull(1)
    return when (fields[0]) {
        "hosts" -> Screen.Hosts
        "keys" -> Screen.Keys
        "notes" -> first?.let { Screen.Notes(it) }
        "notes-sync" -> Screen.NotesSync
        "deleted-notes" -> Screen.DeletedNotes
        "note" -> first?.let { Screen.Note(it) }
        "share-to" -> Screen.ShareTo
        "note-editor" -> first?.let { Screen.NoteEditor(it) }
        "notes-entry" -> fields.getOrNull(2)?.let { Screen.NotesEntry(fields[1], it.toBoolean()) }
        "add-host" -> Screen.EditHost(null)
        "edit-host" -> first?.let { Screen.EditHost(it) }
        "host" -> first?.let { Screen.HostDetail(it) }
        "recording" -> Screen.Recording
        else -> null
    }
}

fun List<Screen>.kept(): ArrayList<String> = ArrayList(mapNotNull { it.kept() })

fun placesFrom(kept: List<String>?): List<Screen> = kept.orEmpty().mapNotNull(::screenFrom).ifEmpty { listOf(Screen.Hosts) }
