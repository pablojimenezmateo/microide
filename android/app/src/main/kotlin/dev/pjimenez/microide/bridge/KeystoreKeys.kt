package dev.pjimenez.microide.bridge

import android.security.keystore.KeyGenParameterSpec
import android.security.keystore.KeyPermanentlyInvalidatedException
import android.security.keystore.KeyProperties
import android.security.keystore.UserNotAuthenticatedException
import java.security.KeyStore
import javax.crypto.Cipher
import javax.crypto.KeyGenerator
import javax.crypto.SecretKey

data class NamedKey(val name: String, val key: SecretKey)

object KeystoreKeys {
    const val DEFAULT_WINDOW_SECONDS = 300
    val WINDOWS_SECONDS = listOf(60, 300, 900)

    private const val PROVIDER = "AndroidKeyStore"
    private const val BACKGROUND = "microide.background"
    private const val TERMINAL_PREFIX = "microide.terminal."

    fun nameFor(kind: KeyKind, windowSeconds: Int = DEFAULT_WINDOW_SECONDS): String =
        when (kind) {
            KeyKind.Background -> BACKGROUND
            KeyKind.Terminal -> TERMINAL_PREFIX + windowSeconds
        }

    fun windowSecondsOf(name: String): Int =
        name.takeIf { it.startsWith(TERMINAL_PREFIX) }?.removePrefix(TERMINAL_PREFIX)?.toIntOrNull()?.takeIf { it in WINDOWS_SECONDS }
            ?: throw BridgeError("The terminal key's keystore entry $name names no unlock window: pick one to set it again")

    fun usable(name: String): NamedKey? =
        try {
            (store().getKey(name, null) as? SecretKey)?.let { NamedKey(name, it) }?.also { needsUnlock(it) }
        } catch (_: KeyPermanentlyInvalidatedException) {
            null
        }

    fun create(name: String): NamedKey {
        val spec = KeyGenParameterSpec.Builder(name, KeyProperties.PURPOSE_ENCRYPT or KeyProperties.PURPOSE_DECRYPT)
            .setBlockModes(KeyProperties.BLOCK_MODE_GCM)
            .setEncryptionPaddings(KeyProperties.ENCRYPTION_PADDING_NONE)
            .setKeySize(256)
        if (name.startsWith(TERMINAL_PREFIX)) {
            spec.setUserAuthenticationRequired(true)
                .setUserAuthenticationParameters(
                    windowSecondsOf(name),
                    KeyProperties.AUTH_BIOMETRIC_STRONG or KeyProperties.AUTH_DEVICE_CREDENTIAL,
                )
        }
        val generator = KeyGenerator.getInstance(KeyProperties.KEY_ALGORITHM_AES, PROVIDER)
        generator.init(spec.build())
        return NamedKey(name, generator.generateKey())
    }

    fun forgetAllBut(kept: Set<String>) {
        val store = store()
        store.aliases().toList()
            .filter { (it == BACKGROUND || it.startsWith(TERMINAL_PREFIX)) && it !in kept }
            .forEach { store.deleteEntry(it) }
    }

    fun needsUnlock(key: NamedKey): Boolean =
        try {
            Cipher.getInstance("AES/GCM/NoPadding").init(Cipher.ENCRYPT_MODE, key.key)
            false
        } catch (_: UserNotAuthenticatedException) {
            true
        }

    private fun store(): KeyStore = KeyStore.getInstance(PROVIDER).apply { load(null) }
}
