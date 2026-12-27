package dev.pjimenez.microide.bridge

import java.io.File
import org.json.JSONArray
import org.json.JSONObject

enum class KeyKind(val wire: String) { Terminal("terminal"), Background("background") }

enum class Hop(val wire: String) { Target("target"), Jump("jump") }

data class Endpoint(val address: String, val port: Int = 22, val user: String, val pinnedKey: String = "")

data class Host(
    val id: String = "",
    val name: String,
    val target: Endpoint,
    val jump: Endpoint? = null,
    val notesHub: Boolean = false,
    val commands: List<String> = emptyList(),
) {
    private fun hops(): List<Endpoint?> = listOf(target, jump).map { it?.copy(pinnedKey = "") }

    fun isReachedLike(other: Host): Boolean = hops() == other.hops()
}

data class SavedKey(val publicKey: String, val keystoreKey: String)

data class HostKeyRefusal(val hop: Hop, val pinned: String, val offered: String, val offeredFile: String)

data class KeyCheck(
    val outcome: String,
    val ready: Boolean,
    val message: String,
    val protocol: Int,
    val release: String,
    val hostKey: HostKeyRefusal?,
)

class BridgeError(message: String) : Exception(message)

class Bridge(private val filesDir: File, noBackupDir: File) {
    private val hostsPath = File(filesDir, "hosts").path
    private val keysDir = File(noBackupDir, "keys").path

    fun hosts(): List<Host> {
        val hosts = answer(NativeBridge.hostsList(hostsPath)).getJSONArray("hosts")
        return (0 until hosts.length()).map { hostFrom(hosts.getJSONObject(it)) }
    }

    fun putHost(host: Host): String = answer(NativeBridge.hostsPut(hostsPath, hostJson(host).toString())).getString("id")

    fun removeHost(id: String) {
        answer(NativeBridge.hostsRemove(hostsPath, id))
    }

    fun pin(id: String, hop: Hop, fingerprint: String) {
        answer(NativeBridge.hostsPin(hostsPath, id, hop.wire, fingerprint))
    }

    fun forgetKey(id: String, hop: Hop) {
        answer(NativeBridge.hostsForgetKey(hostsPath, id, hop.wire))
    }

    fun savedKeys(): Map<KeyKind, SavedKey?> = savedKeysFrom(answer(NativeBridge.keysList(keysDir)))

    fun createKey(kind: KeyKind, keystore: NamedKey) {
        answer(NativeBridge.keysCreate(keysDir, kind.wire, keystore.name, keystore.key))
    }

    fun forgetSavedKey(kind: KeyKind) {
        answer(NativeBridge.keysForget(keysDir, kind.wire))
    }

    fun rewrapKey(kind: KeyKind, old: NamedKey, new: NamedKey) {
        answer(NativeBridge.keysRewrap(keysDir, kind.wire, old.key, new.name, new.key))
    }

    fun authorizedKeys(deviceName: String): String =
        answer(NativeBridge.authorizedKeys(keysDir, deviceName)).getString("block")

    fun jumpAuthorizedKeys(id: String, deviceName: String): String =
        answer(NativeBridge.jumpAuthorizedKeys(hostsPath, keysDir, id, deviceName)).getString("block")

    fun openLink(id: String, keystore: NamedKey): HostLink {
        val handle = LongArray(1)
        answer(NativeBridge.linkOpen(hostsPath, keysDir, id, keystore.key, handle))
        return HostLink(handle[0])
    }

    fun openNotes(deviceName: String): Notes {
        val handle = LongArray(1)
        answer(NativeBridge.notesOpen(filesDir.path, deviceName, handle))
        return Notes(handle[0])
    }

    fun linkNotes(notes: Notes, keystore: NamedKey) {
        answer(NativeBridge.notesLink(notes.handle, hostsPath, keysDir, keystore.key))
    }

    suspend fun checkKey(id: String, kind: KeyKind, keystore: NamedKey): KeyCheck =
        untilLeft { cancel -> keyCheckFrom(answer(NativeBridge.keyCheck(hostsPath, keysDir, id, kind.wire, keystore.key, cancel))) }

    private fun endpointJson(endpoint: Endpoint, into: JSONObject = JSONObject()): JSONObject =
        into.put("address", endpoint.address).put("port", endpoint.port).put("user", endpoint.user)

    private fun hostJson(host: Host): JSONObject =
        endpointJson(host.target)
            .put("id", host.id)
            .put("name", host.name)
            .put("notes_hub", host.notesHub)
            .put("commands", JSONArray(host.commands))
            .put("jump", host.jump?.let { endpointJson(it) } ?: JSONObject.NULL)
}
