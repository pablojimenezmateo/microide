package dev.pjimenez.microide.bridge

class KeyRing(private val bridge: Bridge) {
    fun saved(): Map<KeyKind, SavedKey?> = bridge.savedKeys()

    fun keystoreKey(kind: KeyKind): NamedKey {
        val saved = saved()[kind] ?: throw BridgeError("The ${kind.wire} key has not been made")
        return KeystoreKeys.existing(saved.keystoreKey)
            ?: throw BridgeError("The phone's keystore lost the ${kind.wire} key; make the keys again")
    }

    fun missing(): List<KeyKind> = saved().filterValues { it == null }.keys.toList()

    fun prepare(kind: KeyKind, windowSeconds: Int = KeystoreKeys.DEFAULT_WINDOW_SECONDS): NamedKey =
        KeystoreKeys.nameFor(kind, windowSeconds).let { KeystoreKeys.existing(it) ?: KeystoreKeys.create(it) }

    fun create(kind: KeyKind, keystore: NamedKey) {
        try {
            bridge.createKey(kind, keystore)
        } finally {
            forgetUnused()
        }
    }

    fun terminalWindowSeconds(): Int =
        saved()[KeyKind.Terminal]?.let { KeystoreKeys.windowSecondsOf(it.keystoreKey) } ?: KeystoreKeys.DEFAULT_WINDOW_SECONDS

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
