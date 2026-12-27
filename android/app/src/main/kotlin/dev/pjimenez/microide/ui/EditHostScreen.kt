package dev.pjimenez.microide.ui

import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.text.input.TextFieldState
import androidx.compose.foundation.text.input.rememberTextFieldState
import androidx.compose.runtime.Composable
import androidx.compose.runtime.MutableState
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.rememberCoroutineScope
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
import kotlinx.coroutines.launch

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

fun editTarget(id: String, hosts: Loaded<List<Host>>): EditTarget =
    when (hosts) {
        is Loaded.Failed -> EditTarget.Failed(hosts.message)
        is Loaded.Ready -> hosts.value.firstOrNull { it.id == id }?.let { EditTarget.Existing(it) } ?: EditTarget.Gone
    }

@Composable
fun EditHostScreen(bridge: Bridge, changes: HostChanges, id: String?, onDone: () -> Unit, onRemoved: () -> Unit) {
    var generation by rememberSaveable { mutableIntStateOf(0) }
    val target = if (id == null) EditTarget.New else editTarget(id, loadedOffScreen(id, generation) { bridge.hosts() } ?: return)
    when (target) {
        is EditTarget.Failed -> Page { Line(target.message, Tone.Error) }
        EditTarget.Gone -> Page { Line("This host is gone.", Tone.Muted) }
        EditTarget.New -> HostEditor(bridge, changes, null, onChanged = { generation++ }, onDone, onRemoved)
        is EditTarget.Existing -> HostEditor(bridge, changes, target.host, onChanged = { generation++ }, onDone, onRemoved)
    }
}

fun savedCommandsFrom(text: CharSequence): List<String> = text.lines().map { it.trim() }.filter { it.isNotEmpty() }

private class HostFields(
    val name: TextFieldState,
    val target: EndpointFields,
    throughJump: MutableState<Boolean>,
    val jump: EndpointFields,
    notesHub: MutableState<Boolean>,
    val commands: TextFieldState,
) {
    var throughJump by throughJump
    var notesHub by notesHub

    fun host(id: String): Host =
        Host(
            id = id,
            name = name.text.trim().toString(),
            target = target.endpoint(),
            jump = if (throughJump) jump.endpoint() else null,
            notesHub = notesHub,
            commands = savedCommandsFrom(commands.text),
        )
}

@Composable
private fun rememberHostFields(host: Host?): HostFields =
    HostFields(
        rememberTextFieldState(host?.name.orEmpty()),
        rememberEndpointFields(host?.target),
        rememberSaveable { mutableStateOf(host?.jump != null) },
        rememberEndpointFields(host?.jump),
        rememberSaveable { mutableStateOf(host?.notesHub ?: false) },
        rememberTextFieldState(host?.commands.orEmpty().joinToString("\n")),
    )

@Composable
private fun HostFieldsEditor(fields: HostFields) {
    Field("Name", fields.name)
    EndpointEditor(fields.target)
    Row {
        TextToggle("Through a jump host", fields.throughJump) { fields.throughJump = it }
        TextToggle("Notes hub", fields.notesHub) { fields.notesHub = it }
    }
    if (fields.throughJump) {
        SectionTitle("Jump host")
        EndpointEditor(fields.jump)
    }
    SectionTitle("Saved commands")
    Field("One per line, to start a terminal with", fields.commands, multiline = true)
}

@Composable
private fun PinnedKeys(host: Host, forget: (Hop, String) -> Unit) {
    if (host.target.pinnedKey.isNotEmpty()) {
        PinnedKey("host key", host.target.pinnedKey) {
            forget(Hop.Target, "The host key is forgotten; the next connection shows the key the host offers.")
        }
    }
    if (host.jump?.pinnedKey?.isNotEmpty() == true) {
        PinnedKey("jump host key", host.jump.pinnedKey) {
            forget(Hop.Jump, "The jump host key is forgotten.")
        }
    }
}

@Composable
private fun HostEditor(
    bridge: Bridge,
    changes: HostChanges,
    host: Host?,
    onChanged: () -> Unit,
    onDone: () -> Unit,
    onRemoved: () -> Unit,
) {
    val fields = rememberHostFields(host)
    var problem by rememberSaveable { mutableStateOf("") }
    var notice by rememberSaveable { mutableStateOf("") }
    val scope = rememberCoroutineScope()

    Page {
        HostFieldsEditor(fields)
        if (host != null) {
            PinnedKeys(host) { hop, done ->
                scope.launch {
                    attempt({ problem = it }) {
                        offScreen { bridge.forgetKey(host.id, hop) }
                        notice = done
                        problem = ""
                        onChanged()
                    }
                }
            }
        }
        if (notice.isNotEmpty()) {
            Line(notice, Tone.Muted)
        }
        if (problem.isNotEmpty()) {
            Line(problem, Tone.Error)
        }
        PrimaryAction("Save", enabled = !changes.isRunning) {
            val edited = fields.host(host?.id.orEmpty())
            scope.launch {
                attempt({ problem = it }) {
                    changes.make(host?.id, endsLink = host?.isReachedLike(edited) == false, onDone) { bridge.putHost(edited) }
                }
            }
        }
        if (host != null) {
            AskFirst("Remove", "Remove ${host.title()} and the keys trusted for it?", "Remove") {
                scope.launch {
                    attempt({ problem = it }) {
                        changes.make(host.id, endsLink = true, onRemoved) { bridge.removeHost(host.id) }
                    }
                }
            }
        }
    }
}
