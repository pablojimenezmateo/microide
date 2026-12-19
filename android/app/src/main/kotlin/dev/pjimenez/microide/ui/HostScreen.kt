package dev.pjimenez.microide.ui

import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.width
import androidx.compose.material3.Button
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.setValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.unit.dp
import dev.pjimenez.microide.bridge.Bridge
import dev.pjimenez.microide.bridge.Hop
import dev.pjimenez.microide.bridge.Host
import dev.pjimenez.microide.bridge.KeyCheck
import dev.pjimenez.microide.bridge.KeyKind
import dev.pjimenez.microide.bridge.KeyRing
import dev.pjimenez.microide.bridge.KeystoreKeys
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext

private sealed interface CheckState {
    data object Idle : CheckState

    data class Running(val kind: KeyKind) : CheckState

    data class Done(val kind: KeyKind, val check: KeyCheck) : CheckState

    data class Failed(val message: String) : CheckState
}

private fun hopName(hop: Hop): String = if (hop == Hop.Jump) "the jump host" else "the host"

@Composable
fun HostScreen(bridge: Bridge, keys: KeyRing, id: String, unlock: suspend () -> Boolean, onEdit: (Host) -> Unit) {
    var generation by remember { mutableIntStateOf(0) }
    val host = remember(generation) { runCatching { bridge.hosts().firstOrNull { it.id == id } }.getOrNull() }
    var state by remember { mutableStateOf<CheckState>(CheckState.Idle) }
    val scope = rememberCoroutineScope()
    if (host == null) {
        Text("This host is gone.")
        return
    }

    fun check(kind: KeyKind) {
        scope.launch {
            state = CheckState.Running(kind)
            state = runCatching {
                val key = withContext(Dispatchers.IO) { keys.keystoreKey(kind) }
                if (KeystoreKeys.needsUnlock(key) && !unlock()) {
                    CheckState.Failed("The terminal key stays locked until you unlock it.")
                } else {
                    CheckState.Done(kind, withContext(Dispatchers.IO) { bridge.checkKey(id, kind, key) })
                }
            }.getOrElse { CheckState.Failed(it.shown()) }
        }
    }

    Text(host.name.ifEmpty { host.target.address }, style = MaterialTheme.typography.titleLarge)
    Text(host.target.label() + (host.jump?.let { " through ${it.label()}" } ?: ""))
    Row {
        Button(onClick = { check(KeyKind.Terminal) }, enabled = state !is CheckState.Running) { Text("Check terminal key") }
        Spacer(Modifier.width(8.dp))
        Button(onClick = { check(KeyKind.Background) }, enabled = state !is CheckState.Running) { Text("Check background key") }
    }
    TextButton(onClick = { onEdit(host) }) { Text("Edit") }

    when (val current = state) {
        CheckState.Idle -> Unit
        is CheckState.Running -> Text("Connecting with the ${current.kind.wire} key…")
        is CheckState.Failed -> Text(current.message, color = MaterialTheme.colorScheme.error)
        is CheckState.Done -> {
            val check = current.check
            val refusal = check.hostKey
            when {
                check.ready -> Text("Ready: microide ${check.release}, protocol ${check.protocol}, with the ${current.kind.wire} key.")
                refusal != null && refusal.pinned.isEmpty() -> {
                    Text("First connection to ${hopName(refusal.hop)}. It offers this key:")
                    Text(refusal.offered, fontFamily = FontFamily.Monospace)
                    Text(
                        "Compare it with `ssh-keygen -lf /etc/ssh/ssh_host_ed25519_key.pub` run on that machine.",
                        style = MaterialTheme.typography.bodySmall,
                    )
                    Button(onClick = {
                        runCatching { bridge.pin(id, refusal.hop, refusal.offered) }
                            .onSuccess {
                                generation++
                                check(current.kind)
                            }
                            .onFailure { state = CheckState.Failed(it.shown()) }
                    }) { Text("Trust this key") }
                }
                refusal != null -> {
                    Text("The key of ${hopName(refusal.hop)} changed. Nothing was sent to it.", color = MaterialTheme.colorScheme.error)
                    Text("Trusted: ${refusal.pinned}", fontFamily = FontFamily.Monospace)
                    Text("Offered: ${refusal.offered}", fontFamily = FontFamily.Monospace)
                    Text(
                        "If the machine was reinstalled, forget the old key in the host's settings and connect again.",
                        style = MaterialTheme.typography.bodySmall,
                    )
                }
                else -> Text(check.message, color = MaterialTheme.colorScheme.error)
            }
        }
    }
}
