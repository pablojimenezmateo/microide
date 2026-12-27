package dev.pjimenez.microide.bridge

enum class KeyState { NotMade, Lost, Made }

fun keyStates(saved: Map<KeyKind, SavedKey?>, isUsable: (String) -> Boolean): Map<KeyKind, KeyState> =
    saved.mapValues { (_, key) ->
        when {
            key == null -> KeyState.NotMade
            isUsable(key.keystoreKey) -> KeyState.Made
            else -> KeyState.Lost
        }
    }

class KeyRing(private val bridge: Bridge) {
    fun states(): Map<KeyKind, KeyState> = keyStates(saved()) { KeystoreKeys.usable(it) != null }

    private fun saved(): Map<KeyKind, SavedKey?> = bridge.savedKeys()

    fun keystoreKey(kind: KeyKind): NamedKey =
        KeystoreKeys.usable(savedKey(kind).keystoreKey)
            ?: throw BridgeError("The phone's keystore lost the ${kind.wire} key; make it again on the Keys page")

    private fun savedKey(kind: KeyKind): SavedKey = saved()[kind] ?: throw BridgeError("The ${kind.wire} key has not been made")

    fun missing(): List<KeyKind> = states().filterValues { it != KeyState.Made }.keys.toList()

    fun prepare(kind: KeyKind, windowSeconds: Int = KeystoreKeys.DEFAULT_WINDOW_SECONDS): NamedKey =
        KeystoreKeys.nameFor(kind, windowSeconds).let { KeystoreKeys.usable(it) ?: KeystoreKeys.create(it) }

    fun startOver(kind: KeyKind): NamedKey {
        bridge.forgetSavedKey(kind)
        return prepare(kind)
    }

    fun create(kind: KeyKind, keystore: NamedKey) {
        try {
            bridge.createKey(kind, keystore)
        } finally {
            forgetUnused()
        }
    }

    fun terminalWindowSeconds(): Int = KeystoreKeys.windowSecondsOf(savedKey(KeyKind.Terminal).keystoreKey)

    fun setTerminalWindow(old: NamedKey, new: NamedKey) {
        if (old.name == new.name) {
            return
        }
        try {
            bridge.rewrapKey(KeyKind.Terminal, old, new)
        } finally {
            forgetUnused()
        }
    }

    fun forgetUnused() {
        val kept = saved().values.mapNotNull { it?.keystoreKey }.toSet() + missing().map { KeystoreKeys.nameFor(it) }
        KeystoreKeys.forgetAllBut(kept)
    }
}
