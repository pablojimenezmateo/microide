package dev.pjimenez.microide

import dev.pjimenez.microide.bridge.KeyKind
import dev.pjimenez.microide.bridge.KeyState
import dev.pjimenez.microide.bridge.SavedKey
import dev.pjimenez.microide.bridge.keyStates
import dev.pjimenez.microide.ui.KeysPage
import dev.pjimenez.microide.ui.Loaded
import dev.pjimenez.microide.ui.keysPage
import org.junit.Assert.assertEquals
import org.junit.Test

class AKeysReadFailureIsShownTest {
    private val made = SavedKey("ssh-ed25519 AAAA", "terminal-300")

    @Test
    fun anUnreadableKeyListShowsItsTextAndOffersNoKeysToMake() {
        assertEquals(KeysPage.Failed("The keys could not be listed"), keysPage(Loaded.Failed("The keys could not be listed")))
    }

    @Test
    fun aMissingKeyOffersToMakeThemAndBothMadeOffersNothing() {
        assertEquals(KeysPage.MakeKeys(lost = emptyList()), keysPage(Loaded.Ready(mapOf(KeyKind.Terminal to KeyState.Made, KeyKind.Background to KeyState.NotMade))))
        assertEquals(KeysPage.Made, keysPage(Loaded.Ready(mapOf(KeyKind.Terminal to KeyState.Made, KeyKind.Background to KeyState.Made))))
    }

    @Test
    fun aKeyThatTheKeystoreLostIsOfferedToBeMadeAgain() {
        val saved = mapOf(KeyKind.Terminal to made, KeyKind.Background to made.copy(keystoreKey = "background"))
        val states = keyStates(saved) { it == "background" }
        assertEquals(mapOf(KeyKind.Terminal to KeyState.Lost, KeyKind.Background to KeyState.Made), states)
        assertEquals(KeysPage.MakeKeys(lost = listOf(KeyKind.Terminal)), keysPage(Loaded.Ready(states)))
        assertEquals(KeyState.NotMade, keyStates(mapOf(KeyKind.Terminal to null)) { true }[KeyKind.Terminal])
    }
}
