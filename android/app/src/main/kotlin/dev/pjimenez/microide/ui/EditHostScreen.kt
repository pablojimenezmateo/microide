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

sealed interface EditTarget {
    data object New : EditTarget

    data class Existing(val host: Host) : EditTarget

    data object Gone : EditTarget

    data class Failed(val message: String) : EditTarget
}

fun editTarget(id: String?, hosts: () -> List<Host>): EditTarget {
    if (id == null) {
        return EditTarget.New
    }
    return when (val loaded = load { hosts().firstOrNull { it.id == id } }) {
        is Loaded.Failed -> EditTarget.Failed(loaded.message)
        is Loaded.Ready -> loaded.value?.let { EditTarget.Existing(it) } ?: EditTarget.Gone
    }
}

@Composable
fun EditHostScreen(bridge: Bridge, id: String?, onDone: () -> Unit, onRemoved: () -> Unit) {
    var generation by rememberSaveable { mutableIntStateOf(0) }
    when (val target = remember(generation) { editTarget(id) { bridge.hosts() } }) {
        is EditTarget.Failed -> Page { Line(target.message, Tone.Error) }
        EditTarget.Gone -> Page { Line("This host is gone.", Tone.Muted) }
        EditTarget.New -> HostEditor(bridge, null, onChanged = { generation++ }, onDone, onRemoved)
        is EditTarget.Existing -> HostEditor(bridge, target.host, onChanged = { generation++ }, onDone, onRemoved)
    }
}

@Composable
private fun HostEditor(bridge: Bridge, host: Host?, onChanged: () -> Unit, onDone: () -> Unit, onRemoved: () -> Unit) {
    val name = rememberTextFieldState(host?.name.orEmpty())
    val target = rememberEndpointFields(host?.target)
    var throughJump by rememberSaveable { mutableStateOf(host?.jump != null) }
    val jump = rememberEndpointFields(host?.jump)
    var notesHub by rememberSaveable { mutableStateOf(host?.notesHub ?: false) }
    var problem by rememberSaveable { mutableStateOf("") }
    var notice by rememberSaveable { mutableStateOf("") }

    fun forget(stored: Host, hop: Hop, done: String) {
        attempt({ problem = it }) {
            bridge.forgetKey(stored.id, hop)
            notice = done
            problem = ""
            onChanged()
        }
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
        if (host != null) {
            if (host.target.pinnedKey.isNotEmpty()) {
                PinnedKey("host key", host.target.pinnedKey) {
                    forget(host, Hop.Target, "The host key is forgotten; the next connection shows the key the host offers.")
                }
            }
            if (host.jump?.pinnedKey?.isNotEmpty() == true) {
                PinnedKey("jump host key", host.jump.pinnedKey) {
                    forget(host, Hop.Jump, "The jump host key is forgotten.")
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
            attempt({ problem = it }) {
                bridge.putHost(edited)
                onDone()
            }
        }
        if (host != null) {
            AskFirst("Remove", "Remove ${host.title()} and the keys trusted for it?", "Remove") {
                attempt({ problem = it }) {
                    bridge.removeHost(host.id)
                    onRemoved()
                }
            }
        }
    }
}
