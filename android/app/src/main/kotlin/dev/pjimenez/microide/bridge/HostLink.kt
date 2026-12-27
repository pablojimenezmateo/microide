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

data class HostTerminal(
    val handle: Long,
    val root: String,
    val cwd: String,
    val command: String,
    val clients: Int,
    val exited: Boolean,
)

data class HostTerminals(val rows: List<HostTerminal>, val complete: Boolean)

private const val LINK_CLOSED = "The host is not connected."

class HostLink internal constructor(handle: Long, close: (Long) -> Unit = { NativeBridge.linkClose(it) }) {
    private val native = CountedHandle(handle, close)

    private inline fun <T> held(call: (Long) -> T): T = native.use({ throw BridgeError(LINK_CLOSED) }, call)

    val wakeFd: Int get() = held { NativeBridge.linkWakeFd(it) }

    fun connect() = held { NativeBridge.linkConnect(it) }

    fun stop() = held { NativeBridge.linkStop(it) }

    fun close() {
        native.use({}) { NativeBridge.linkStop(it) }
        native.end()
    }

    fun attach(terminal: Long, rows: Int, columns: Int): Long =
        native.use({ 0L }) { TerminalNative.attach(it, terminal, rows, columns) }

    fun start(folder: String, command: String, rows: Int, columns: Int): Long =
        native.use({ 0L }) { TerminalNative.start(it, folder, command, rows, columns) }

    suspend fun terminals(): HostTerminals =
        untilLeft { cancel -> hostTerminalsFrom(answer(held { NativeBridge.linkTerminals(it, cancel) })) }

    suspend fun folders(): List<String> = untilLeft { cancel -> foldersFrom(answer(held { NativeBridge.linkFolders(it, cancel) })) }

    fun status(now: Long = System.currentTimeMillis()): LinkStatus {
        val json = answer(held { NativeBridge.linkStatus(it) })
        val retryIn = json.getLong("retry_in_ms")
        return LinkStatus(
            state = LinkState.entries.first { it.wire == json.getString("state") },
            message = json.getString("message"),
            retryAtMillis = if (retryIn > 0) now + retryIn else 0,
        )
    }
}
