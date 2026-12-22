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

class HostLink internal constructor(private val handle: Long) {
    val wakeFd: Int get() = NativeBridge.linkWakeFd(handle)

    fun connect() = NativeBridge.linkConnect(handle)

    fun stop() = NativeBridge.linkStop(handle)

    fun close() = NativeBridge.linkClose(handle)

    fun attach(terminal: Long, rows: Int, columns: Int): Long = TerminalNative.attach(handle, terminal, rows, columns)

    fun start(folder: String, command: String, rows: Int, columns: Int): Long =
        TerminalNative.start(handle, folder, command, rows, columns)

    fun terminals(): HostTerminals = hostTerminalsFrom(answer(NativeBridge.linkTerminals(handle)))

    fun folders(): List<String> = foldersFrom(answer(NativeBridge.linkFolders(handle)))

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
