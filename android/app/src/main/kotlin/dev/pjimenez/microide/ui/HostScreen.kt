package dev.pjimenez.microide.ui

import androidx.compose.foundation.layout.Row
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.setValue
import dev.pjimenez.microide.bridge.Bridge
import dev.pjimenez.microide.bridge.Hop
import dev.pjimenez.microide.bridge.Host
import dev.pjimenez.microide.bridge.HostKeyRefusal
import dev.pjimenez.microide.bridge.HostTerminal
import dev.pjimenez.microide.bridge.KeyCheck
import dev.pjimenez.microide.bridge.KeyKind
import dev.pjimenez.microide.bridge.KeyRing
import dev.pjimenez.microide.bridge.KeystoreKeys
import dev.pjimenez.microide.bridge.NamedKey
import dev.pjimenez.microide.ui.theme.CodeBlock
import dev.pjimenez.microide.ui.theme.CopyAction
import dev.pjimenez.microide.ui.theme.Line
import dev.pjimenez.microide.ui.theme.LocalPalette
import dev.pjimenez.microide.ui.theme.Page
import dev.pjimenez.microide.ui.theme.PrimaryAction
import dev.pjimenez.microide.ui.theme.SectionTitle
import dev.pjimenez.microide.ui.theme.TextAction
import dev.pjimenez.microide.ui.theme.Tone
import dev.pjimenez.microide.ui.theme.Type
import kotlinx.coroutines.launch

private sealed interface CheckState {
    data object Idle : CheckState

    data class Running(val kind: KeyKind) : CheckState

    data class Done(val kind: KeyKind, val check: KeyCheck) : CheckState

    data class Failed(val message: String) : CheckState
}

private fun hopName(hop: Hop): String = if (hop == Hop.Jump) "the jump host" else "the host"

private const val STAYS_LOCKED = "The terminal key stays locked until you unlock it."

private suspend fun unlockedKey(keys: KeyRing, kind: KeyKind, unlock: suspend () -> Boolean): NamedKey? {
    val key = offScreen { keys.keystoreKey(kind) }
    return if (KeystoreKeys.needsUnlock(key) && !unlock()) null else key
}

@Composable
fun HostScreen(
    bridge: Bridge,
    keys: KeyRing,
    links: HostLinks,
    id: String,
    device: String,
    unlock: suspend () -> Boolean,
    onKeys: () -> Unit,
    onTerminal: (HostTerminal) -> Unit,
    onNewTerminal: () -> Unit,
) {
    var generation by remember { mutableIntStateOf(0) }
    val loaded = loadedOffScreen(id, generation) { bridge.hosts().firstOrNull { it.id == id } }
    Page {
        val host = when (loaded) {
            null -> return@Page
            is Loaded.Failed -> {
                Line(loaded.message, Tone.Error)
                return@Page
            }
            is Loaded.Ready -> loaded.value
        }
        if (host == null) {
            Line("This host is gone.", Tone.Muted)
            return@Page
        }
        Text(host.title(), color = LocalPalette.current.textPrimary, style = Type.Heading2)
        Line(host.route(), Tone.Muted)
        HostConnection(bridge, keys, links, id, unlock)
        HostTerminalList(links, id, onTerminal, onNewTerminal)
        HostCheck(bridge, keys, id, unlock, onPinned = { generation++ })
        SetUp(bridge, keys, host, device, onKeys)
    }
}

@Composable
private fun HostConnection(bridge: Bridge, keys: KeyRing, links: HostLinks, id: String, unlock: suspend () -> Boolean) {
    val scope = rememberCoroutineScope()
    var opening by remember { mutableStateOf(false) }
    var openFailure by remember { mutableStateOf<String?>(null) }

    fun connect() {
        openFailure = null
        if (links.isOpen(id)) {
            links.connect(id)
            return
        }
        scope.launch {
            opening = true
            openFailure = attempt({ it }) {
                val key = unlockedKey(keys, KeyKind.Terminal, unlock) ?: return@attempt STAYS_LOCKED
                links.adopt(id, handedOver({ bridge.openLink(id, key) }, links::discard))
                null
            }
            opening = false
        }
    }

    SectionTitle("Connection")
    ConnectionState(links.status(id), opening, onConnect = ::connect, onDisconnect = { links.stop(id) })
    openFailure?.let { Line(it, Tone.Error) }
}

