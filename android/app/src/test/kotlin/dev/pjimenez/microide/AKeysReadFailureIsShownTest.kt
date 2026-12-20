package dev.pjimenez.microide

import dev.pjimenez.microide.bridge.BridgeError
import dev.pjimenez.microide.bridge.KeyKind
import dev.pjimenez.microide.bridge.SavedKey
import dev.pjimenez.microide.ui.KeysPage
import dev.pjimenez.microide.ui.keysPage
import org.junit.Assert.assertEquals
import org.junit.Test

class AKeysReadFailureIsShownTest {
    private val made = SavedKey("ssh-ed25519 AAAA", "terminal-300")

    @Test
    fun anUnreadableKeyListShowsItsTextAndOffersNoKeysToMake() {
        assertEquals(KeysPage.Failed("The keys could not be listed"), keysPage { throw BridgeError("The keys could not be listed") })
    }

    @Test
    fun aMissingKeyOffersToMakeThemAndBothMadeOffersNothing() {
        assertEquals(KeysPage.MakeKeys, keysPage { mapOf(KeyKind.Terminal to made, KeyKind.Background to null) })
        assertEquals(KeysPage.Made, keysPage { mapOf(KeyKind.Terminal to made, KeyKind.Background to made) })
    }
}
