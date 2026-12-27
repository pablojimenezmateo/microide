package dev.pjimenez.microide

import androidx.activity.ComponentActivity
import androidx.compose.ui.test.junit4.v2.createAndroidComposeRule
import androidx.compose.ui.test.onNodeWithText
import androidx.compose.ui.test.performClick
import androidx.test.ext.junit.runners.AndroidJUnit4
import dev.pjimenez.microide.bridge.Bridge
import dev.pjimenez.microide.bridge.KeyRing
import dev.pjimenez.microide.ui.App
import dev.pjimenez.microide.ui.AppState
import dev.pjimenez.microide.ui.CANNOT_END
import dev.pjimenez.microide.ui.Screen
import dev.pjimenez.microide.ui.endQuestion
import dev.pjimenez.microide.ui.theme.MicroideTheme
import java.io.File
import org.junit.Assert.assertEquals
import org.junit.Before
import org.junit.Rule
import org.junit.Test
import org.junit.runner.RunWith

@RunWith(AndroidJUnit4::class)
class EndQuestionOnTheDeviceTest {
    @get:Rule
    val compose = createAndroidComposeRule<ComponentActivity>()

    private val terminal = Screen.HostTerminal("no such host", 7, "/srv/app · vim")
    private lateinit var state: AppState

    @Before
    fun aTerminalOfAHostThatIsNotConnected() {
        compose.awaitOffScreenWork()
        val root = File(compose.activity.cacheDir, "end-question-test").apply {
            deleteRecursively()
            mkdirs()
        }
        val bridge = Bridge(File(root, "files").apply { mkdirs() }, File(root, "no-backup").apply { mkdirs() })
        compose.runOnUiThread { state = AppState().apply { open(terminal) } }
        compose.setContent { MicroideTheme { App(state, bridge, KeyRing(bridge), "test phone") { false } } }
        compose.onNodeWithText("Close").performClick()
    }

    @Test
    fun closeAsksNamingTheTerminalAndKeepLeavesItOpen() {
        compose.onNodeWithText(endQuestion("/srv/app · vim")).assertExists()

        compose.onNodeWithText("Keep").performClick()

        compose.onNodeWithText("Keep").assertDoesNotExist()
        assertEquals(terminal, state.screen)
    }

    @Test
    fun endingWithoutTheHostSaysSoAndKeepsTheQuestion() {
        compose.onNodeWithText("End").performClick()

        compose.onNodeWithText(CANNOT_END).assertExists()
        compose.onNodeWithText("Keep").assertExists()
        assertEquals(terminal, state.screen)
    }
}
