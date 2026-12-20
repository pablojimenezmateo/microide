package dev.pjimenez.microide.ui

import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.text.input.TextFieldState
import androidx.compose.foundation.text.input.rememberTextFieldState
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.text.input.KeyboardType
import dev.pjimenez.microide.bridge.Bridge
import dev.pjimenez.microide.bridge.Endpoint
import dev.pjimenez.microide.bridge.Hop
import dev.pjimenez.microide.bridge.Host
import dev.pjimenez.microide.ui.theme.AskFirst
import dev.pjimenez.microide.ui.theme.Field
import dev.pjimenez.microide.ui.theme.Line
import dev.pjimenez.microide.ui.theme.Page
import dev.pjimenez.microide.ui.theme.PrimaryAction
import dev.pjimenez.microide.ui.theme.SectionTitle
import dev.pjimenez.microide.ui.theme.TextToggle
import dev.pjimenez.microide.ui.theme.Tone

private class EndpointFields(val address: TextFieldState, val port: TextFieldState, val user: TextFieldState) {
    fun endpoint(): Endpoint =
        Endpoint(address.text.trim().toString(), port.text.trim().toString().toIntOrNull() ?: 0, user.text.trim().toString())
}

@Composable
private fun rememberEndpointFields(endpoint: Endpoint?): EndpointFields =
    EndpointFields(
        rememberTextFieldState(endpoint?.address.orEmpty()),
        rememberTextFieldState((endpoint?.port ?: 22).toString()),
        rememberTextFieldState(endpoint?.user.orEmpty()),
    )

@Composable
private fun EndpointEditor(fields: EndpointFields) {
    Field("Address", fields.address, KeyboardType.Uri)
    Field("Port", fields.port, KeyboardType.Number)
    Field("User", fields.user)
}

@Composable
private fun PinnedKey(label: String, fingerprint: String, onForget: () -> Unit) {
    Line("$label $fingerprint", Tone.Muted, small = true)
    AskFirst(
        "Forget the $label",
        "Forget it? The next connection shows the key it offers, to trust again.",
        "Forget",
        onForget,
    )
}

@Composable
fun EditHostScreen(bridge: Bridge, host: Host?, onDone: () -> Unit, onRemoved: () -> Unit) {
    val name = rememberTextFieldState(host?.name.orEmpty())
    val target = rememberEndpointFields(host?.target)
    var throughJump by rememberSaveable { mutableStateOf(host?.jump != null) }
    val jump = rememberEndpointFields(host?.jump)
    var notesHub by rememberSaveable { mutableStateOf(host?.notesHub ?: false) }
    var problem by rememberSaveable { mutableStateOf("") }
    var notice by rememberSaveable { mutableStateOf("") }
    var generation by rememberSaveable { mutableIntStateOf(0) }
    val stored = remember(generation) { host?.let { edited -> runCatching { bridge.hosts().firstOrNull { it.id == edited.id } }.getOrNull() } }

    fun forget(hop: Hop, done: String) {
        runCatching { bridge.forgetKey(stored?.id.orEmpty(), hop) }
            .onSuccess {
                notice = done
                problem = ""
                generation++
            }
            .onFailure { problem = it.shown() }
    }

    Page {
        Field("Name", name)
        EndpointEditor(target)
        Row {
            TextToggle("Through a jump host", throughJump) { throughJump = it }
            TextToggle("Notes hub", notesHub) { notesHub = it }
        }
        if (throughJump) {
            SectionTitle("Jump host")
            EndpointEditor(jump)
        }
        if (stored != null) {
            if (stored.target.pinnedKey.isNotEmpty()) {
                PinnedKey("host key", stored.target.pinnedKey) {
                    forget(Hop.Target, "The host key is forgotten; the next connection shows the key the host offers.")
                }
            }
            if (stored.jump?.pinnedKey?.isNotEmpty() == true) {
                PinnedKey("jump host key", stored.jump.pinnedKey) {
                    forget(Hop.Jump, "The jump host key is forgotten.")
                }
            }
        }
        if (notice.isNotEmpty()) {
            Line(notice, Tone.Muted)
        }
        if (problem.isNotEmpty()) {
            Line(problem, Tone.Error)
        }
        PrimaryAction("Save") {
            val edited = Host(
                id = host?.id.orEmpty(),
                name = name.text.trim().toString(),
                target = target.endpoint(),
                jump = if (throughJump) jump.endpoint() else null,
                notesHub = notesHub,
            )
            runCatching { bridge.putHost(edited) }.onSuccess { onDone() }.onFailure { problem = it.shown() }
        }
        if (host != null) {
            AskFirst("Remove", "Remove ${host.title()} and the keys trusted for it?", "Remove") {
                runCatching { bridge.removeHost(host.id) }.onSuccess { onRemoved() }.onFailure { problem = it.shown() }
            }
        }
    }
}
