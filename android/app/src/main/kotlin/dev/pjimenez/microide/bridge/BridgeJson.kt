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
        commands = json.getJSONArray("commands").let { list -> (0 until list.length()).map { list.getString(it) } },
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

internal fun foldersFrom(json: JSONObject): List<String> {
    val roots = json.getJSONArray("roots")
    return (0 until roots.length()).map { roots.getString(it) }
}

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

internal fun notesStatusFrom(json: JSONObject): NotesStatus =
    NotesStatus(
        state = NotesState.entries.first { it.wire == json.getString("state") },
        hub = json.getString("hub"),
        reason = json.getString("reason"),
        waiting = json.getInt("waiting"),
        heldDeletes = json.getInt("held_deletes"),
        blocked = json.getJSONArray("blocked").objects { BlockedNote(it.getString("path"), it.getString("reason")) },
        keptTwice = json.getJSONArray("kept_twice").objects { KeptTwice(it.getString("path"), it.getString("copy")) },
        trashError = json.getString("trash_error"),
        unreadable = json.getInt("unreadable"),
        firstUnreadable = json.getString("first_unreadable"),
        refusedHubPaths = json.getInt("refused_hub_paths"),
        firstRefusedHubPath = json.getString("first_refused_hub_path"),
        stateSetAside = json.getString("state_set_aside"),
        otherHubSetAside = json.getString("other_hub_set_aside"),
    )
