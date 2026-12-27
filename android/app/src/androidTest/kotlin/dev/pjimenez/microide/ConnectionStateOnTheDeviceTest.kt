package dev.pjimenez.microide

import androidx.activity.ComponentActivity
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import androidx.compose.ui.test.junit4.v2.createAndroidComposeRule
import androidx.compose.ui.test.onAllNodesWithText
import androidx.compose.ui.test.onNodeWithText
import androidx.compose.ui.test.performClick
import androidx.test.ext.junit.runners.AndroidJUnit4
import androidx.test.platform.app.InstrumentationRegistry
import dev.pjimenez.microide.bridge.Bridge
import dev.pjimenez.microide.bridge.Endpoint
import dev.pjimenez.microide.bridge.Host
import dev.pjimenez.microide.bridge.KeyKind
import dev.pjimenez.microide.bridge.KeyRing
import dev.pjimenez.microide.bridge.KeystoreKeys
import dev.pjimenez.microide.bridge.LinkState
import dev.pjimenez.microide.bridge.LinkStatus
import dev.pjimenez.microide.ui.App
import dev.pjimenez.microide.ui.AppState
import dev.pjimenez.microide.ui.ConnectionState
import dev.pjimenez.microide.ui.theme.MicroideTheme
import java.io.File
import java.security.KeyStore
import org.junit.After
import org.junit.Assert.assertEquals
import org.junit.Rule
import org.junit.Test
import org.junit.runner.RunWith

@RunWith(AndroidJUnit4::class)
class ConnectionStateOnTheDeviceTest {
    @get:Rule
    val compose = createAndroidComposeRule<ComponentActivity>()

    private val keystoreName = "microide-test.terminal"
    private val root = File(InstrumentationRegistry.getInstrumentation().targetContext.cacheDir, "link-test")

    @After
    fun forgetTheTestKey() {
        KeyStore.getInstance("AndroidKeyStore").apply { load(null) }.deleteEntry(keystoreName)
        root.deleteRecursively()
    }

    private data class Shown(
        val status: LinkStatus?,
        val texts: List<String>,
        val actions: List<String>,
        val absent: List<String> = emptyList(),
    )

    @Test
    fun eachStateSaysWhatToDo() {
        val shown = listOf(
            Shown(null, listOf("Not connected."), listOf("Connect")),
            Shown(LinkStatus(LinkState.Connecting), listOf("Connecting…"), listOf("Disconnect")),
            Shown(LinkStatus(LinkState.Ready), listOf("Connected."), listOf("Disconnect")),
            Shown(
                LinkStatus(LinkState.Reconnecting, "the peer closed the connection"),
                listOf("Reconnecting: the peer closed the connection.", "Nothing to do: it reconnects by itself."),
                listOf("Disconnect"),
            ),
            Shown(
                LinkStatus(LinkState.Offline, "Connection refused", retryAtMillis = 0),
                listOf("Offline: Connection refused. Tries again at", "Check the phone's network and that the host is up; it keeps trying."),
                listOf("Try now", "Disconnect"),
            ),
            Shown(
                LinkStatus(LinkState.Refused, "The host refused the key"),
                listOf("Refused: The host refused the key.", "Check the terminal key below"),
                listOf("Connect"),
            ),
            Shown(
                LinkStatus(LinkState.NoServer, "The host has no microide server: open it once from microide on a PC"),
                listOf("The host has no microide server: open it once from microide on a PC."),
                listOf("Connect"),
            ),
            Shown(
                LinkStatus(LinkState.Incompatible, "this app 1.0 (protocol 3) is too old for the host's microide-server 1.2 (protocol 5): update the app"),
                listOf("this app 1.0 (protocol 3) is too old for the host's microide-server 1.2 (protocol 5): update the app."),
                listOf("Connect"),
                absent = listOf("Install the same microide release"),
            ),
            Shown(LinkStatus(LinkState.Stopped), listOf("Disconnected."), listOf("Connect")),
        )
        var status by mutableStateOf<LinkStatus?>(null)
        compose.setContent { MicroideTheme { ConnectionState(status, opening = false, onConnect = {}, onDisconnect = {}) } }
        val everyAction = shown.flatMap { it.actions }.toSet()
        for (expected in shown) {
            status = expected.status
            compose.waitForIdle()
            for (text in expected.texts) {
                compose.onNodeWithText(text, substring = true).assertExists("${expected.status?.state}: $text")
            }
            for (text in expected.absent) {
                compose.onNodeWithText(text, substring = true).assertDoesNotExist()
            }
            for (action in everyAction) {
                val count = compose.onAllNodesWithText(action).fetchSemanticsNodes().size
                assertEquals("${expected.status?.state}: the action $action", if (action in expected.actions) 1 else 0, count)
            }
        }
    }

    @Test
    fun theLinkStateReachesBothHostPages() {
        root.deleteRecursively()
        val bridge = Bridge(File(root, "files").apply { mkdirs() }, File(root, "no-backup").apply { mkdirs() })
        bridge.createKey(KeyKind.Terminal, KeystoreKeys.create(keystoreName))
        val id = bridge.putHost(Host(name = "nowhere", target = Endpoint("127.0.0.1", 9, "nobody")))
        val state = AppState()
        compose.awaitOffScreenWork()
        compose.setContent { MicroideTheme { App(state, bridge, KeyRing(bridge), "test phone") { false } } }

        compose.onNodeWithText("nowhere").performClick()
        compose.onNodeWithText("Not connected.").assertExists()
        compose.onNodeWithText("Connect").performClick()
        waitFor("Offline: ")
        compose.onNodeWithText("Try now").assertExists()

        compose.onNodeWithText("Back").performClick()
        waitFor("Offline: ")

        compose.onNodeWithText("nowhere").performClick()
        compose.onNodeWithText("Disconnect").performClick()
        waitFor("Disconnected.")
        compose.onNodeWithText("Connect").performClick()
        waitFor("Offline: ")

        compose.onNodeWithText("Edit").performClick()
        compose.onNodeWithText("Remove…").performClick()
        compose.onNodeWithText("Remove").performClick()
        compose.onNodeWithText("Add").assertExists()
        assertEquals("removing the host closes its link", false, state.links.isOpen(id))
    }

    private fun waitFor(text: String) {
        compose.waitUntil(10_000) { compose.onAllNodesWithText(text, substring = true).fetchSemanticsNodes().isNotEmpty() }
    }
}
