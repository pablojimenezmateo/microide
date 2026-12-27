package dev.pjimenez.microide.ui

import android.app.KeyguardManager
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.setValue
import androidx.compose.ui.platform.LocalContext
import dev.pjimenez.microide.bridge.KeyKind
import dev.pjimenez.microide.bridge.KeyRing
import dev.pjimenez.microide.bridge.KeyState
import dev.pjimenez.microide.bridge.KeystoreKeys
import dev.pjimenez.microide.ui.theme.Line
import dev.pjimenez.microide.ui.theme.Page
import dev.pjimenez.microide.ui.theme.PickOne
import dev.pjimenez.microide.ui.theme.PrimaryAction
import dev.pjimenez.microide.ui.theme.SectionTitle
import dev.pjimenez.microide.ui.theme.Tone
import kotlinx.coroutines.launch

internal sealed interface KeysPage {
    data class Failed(val message: String) : KeysPage

    data class MakeKeys(val lost: List<KeyKind>) : KeysPage

    data object Made : KeysPage
}

internal fun keysPage(loaded: Loaded<Map<KeyKind, KeyState>>): KeysPage =
    when (loaded) {
        is Loaded.Failed -> KeysPage.Failed(loaded.message)
        is Loaded.Ready -> if (loaded.value.values.all { it == KeyState.Made }) {
            KeysPage.Made
        } else {
            KeysPage.MakeKeys(loaded.value.filterValues { it == KeyState.Lost }.keys.toList())
        }
    }

@Composable
fun KeysScreen(keys: KeyRing, unlock: suspend () -> Boolean) {
    var generation by remember { mutableIntStateOf(0) }
    var problem by remember { mutableStateOf("") }
    var isMaking by remember { mutableStateOf(false) }
    val scope = rememberCoroutineScope()
    val page = keysPage(loadedOffScreen(generation) { keys.states() } ?: return)
    val context = LocalContext.current
    val locked = remember(generation) { context.getSystemService(KeyguardManager::class.java).isDeviceSecure }

    Page {
        if (page is KeysPage.Failed) {
            Line(page.message, Tone.Error)
        } else if (page is KeysPage.MakeKeys) {
            Line("The phone makes two keys: the terminal key, which needs your fingerprint or screen lock, and the background key, which the host allows only to sync notes and report activity.")
            page.lost.forEach {
                Line("The phone's keystore lost the ${it.wire} key. Make it again, then replace its line on each host.", Tone.Warning)
            }
            if (!locked) {
                Line("Set a screen lock in the phone's settings first: the terminal key is usable only after you unlock.", Tone.Warning)
            }
            PrimaryAction("Make keys", enabled = locked && !isMaking) {
                isMaking = true
                scope.launch {
                    problem = attempt({ it }) {
                        for (kind in offScreen { keys.missing() }) {
                            val keystore = offScreen { keys.startOver(kind) }
                            if (KeystoreKeys.needsUnlock(keystore) && !unlock()) {
                                return@attempt "The terminal key is made once you unlock the phone."
                            }
                            offScreen { keys.create(kind, keystore) }
                        }
                        ""
                    }
                    isMaking = false
                    generation++
                }
            }
        } else {
            Line("Both keys are made. Each host's page shows the lines to add on it.", Tone.Muted)
            SectionTitle("Terminal key unlock window")
            val window = loadedOffScreen(generation) { keys.terminalWindowSeconds() }
            if (window is Loaded.Failed) {
                Line(window.message, Tone.Error)
            }
            PickOne(KeystoreKeys.WINDOWS_SECONDS.map { it to "${it / 60} min" }, (window as? Loaded.Ready)?.value) { seconds ->
                scope.launch {
                    problem = attempt({ it }) {
                        val current = offScreen { keys.keystoreKey(KeyKind.Terminal) }
                        val next = offScreen { keys.prepare(KeyKind.Terminal, seconds) }
                        val locked = KeystoreKeys.needsUnlock(current) || KeystoreKeys.needsUnlock(next)
                        if (locked && !unlock()) {
                            offScreen { keys.forgetUnused() }
                            "The window changes once you unlock the terminal key."
                        } else {
                            offScreen { keys.setTerminalWindow(current, next) }
                            ""
                        }
                    }
                    generation++
                }
            }
            Line("How long the terminal key stays usable after you unlock with your fingerprint or screen lock.", Tone.Muted, small = true)
        }
        if (problem.isNotEmpty()) {
            Line(problem, Tone.Error)
        }
    }
}
