package dev.pjimenez.microide.ui

import androidx.compose.foundation.layout.Row
import androidx.compose.runtime.Composable
import dev.pjimenez.microide.bridge.LinkState
import dev.pjimenez.microide.bridge.LinkStatus
import dev.pjimenez.microide.ui.theme.Line
import dev.pjimenez.microide.ui.theme.TextAction
import dev.pjimenez.microide.ui.theme.Tone
import java.time.Instant
import java.time.ZoneId
import java.time.format.DateTimeFormatter

private val clock = DateTimeFormatter.ofPattern("HH:mm:ss")

private fun sentence(text: String): String = if (text.endsWith('.')) text else "$text."

private fun at(millis: Long): String = clock.format(Instant.ofEpochMilli(millis).atZone(ZoneId.systemDefault()))

fun LinkStatus?.headline(): Pair<String, Tone> =
    when (this?.state) {
        null -> "Not connected." to Tone.Muted
        LinkState.Connecting -> "Connecting…" to Tone.Muted
        LinkState.Ready -> "Connected." to Tone.Ready
        LinkState.Reconnecting -> "Reconnecting: ${sentence(message)}" to Tone.Warning
        LinkState.Offline -> "Offline: ${sentence(message)} Tries again at ${at(retryAtMillis)}." to Tone.Warning
        LinkState.Refused -> "Refused: ${sentence(message)}" to Tone.Error
        LinkState.NoServer, LinkState.Incompatible -> sentence(message) to Tone.Error
        LinkState.Stopped -> "Disconnected." to Tone.Muted
    }

fun LinkStatus?.advice(): String? =
    when (this?.state) {
        LinkState.Reconnecting -> "Nothing to do: it reconnects by itself."
        LinkState.Offline -> "Check the phone's network and that the host is up; it keeps trying."
        LinkState.Refused -> "Check the terminal key below: it shows the host's key to trust, or the lines the host needs."
        LinkState.Incompatible -> "Install the same microide release on the phone and on the host, then connect again."
        else -> null
    }

private val active = setOf(LinkState.Connecting, LinkState.Ready, LinkState.Reconnecting, LinkState.Offline)

@Composable
fun ConnectionState(status: LinkStatus?, opening: Boolean, onConnect: () -> Unit, onDisconnect: () -> Unit) {
    val (text, tone) = status.headline()
    Line(if (opening) "Unlocking the terminal key…" else text, if (opening) Tone.Muted else tone)
    status.advice()?.let { Line(it, Tone.Muted, small = true) }
    Row {
        when (status?.state) {
            LinkState.Offline -> TextAction("Try now", enabled = !opening, onClick = onConnect)
            in active -> Unit
            else -> TextAction("Connect", enabled = !opening, onClick = onConnect)
        }
        if (status?.state in active) {
            TextAction("Disconnect", onClick = onDisconnect)
        }
    }
}