@Composable
private fun HostCheck(bridge: Bridge, keys: KeyRing, id: String, unlock: suspend () -> Boolean, onPinned: () -> Unit) {
    val scope = rememberCoroutineScope()
    var state by remember { mutableStateOf<CheckState>(CheckState.Idle) }

    fun check(kind: KeyKind) {
        scope.launch {
            state = CheckState.Running(kind)
            state = attempt({ CheckState.Failed(it) }) {
                val key = unlockedKey(keys, kind, unlock) ?: return@attempt CheckState.Failed(STAYS_LOCKED)
                CheckState.Done(kind, bridge.checkKey(id, kind, key))
            }
        }
    }

    SectionTitle("Check")
    Row {
        TextAction("Terminal key", enabled = state !is CheckState.Running) { check(KeyKind.Terminal) }
        TextAction("Background key", enabled = state !is CheckState.Running) { check(KeyKind.Background) }
    }
    CheckResult(state, onTrust = { refusal, kind ->
        scope.launch {
            attempt({ state = CheckState.Failed(it) }) {
                offScreen { bridge.pin(id, refusal.hop, refusal.offered) }
                onPinned()
                check(kind)
            }
        }
    })
}

private fun mayDo(kind: KeyKind): String = when (kind) {
    KeyKind.Terminal -> "which opens terminals"
    KeyKind.Background -> "which only syncs notes"
}

@Composable
private fun CheckResult(state: CheckState, onTrust: (HostKeyRefusal, KeyKind) -> Unit) {
    when (state) {
        CheckState.Idle -> Unit
        is CheckState.Running -> Line("Connecting with the ${state.kind.wire} key…", Tone.Muted)
        is CheckState.Failed -> Line(state.message, Tone.Error)
        is CheckState.Done -> {
            val check = state.check
            val refusal = check.hostKey
            when {
                check.ready -> Line("Ready: microide ${check.release}, protocol ${check.protocol}, with the ${state.kind.wire} key, ${mayDo(state.kind)}.", Tone.Ready)
                refusal != null && refusal.pinned.isEmpty() -> {
                    Line("First connection to ${hopName(refusal.hop)}. It offers this key:")
                    CodeBlock(refusal.offered)
                    if (refusal.offeredFile.isNotEmpty()) {
                        Line("Compare it with what this shows when run on that machine:", Tone.Muted, small = true)
                        CodeBlock("ssh-keygen -lf ${refusal.offeredFile}")
                    }
                    PrimaryAction("Trust this key") { onTrust(refusal, state.kind) }
                }
                refusal != null -> {
                    Line("The key of ${hopName(refusal.hop)} changed. Nothing was sent to it.", Tone.Error)
                    CodeBlock("Trusted: ${refusal.pinned}\nOffered: ${refusal.offered}")
                    Line("If the machine was reinstalled, forget the old key in the host's settings and connect again.", Tone.Muted, small = true)
                }
                else -> Line(check.message, Tone.Error)
            }
        }
    }
}

@Composable
private fun SetUp(bridge: Bridge, keys: KeyRing, host: Host, device: String, onKeys: () -> Unit) {
    val made = when (val loaded = loadedOffScreen { keys.missing().isEmpty() }) {
        null -> return
        is Loaded.Failed -> {
            SectionTitle("Set up")
            Line(loaded.message, Tone.Error)
            return
        }
        is Loaded.Ready -> loaded.value
    }
    if (!made) {
        SectionTitle("Set up")
        Line("Make the phone's keys first; this page then shows the lines to add on the host.", Tone.Muted)
        TextAction("Keys", onClick = onKeys)
        return
    }
    val hostBlock = loadedOffScreen(device) { bridge.authorizedKeys(device) }
    SectionTitle("On ${host.target.label()}")
    AuthorizedKeysBlock(hostBlock)
    val jump = host.jump ?: return
    val jumpBlock = loadedOffScreen(host.id, device) { bridge.jumpAuthorizedKeys(host.id, device) }
    SectionTitle("On ${jump.label()}")
    Line("These lines let the phone pass through to ${host.target.address} and nothing else: no shell, no command.", Tone.Muted, small = true)
    AuthorizedKeysBlock(jumpBlock)
}

@Composable
private fun AuthorizedKeysBlock(block: Loaded<String>?) {
    when (block) {
        null -> Unit
        is Loaded.Failed -> Line(block.message, Tone.Error)
        is Loaded.Ready -> {
            Line("Add these lines to ~/.ssh/authorized_keys:", small = true)
            CodeBlock(block.value.trimEnd())
            CopyAction("authorized_keys", block.value)
        }
    }
}
