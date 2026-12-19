package dev.pjimenez.microide.ui

import android.app.KeyguardManager
import android.content.ClipData
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.selection.selectable
import androidx.compose.foundation.text.selection.SelectionContainer
import androidx.compose.material3.Button
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.RadioButton
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.semantics.Role
import androidx.compose.ui.platform.ClipEntry
import androidx.compose.ui.platform.LocalClipboard
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.text.font.FontFamily
import dev.pjimenez.microide.bridge.Bridge
import dev.pjimenez.microide.bridge.KeyKind
import dev.pjimenez.microide.bridge.KeyRing
import dev.pjimenez.microide.bridge.KeystoreKeys
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext

@Composable
fun KeysScreen(keys: KeyRing, bridge: Bridge, device: String, unlock: suspend () -> Boolean) {
    var generation by remember { mutableIntStateOf(0) }
    var problem by remember { mutableStateOf("") }
    val scope = rememberCoroutineScope()
    val saved = remember(generation) { runCatching { keys.saved() }.getOrElse { problem = it.shown(); emptyMap() } }
    val clipboard = LocalClipboard.current

    val context = LocalContext.current
    val locked = remember(generation) { context.getSystemService(KeyguardManager::class.java).isDeviceSecure }
    if (saved.values.any { it == null }) {
        Text("The phone makes two keys: the terminal key, which needs your fingerprint or screen lock, and the background key, which the host allows only to sync notes and report activity.")
        if (!locked) {
            Text("Set a screen lock in the phone's settings first: the terminal key is usable only after you unlock.")
        }
        Button(enabled = locked, onClick = {
            scope.launch {
                problem = runCatching {
                    for (kind in withContext(Dispatchers.IO) { keys.missing() }) {
                        val keystore = withContext(Dispatchers.IO) { keys.prepare(kind) }
                        if (KeystoreKeys.needsUnlock(keystore) && !unlock()) {
                            return@runCatching "The terminal key is made once you unlock the phone."
                        }
                        withContext(Dispatchers.IO) { keys.create(kind, keystore) }
                    }
                    ""
                }.getOrElse { it.shown() }
                generation++
            }
        }) { Text("Make keys") }
    } else {
        val block = remember(generation) { runCatching { bridge.authorizedKeys(device) }.getOrElse { problem = it.shown(); "" } }
        Text("Add these lines to ~/.ssh/authorized_keys on each host:")
        SelectionContainer { Text(block, fontFamily = FontFamily.Monospace, style = MaterialTheme.typography.bodySmall) }
        Button(onClick = {
            scope.launch { clipboard.setClipEntry(ClipEntry(ClipData.newPlainText("authorized_keys", block))) }
        }) { Text("Copy") }

        Text("The terminal key stays unlocked for", style = MaterialTheme.typography.titleSmall)
        val window = remember(generation) { keys.terminalWindowSeconds() }
        for (seconds in KeystoreKeys.WINDOWS_SECONDS) {
            Row(
                verticalAlignment = Alignment.CenterVertically,
                modifier = Modifier.fillMaxWidth().selectable(selected = seconds == window, role = Role.RadioButton, onClick = {
                    scope.launch {
                        problem = runCatching {
                            val current = withContext(Dispatchers.IO) { keys.keystoreKey(KeyKind.Terminal) }
                            if (KeystoreKeys.needsUnlock(current) && !unlock()) {
                                "The window changes once you unlock the terminal key."
                            } else {
                                withContext(Dispatchers.IO) { keys.setTerminalWindow(seconds) }
                                ""
                            }
                        }.getOrElse { it.shown() }
                        generation++
                    }
                }),
            ) {
                RadioButton(selected = seconds == window, onClick = null)
                Text("${seconds / 60} min after unlocking")
            }
        }
    }
    if (problem.isNotEmpty()) {
        Text(problem, color = MaterialTheme.colorScheme.error)
    }
}
