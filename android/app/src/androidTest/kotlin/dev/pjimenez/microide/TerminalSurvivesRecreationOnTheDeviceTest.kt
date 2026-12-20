package dev.pjimenez.microide

import android.app.UiModeManager
import android.content.pm.ActivityInfo
import android.content.res.Configuration
import android.view.View
import android.view.ViewGroup
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.test.junit4.v2.createAndroidComposeRule
import androidx.compose.ui.test.onNodeWithContentDescription
import androidx.compose.ui.test.onNodeWithText
import androidx.compose.ui.test.onRoot
import androidx.compose.ui.test.performClick
import androidx.compose.ui.test.performScrollTo
import androidx.compose.ui.test.performTouchInput
import androidx.compose.ui.test.swipe
import androidx.test.ext.junit.runners.AndroidJUnit4
import dev.pjimenez.microide.bridge.TerminalFrame
import dev.pjimenez.microide.bridge.TerminalNative
import dev.pjimenez.microide.ui.terminal.TerminalSettings
import dev.pjimenez.microide.ui.terminal.TerminalView
import java.nio.ByteOrder
import org.junit.After
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNotSame
import org.junit.Assert.assertTrue
import org.junit.Before
import org.junit.Rule
import org.junit.Test
import org.junit.runner.RunWith

@RunWith(AndroidJUnit4::class)
class TerminalSurvivesRecreationOnTheDeviceTest {
    @get:Rule
    val compose = createAndroidComposeRule<MainActivity>()

    private var rowWithHardwareKeyboard = false

    @Before
    fun showTheKeyRow() {
        rowWithHardwareKeyboard = TerminalSettings.keyRowWithHardwareKeyboard(compose.activity)
        TerminalSettings.setKeyRowWithHardwareKeyboard(compose.activity, true)
    }

    @After
    fun restore() {
        TerminalSettings.setKeyRowWithHardwareKeyboard(compose.activity, rowWithHardwareKeyboard)
        compose.activity.getSystemService(UiModeManager::class.java).setApplicationNightMode(UiModeManager.MODE_NIGHT_AUTO)
        compose.runOnUiThread { compose.activity.requestedOrientation = ActivityInfo.SCREEN_ORIENTATION_UNSPECIFIED }
    }

    @Test
    fun rotatingAndChangingThemeKeepTheLinesTheSelectionAndAnArmedModifier() {
        compose.onNodeWithText("Recording").performClick()
        val first = awaitTerminal(null)
        val handle = first.terminal.handle
        compose.waitUntil(10_000) { header(handle, TerminalFrame.LINE_COUNT) >= 1500 }
        val top = IntArray(2).also(first::getLocationInWindow)[1]
        compose.onRoot().performTouchInput {
            swipe(Offset(centerX, top + 100f), Offset(centerX, top + 1100f), 400)
        }
        compose.waitForIdle()
        assertTrue("the swipe scrolled back", header(handle, TerminalFrame.SCROLL_BACK) > 0)
        val selected = selectTopWord(handle)
        assertTrue("a word on the top row is selected: [$selected]", selected.isNotEmpty())
        tapRowKey("Ctrl")
        compose.onNodeWithContentDescription("Ctrl armed").assertExists()

        compose.runOnUiThread { compose.activity.requestedOrientation = ActivityInfo.SCREEN_ORIENTATION_LANDSCAPE }
        val rotated = awaitTerminal(first)
        expectTheSameTerminal(handle, rotated, selected)

        val night = compose.activity.resources.configuration.uiMode and Configuration.UI_MODE_NIGHT_MASK == Configuration.UI_MODE_NIGHT_YES
        compose.activity.getSystemService(UiModeManager::class.java)
            .setApplicationNightMode(if (night) UiModeManager.MODE_NIGHT_NO else UiModeManager.MODE_NIGHT_YES)
        val rethemed = awaitTerminal(rotated)
        expectTheSameTerminal(handle, rethemed, selected)
        assertEquals("the top row is still the same line", selected, selectTopWord(handle))
    }

    private fun expectTheSameTerminal(handle: Long, view: TerminalView, selected: String) {
        assertEquals("the new view drives the same terminal", handle, view.terminal.handle)
        compose.onNodeWithContentDescription("Ctrl armed").assertExists()
        assertTrue("still reading the scrollback", header(handle, TerminalFrame.SCROLL_BACK) > 0)
        var text = ""
        compose.runOnUiThread { text = TerminalNative.selectionText(handle) }
        assertEquals("the selection is kept", selected, text)
    }

    private fun selectTopWord(handle: Long): String {
        var text = ""
        compose.runOnUiThread {
            TerminalNative.clearSelection(handle)
            TerminalNative.selectWord(handle, 0, 11)
            text = TerminalNative.selectionText(handle)
        }
        return text
    }

    private fun tapRowKey(description: String) {
        compose.onNodeWithContentDescription(description).performScrollTo().performClick()
        compose.waitForIdle()
    }

    private fun header(handle: Long, index: Int): Int {
        var value = 0
        compose.runOnUiThread {
            value = TerminalNative.ops(handle).order(ByteOrder.nativeOrder()).asIntBuffer().get(index)
        }
        return value
    }

    private fun awaitTerminal(previous: TerminalView?): TerminalView {
        var found: TerminalView? = null
        compose.waitUntil(10_000) {
            compose.waitForIdle()
            found = compose.activity.window?.decorView?.let(::findTerminal)?.takeIf { it !== previous && it.isAttachedToWindow }
            found != null
        }
        if (previous != null) {
            assertNotSame(previous, found)
        }
        return found!!
    }

    private fun findTerminal(view: View): TerminalView? = when (view) {
        is TerminalView -> view
        is ViewGroup -> (0 until view.childCount).firstNotNullOfOrNull { findTerminal(view.getChildAt(it)) }
        else -> null
    }
}
