package dev.pjimenez.microide.bridge

import org.json.JSONArray
import org.json.JSONObject

internal fun answer(text: String): JSONObject {
    val json = JSONObject(text)
    if (!json.getBoolean("ok")) {
        throw BridgeError(json.getString("error"))
    }
    return json
}

internal fun JSONObject.objectOrNull(name: String): JSONObject? = get(name).let { if (it == JSONObject.NULL) null else it as JSONObject }

internal fun endpointFrom(json: JSONObject): Endpoint =
    Endpoint(json.getString("address"), json.getInt("port"), json.getString("user"), json.getString("pinned_key"))

internal fun hostFrom(json: JSONObject): Host =
    Host(
        id = json.getString("id"),
        name = json.getString("name"),
        target = endpointFrom(json),
        jump = json.objectOrNull("jump")?.let { endpointFrom(it) },
        notesHub = json.getBoolean("notes_hub"),
        commands = json.getJSONArray("commands").strings(),
    )

internal fun savedKeysFrom(json: JSONObject): Map<KeyKind, SavedKey?> =
    KeyKind.entries.associateWith { kind ->
        json.objectOrNull(kind.wire)?.let { SavedKey(it.getString("public_key"), it.getString("keystore_key")) }
    }

internal fun hostTerminalFrom(json: JSONObject): HostTerminal =
    HostTerminal(
        handle = json.getLong("handle"),
        root = json.getString("root"),
        cwd = json.getString("cwd"),
        command = if (json.has("command")) json.getString("command") else "",
        clients = json.getInt("clients"),
        exited = json.getBoolean("exited"),
    )

internal fun hostTerminalsFrom(json: JSONObject): HostTerminals {
    val rows = json.getJSONArray("terminals")
    return HostTerminals((0 until rows.length()).map { hostTerminalFrom(rows.getJSONObject(it)) }, json.getBoolean("complete"))
}

internal fun foldersFrom(json: JSONObject): List<String> = json.getJSONArray("roots").strings()

internal fun keyCheckFrom(json: JSONObject): KeyCheck =
    KeyCheck(
        outcome = json.getString("outcome"),
        ready = json.getBoolean("ready"),
        message = json.getString("message"),
        protocol = json.getInt("protocol"),
        release = json.getString("release"),
        hostKey = json.objectOrNull("host_key")?.let {
            HostKeyRefusal(
                Hop.entries.first { hop -> hop.wire == it.getString("hop") },
                it.getString("pinned"),
                it.getString("offered"),
                it.getString("offered_file"),
            )
        },
    )

private fun <T> JSONArray.objects(read: (JSONObject) -> T): List<T> = (0 until length()).map { read(getJSONObject(it)) }

private fun JSONArray.strings(): List<String> = (0 until length()).map { getString(it) }

internal fun notesSyncFrom(json: JSONObject): NotesStatus =
    NotesStatus(
        state = NotesState.entries.first { it.wire == json.getString("state") },
        hub = json.getString("hub"),
        reason = json.getString("reason"),
        waiting = json.getInt("waiting"),
        heldDeletes = json.getInt("held_deletes"),
        blocked = json.getJSONArray("blocked").objects { BlockedNote(it.getString("path"), it.getString("reason")) },
        trashError = json.getString("trash_error"),
        unkeptVersions = json.getInt("unkept_versions"),
        unkeptVersionError = json.getString("unkept_version_error"),
        unreadable = json.getInt("unreadable"),
        firstUnreadable = json.getString("first_unreadable"),
        refusedHubPaths = json.getInt("refused_hub_paths"),
        firstRefusedHubPath = json.getString("first_refused_hub_path"),
        stateSetAside = json.getString("state_set_aside"),
        otherHubSetAside = json.getString("other_hub_set_aside"),
        changesRefused = json.getString("changes_refused"),
    )

internal fun notesNewsFrom(json: JSONObject): NotesNews =
    NotesNews(
        sync = json.objectOrNull("sync")?.let { notesSyncFrom(it) },
        keptTwice = json.getJSONArray("kept_twice").objects { KeptTwice(it.getString("path"), it.getString("copy")) },
        revision = json.getLong("revision"),
    )

internal fun folderListingFrom(json: JSONObject): FolderListing =
    FolderListing(
        folders = json.getJSONArray("folders").strings(),
        notes = json.getJSONArray("notes").objects { NoteEntry(it.getString("name"), it.getLong("modified_ms")) },
    )

internal fun foundNotesFrom(json: JSONObject): List<FoundNote> =
    json.getJSONArray("notes").objects {
        FoundNote(it.getString("folder"), it.getString("name"), it.getLong("modified_ms"), it.getString("line"))
    }

internal fun notesFoldersFrom(json: JSONObject): List<String> = json.getJSONArray("folders").strings()

private fun noteRunFrom(json: JSONObject): NoteRun =
    NoteRun(
        text = json.getString("text"),
        strong = json.getBoolean("strong"),
        emphasis = json.getBoolean("emphasis"),
        code = json.getBoolean("code"),
        strike = json.getBoolean("strike"),
        link = json.getString("link"),
    )

internal fun noteBlockFrom(json: JSONObject): NoteBlock {
    val lines = json.getJSONArray("lines")
    return NoteBlock(
        kind = BlockKind.entries.first { it.wire == json.getString("kind") },
        lines = (0 until lines.length()).map { at -> lines.getJSONArray(at).objects { noteRunFrom(it) } },
        level = json.getInt("level"),
        quote = json.getInt("quote"),
        indent = json.getInt("indent"),
        marker = BlockMarker.entries.first { it.wire == json.getString("marker") },
        ordinal = json.getInt("ordinal"),
        aligns = json.getJSONArray("aligns").strings(),
        image = json.getString("image"),
        sourceLine = json.getInt("source_line"),
        sourceText = json.getString("source_text"),
    )
}

internal fun noteReadingFrom(json: JSONObject): NoteReading =
    NoteReading(json.getString("text"), json.getJSONArray("blocks").objects { noteBlockFrom(it) })

internal fun reminderChoicesFrom(json: JSONObject): List<ReminderChoice> =
    json.getJSONArray("choices").objects { ReminderChoice(it.getString("label"), it.getString("when")) }

internal fun noteRemindersFrom(json: JSONObject): List<NoteReminder> =
    json.getJSONArray("reminders").objects { NoteReminder(it.getString("note"), it.getString("label"), it.getBoolean("unseen")) }

internal fun reminderRoundFrom(json: JSONObject): ReminderRound =
    ReminderRound(
        unseen = json.getJSONArray("unseen").objects {
            UnseenReminder(it.getString("note"), it.getString("title"), it.getString("line"), it.getBoolean("rings"))
        },
        nextDue = json.getLong("next_due").takeIf { it != 0L },
    )

internal fun deletedNotesFrom(json: JSONObject): List<DeletedNote> =
    json.getJSONArray("deleted").objects {
        DeletedNote(it.getString("id"), it.getString("name"), it.getString("folder"), it.getBoolean("is_folder"), it.getLong("deleted_ms"))
    }
