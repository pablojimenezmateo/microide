package dev.pjimenez.microide.bridge

enum class LinkState(val wire: String) {
    Connecting("connecting"),
    Ready("ready"),
    Reconnecting("reconnecting"),
    Offline("offline"),
    Refused("refused"),
    NoServer("no-server"),
    Incompatible("incompatible"),
    Stopped("stopped"),
}

data class LinkStatus(val state: LinkState, val message: String = "", val retryAtMillis: Long = 0)

class HostLink internal constructor(private val handle: Long) {
    val wakeFd: Int get() = NativeBridge.linkWakeFd(handle)

    fun connect() = NativeBridge.linkConnect(handle)

    fun stop() = NativeBridge.linkStop(handle)

    fun close() = NativeBridge.linkClose(handle)

    fun status(now: Long = System.currentTimeMillis()): LinkStatus {
        val json = answer(NativeBridge.linkStatus(handle))
        val retryIn = json.getLong("retry_in_ms")
        return LinkStatus(
            state = LinkState.entries.first { it.wire == json.getString("state") },
            message = json.getString("message"),
            retryAtMillis = if (retryIn > 0) now + retryIn else 0,
        )
    }
}
