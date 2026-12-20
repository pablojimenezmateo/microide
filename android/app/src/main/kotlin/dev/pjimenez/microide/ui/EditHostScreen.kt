package dev.pjimenez.microide.ui

import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.text.input.TextFieldState
import androidx.compose.foundation.text.input.rememberTextFieldState
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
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

private class EndpointFields(endpoint: Endpoint?) {
    val address = TextFieldState(endpoint?.address.orEmpty())
    val port = TextFieldState((endpoint?.port ?: 22).toString())
    val user = TextFieldState(endpoint?.user.orEmpty())

    fun endpoint(): Endpoint =
        Endpoint(address.text.trim().toString(), port.text.trim().toString().toIntOrNull() ?: 0, user.text.trim().toString())
}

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
    val target = remember { EndpointFields(host?.target) }
    var throughJump by remember { mutableStateOf(host?.jump != null) }
    val jump = remember { EndpointFields(host?.jump) }
    var notesHub by remember { mutableStateOf(host?.notesHub ?: false) }
    var problem by remember { mutableStateOf("") }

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
        if (host != null) {
            if (host.target.pinnedKey.isNotEmpty()) {
                PinnedKey("host key", host.target.pinnedKey) {
                    problem = runCatching { bridge.forgetKey(host.id, Hop.Target) }
                        .fold({ "The host key is forgotten; the next connection shows the key the host offers." }, { it.shown() })
                }
            }
            if (host.jump?.pinnedKey?.isNotEmpty() == true) {
                PinnedKey("jump host key", host.jump.pinnedKey) {
                    problem = runCatching { bridge.forgetKey(host.id, Hop.Jump) }
                        .fold({ "The jump host key is forgotten." }, { it.shown() })
                }
            }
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
