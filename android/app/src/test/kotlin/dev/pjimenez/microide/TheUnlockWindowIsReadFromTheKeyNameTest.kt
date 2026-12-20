package dev.pjimenez.microide

import dev.pjimenez.microide.bridge.BridgeError
import dev.pjimenez.microide.bridge.KeyKind
import dev.pjimenez.microide.bridge.KeystoreKeys
import org.junit.Assert.assertEquals
import org.junit.Assert.assertThrows
import org.junit.Test

class TheUnlockWindowIsReadFromTheKeyNameTest {
    @Test
    fun everyWindowTheAppOffersReadsBackFromItsName() {
        for (seconds in KeystoreKeys.WINDOWS_SECONDS) {
            assertEquals(seconds, KeystoreKeys.windowSecondsOf(KeystoreKeys.nameFor(KeyKind.Terminal, seconds)))
        }
    }

    @Test
    fun aNameWithoutOneOfTheAppsWindowsIsAnError() {
        val names = listOf(
            KeystoreKeys.nameFor(KeyKind.Background),
            KeystoreKeys.nameFor(KeyKind.Terminal, 120),
            KeystoreKeys.nameFor(KeyKind.Terminal, 300) + "x",
            "300",
        )
        for (name in names) {
            val error = assertThrows(name, BridgeError::class.java) { KeystoreKeys.windowSecondsOf(name) }
            assertEquals("The terminal key's keystore entry $name names no unlock window: pick one to set it again", error.message)
        }
    }
}
