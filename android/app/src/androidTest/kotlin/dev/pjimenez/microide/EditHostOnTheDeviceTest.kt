package dev.pjimenez.microide

import androidx.activity.ComponentActivity
import androidx.compose.ui.test.assertTextEquals
import androidx.compose.ui.test.hasSetTextAction
import androidx.compose.ui.test.junit4.StateRestorationTester
import androidx.compose.ui.test.junit4.v2.createAndroidComposeRule
import androidx.compose.ui.test.onNodeWithText
import androidx.compose.ui.test.performClick
import androidx.compose.ui.test.performScrollTo
import androidx.compose.ui.test.performTextReplacement
import androidx.lifecycle.lifecycleScope
import androidx.test.ext.junit.runners.AndroidJUnit4
import dev.pjimenez.microide.bridge.Bridge
import dev.pjimenez.microide.bridge.Endpoint
import dev.pjimenez.microide.bridge.Hop
import dev.pjimenez.microide.bridge.Host
import dev.pjimenez.microide.ui.EditHostScreen
import dev.pjimenez.microide.ui.HostChanges
import dev.pjimenez.microide.ui.theme.MicroideTheme
import java.io.File
import org.junit.Assert.assertEquals
import org.junit.Before
import org.junit.Rule
import org.junit.Test
import org.junit.runner.RunWith

private const val PINNED = "ssh-ed25519 SHA256:aOfqPT+mHMrfDcG/ifwVW4NY3L6hOeUICZ8Y7LRpxms"

@RunWith(AndroidJUnit4::class)
class EditHostOnTheDeviceTest {
    @get:Rule
    val compose = createAndroidComposeRule<ComponentActivity>()

    private lateinit var bridge: Bridge

    @Before
    fun freshBridge() {
        compose.awaitOffScreenWork()
        val root = File(compose.activity.cacheDir, "edit-host-test").apply {
            deleteRecursively()
            mkdirs()
        }
        bridge = Bridge(File(root, "files").apply { mkdirs() }, File(root, "no-backup").apply { mkdirs() })
    }

    @Test
    fun whatWasTypedSurvivesTheActivityBeingRecreated() {
        val restoration = StateRestorationTester(compose)
        restoration.setContent { MicroideTheme { EditHostScreen(bridge, changes(), null, onDone = {}, onRemoved = {}) } }
        val values = listOf("build", "10.0.2.2", "22301", "dev")
        values.forEachIndexed { index, value -> field(index).performTextReplacement(value) }
        compose.onNodeWithText("Through a jump host").performClick()
        field(4).performTextReplacement("jump.example")

        restoration.emulateSavedInstanceStateRestore()

        values.forEachIndexed { index, value -> field(index).assertTextEquals(value) }
        field(4).assertTextEquals("jump.example")
    }

    @Test
    fun forgettingAPinnedKeyTakesItOffThePage() {
        val id = bridge.putHost(Host(name = "build", target = Endpoint("10.0.2.2", 22301, "dev")))
        bridge.pin(id, Hop.Target, PINNED)
        compose.setContent { MicroideTheme { EditHostScreen(bridge, changes(), id, onDone = {}, onRemoved = {}) } }
        compose.onNodeWithText("host key $PINNED").assertExists()

        compose.onNodeWithText("Forget the host key", substring = true).performClick()
        compose.onNodeWithText("Forget").performClick()

        compose.onNodeWithText("host key $PINNED").assertDoesNotExist()
        compose.onNodeWithText("The host key is forgotten", substring = true).assertExists()
        assertEquals("", bridge.hosts().single().target.pinnedKey)
    }

    @Test
    fun savingEndsTheLinkOnlyOfAHostThatIsReachedAnotherWay() {
        val id = bridge.putHost(Host(name = "build", target = Endpoint("10.0.2.2", 22301, "dev")))
        bridge.pin(id, Hop.Target, PINNED)
        val done = mutableListOf<String>()
        val changes = changes(closeLink = { done += "close" }, relinkNotes = { done += "relink" })
        compose.setContent { MicroideTheme { EditHostScreen(bridge, changes, id, onDone = { done += "leave" }, onRemoved = {}) } }

        field(0).performTextReplacement("renamed")
        compose.onNodeWithText("Save").performScrollTo().performClick()
        field(1).performTextReplacement("10.0.2.3")
        compose.onNodeWithText("Save").performScrollTo().performClick()

        compose.runOnIdle { assertEquals(listOf("relink", "leave", "relink", "close", "leave"), done) }
    }

    private fun changes(closeLink: (String) -> Unit = {}, relinkNotes: () -> Unit = {}) =
        HostChanges(compose.activity.lifecycleScope, closeLink, relinkNotes)

    private fun field(index: Int) = compose.onAllNodes(hasSetTextAction())[index]
}
