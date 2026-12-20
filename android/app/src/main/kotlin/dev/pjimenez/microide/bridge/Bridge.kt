package dev.pjimenez.microide.bridge

import java.io.File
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
)

data class SavedKey(val publicKey: String, val keystoreKey: String)

data class HostKeyRefusal(val hop: Hop, val pinned: String, val offered: String)

data class KeyCheck(
    val outcome: String,
    val ready: Boolean,
    val message: String,
    val protocol: Int,
    val release: String,
    val hostKey: HostKeyRefusal?,
)

class BridgeError(message: String) : Exception(message)

class Bridge(filesDir: File, noBackupDir: File) {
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

    fun savedKeys(): Map<KeyKind, SavedKey?> {
        val keys = answer(NativeBridge.keysList(keysDir))
        return KeyKind.entries.associateWith { kind ->
            keys.optJSONObject(kind.wire)?.let { SavedKey(it.getString("public_key"), it.getString("keystore_key")) }
        }
    }

    fun createKey(kind: KeyKind, keystore: NamedKey) {
        answer(NativeBridge.keysCreate(keysDir, kind.wire, keystore.name, keystore.key))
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

    fun checkKey(id: String, kind: KeyKind, keystore: NamedKey): KeyCheck {
        val check = answer(NativeBridge.keyCheck(hostsPath, keysDir, id, kind.wire, keystore.key))
        val refusal = check.optJSONObject("host_key")?.let {
            HostKeyRefusal(Hop.entries.first { hop -> hop.wire == it.getString("hop") }, it.getString("pinned"), it.getString("offered"))
        }
        return KeyCheck(
            outcome = check.getString("outcome"),
            ready = check.getBoolean("ready"),
            message = check.getString("message"),
            protocol = check.optInt("protocol"),
            release = check.optString("release"),
            hostKey = refusal,
        )
    }

    private fun endpointJson(endpoint: Endpoint, into: JSONObject = JSONObject()): JSONObject =
        into.put("address", endpoint.address).put("port", endpoint.port).put("user", endpoint.user)

    private fun hostJson(host: Host): JSONObject =
        endpointJson(host.target)
            .put("id", host.id)
            .put("name", host.name)
            .put("notes_hub", host.notesHub)
            .put("jump", host.jump?.let { endpointJson(it) } ?: JSONObject.NULL)

    private fun endpointFrom(json: JSONObject): Endpoint =
        Endpoint(json.getString("address"), json.getInt("port"), json.getString("user"), json.optString("pinned_key"))

    private fun hostFrom(json: JSONObject): Host =
        Host(
            id = json.getString("id"),
            name = json.getString("name"),
            target = endpointFrom(json),
            jump = json.optJSONObject("jump")?.let { endpointFrom(it) },
            notesHub = json.getBoolean("notes_hub"),
        )
}

internal fun answer(text: String): JSONObject {
    val json = JSONObject(text)
    if (!json.optBoolean("ok")) {
        throw BridgeError(json.optString("error", "The bridge gave no answer"))
    }
    return json
}
