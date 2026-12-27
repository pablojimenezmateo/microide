package dev.pjimenez.microide

import androidx.activity.ComponentActivity
import androidx.compose.ui.test.junit4.v2.createAndroidComposeRule
import androidx.compose.ui.test.onNodeWithText
import androidx.compose.ui.test.performClick
import androidx.test.ext.junit.runners.AndroidJUnit4
import dev.pjimenez.microide.bridge.Bridge
import dev.pjimenez.microide.bridge.Endpoint
import dev.pjimenez.microide.bridge.Host
import dev.pjimenez.microide.bridge.KeyRing
import dev.pjimenez.microide.ui.App
import dev.pjimenez.microide.ui.AppState
import dev.pjimenez.microide.ui.theme.MicroideTheme
import java.io.File
import org.junit.Assert.assertTrue
import org.junit.Before
import org.junit.Rule
import org.junit.Test
import org.junit.runner.RunWith

@RunWith(AndroidJUnit4::class)
class NavigationOnTheDeviceTest {
    @get:Rule
    val compose = createAndroidComposeRule<ComponentActivity>()

    private lateinit var bridge: Bridge

    @Before
    fun oneHost() {
        compose.awaitOffScreenWork()
        val root = File(compose.activity.cacheDir, "navigation-test").apply {
            deleteRecursively()
            mkdirs()
        }
        bridge = Bridge(File(root, "files").apply { mkdirs() }, File(root, "no-backup").apply { mkdirs() })
        bridge.putHost(Host(name = "build", target = Endpoint("10.0.2.2", 22301, "dev")))
        compose.setContent { MicroideTheme { App(AppState(), bridge, KeyRing(bridge), "test phone") { false } } }
    }

    @Test
    fun backFromAPageReturnsToThePageThatOpenedIt() {
        compose.onNodeWithText("build").performClick()
        compose.onNodeWithText("Edit").performClick()
        compose.onNodeWithText("Edit host").assertExists()

        compose.onNodeWithText("Back").performClick()
        compose.onNodeWithText("Edit").assertExists()

        compose.onNodeWithText("Edit").performClick()
        compose.onNodeWithText("Save").performClick()
        compose.onNodeWithText("Edit").assertExists()

        compose.onNodeWithText("Back").performClick()
        compose.onNodeWithText("Add").assertExists()
        compose.onNodeWithText("Back").assertDoesNotExist()
    }

    @Test
    fun removingAHostReturnsToTheHosts() {
        compose.onNodeWithText("build").performClick()
        compose.onNodeWithText("Edit").performClick()
        compose.onNodeWithText("Remove…").performClick()
        compose.onNodeWithText("Remove").performClick()

        compose.onNodeWithText("Add").assertExists()
        compose.onNodeWithText("Back").assertDoesNotExist()
        assertTrue("the host is gone", bridge.hosts().isEmpty())
    }
}
