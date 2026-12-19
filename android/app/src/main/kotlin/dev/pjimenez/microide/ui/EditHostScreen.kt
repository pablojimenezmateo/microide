package dev.pjimenez.microide.ui

import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.foundation.verticalScroll
import androidx.compose.foundation.layout.Column
import androidx.compose.material3.Button
import androidx.compose.material3.Checkbox
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Switch
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.text.input.KeyboardType
import androidx.compose.ui.unit.dp
import dev.pjimenez.microide.bridge.Bridge
import dev.pjimenez.microide.bridge.Endpoint
import dev.pjimenez.microide.bridge.Hop
import dev.pjimenez.microide.bridge.Host

private class EndpointFields(endpoint: Endpoint?) {
    var address by mutableStateOf(endpoint?.address.orEmpty())
    var port by mutableStateOf((endpoint?.port ?: 22).toString())
    var user by mutableStateOf(endpoint?.user.orEmpty())

    fun endpoint(): Endpoint = Endpoint(address.trim(), port.trim().toIntOrNull() ?: 0, user.trim())
}

@Composable
private fun EndpointEditor(fields: EndpointFields) {
    OutlinedTextField(fields.address, { fields.address = it }, label = { Text("Address") }, singleLine = true)
    OutlinedTextField(
        fields.port,
        { fields.port = it },
        label = { Text("Port") },
        singleLine = true,
        keyboardOptions = KeyboardOptions(keyboardType = KeyboardType.Number),
    )
    OutlinedTextField(fields.user, { fields.user = it }, label = { Text("User") }, singleLine = true)
}

@Composable
fun EditHostScreen(bridge: Bridge, host: Host?, onDone: () -> Unit) {
    var name by remember { mutableStateOf(host?.name.orEmpty()) }
    val target = remember { EndpointFields(host?.target) }
    var throughJump by remember { mutableStateOf(host?.jump != null) }
    val jump = remember { EndpointFields(host?.jump) }
    var notesHub by remember { mutableStateOf(host?.notesHub ?: false) }
    var problem by remember { mutableStateOf("") }

    Column(Modifier.verticalScroll(rememberScrollState())) {
        OutlinedTextField(name, { name = it }, label = { Text("Name") }, singleLine = true)
        EndpointEditor(target)
        Row(verticalAlignment = Alignment.CenterVertically) {
            Switch(throughJump, { throughJump = it })
            Spacer(Modifier.width(8.dp))
            Text("Through a jump host")
        }
        if (throughJump) {
            EndpointEditor(jump)
        }
        Row(verticalAlignment = Alignment.CenterVertically) {
            Checkbox(notesHub, { notesHub = it })
            Text("Notes hub")
        }
        if (host != null) {
            if (host.target.pinnedKey.isNotEmpty()) {
                Text("Host key ${host.target.pinnedKey}", style = MaterialTheme.typography.bodySmall)
                TextButton(onClick = {
                    problem = runCatching { bridge.forgetKey(host.id, Hop.Target) }
                        .fold({ "The host key is forgotten; the next connection shows the key the host offers." }, { it.shown() })
                }) { Text("Forget the host key") }
            }
            if (host.jump?.pinnedKey?.isNotEmpty() == true) {
                Text("Jump host key ${host.jump.pinnedKey}", style = MaterialTheme.typography.bodySmall)
                TextButton(onClick = {
                    problem = runCatching { bridge.forgetKey(host.id, Hop.Jump) }
                        .fold({ "The jump host key is forgotten." }, { it.shown() })
                }) { Text("Forget the jump host key") }
            }
        }
        if (problem.isNotEmpty()) {
            Text(problem, color = MaterialTheme.colorScheme.error)
        }
        Row {
            Button(onClick = {
                val edited = Host(
                    id = host?.id.orEmpty(),
                    name = name.trim(),
                    target = target.endpoint(),
                    jump = if (throughJump) jump.endpoint() else null,
                    notesHub = notesHub,
                )
                runCatching { bridge.putHost(edited) }.onSuccess { onDone() }.onFailure { problem = it.shown() }
            }) { Text("Save") }
            if (host != null) {
                Spacer(Modifier.width(8.dp))
                TextButton(onClick = {
                    runCatching { bridge.removeHost(host.id) }.onSuccess { onDone() }.onFailure { problem = it.shown() }
                }) { Text("Remove") }
            }
        }
    }
}
