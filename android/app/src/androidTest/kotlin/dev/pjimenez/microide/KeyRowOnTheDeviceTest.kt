package dev.pjimenez.microide

import android.view.View
import android.view.ViewGroup
import android.view.inputmethod.EditorInfo
import androidx.activity.ComponentActivity
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import androidx.compose.ui.test.junit4.v2.createAndroidComposeRule
import androidx.compose.ui.test.onNodeWithContentDescription
import androidx.compose.ui.test.performClick
import androidx.compose.ui.test.performScrollTo
import androidx.compose.ui.test.performTouchInput
import androidx.test.ext.junit.runners.AndroidJUnit4
import dev.pjimenez.microide.bridge.TerminalNative
import dev.pjimenez.microide.ui.terminal.RECORDING_PREFETCH_LINES
import dev.pjimenez.microide.ui.terminal.RetainedTerminal
import dev.pjimenez.microide.ui.terminal.TerminalScreen
import dev.pjimenez.microide.ui.terminal.TerminalSettings
import dev.pjimenez.microide.ui.terminal.TerminalView
import dev.pjimenez.microide.ui.theme.MicroideTheme
import java.io.File
import org.junit.After
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Before
import org.junit.Rule
import org.junit.Test
import org.junit.runner.RunWith

private const val ESC = "\u001b"

@RunWith(AndroidJUnit4::class)
class KeyRowOnTheDeviceTest {
    @get:Rule
    val compose = createAndroidComposeRule<ComponentActivity>()

    private lateinit var received: File
    private var consumed = 0
    private var rowWithHardwareKeyboard = false
    private lateinit var terminal: RetainedTerminal
    private var shown by mutableStateOf(true)

    @Before
    fun openATerminalThatRecordsWhatItReceives() {
        rowWithHardwareKeyboard = TerminalSettings.keyRowWithHardwareKeyboard(compose.activity)
        TerminalSettings.setKeyRowWithHardwareKeyboard(compose.activity, true)
        val dir = File(compose.activity.noBackupFilesDir, "key-row-test").apply {
            deleteRecursively()
            mkdirs()
        }
        val recording = File(dir, "empty.term").apply { writeText("") }
        received = File(dir, "received")
        val ready = File(dir, "ready")
        val after = "stty raw -echo; : > '${ready.path}'; exec cat > '${received.path}'"
        terminal = RetainedTerminal(TerminalNative.openRecording(recording.path, "/system/bin/sh", after, 24, 80, RECORDING_PREFETCH_LINES))
        compose.setContent {
            MicroideTheme {
                if (shown) {
                    TerminalScreen(terminal)
                }
            }
        }
        awaitTrue("the terminal is in raw mode") { ready.exists() }
    }

    @After
    fun restoreTheSettingAndClose() {
        TerminalSettings.setKeyRowWithHardwareKeyboard(compose.activity, rowWithHardwareKeyboard)
        shown = false
        compose.waitForIdle()
        TerminalNative.close(terminal.handle)
    }

    @Test
    fun stickyCtrlThenAKeyboardLetterSendsTheControlByte() {
        tap("Ctrl")
        compose.onNodeWithContentDescription("Ctrl armed").assertExists()
        type("c")
        expectNext("\u0003")
        compose.onNodeWithContentDescription("Ctrl").assertExists()
        type("c")
        expectNext("c")
    }

    @Test
    fun lockedCtrlStaysForEveryKeyUntilTappedAgain() {
        tap("Ctrl")
        tap("Ctrl armed")
        compose.onNodeWithContentDescription("Ctrl locked").assertExists()
        type("a")
        expectNext("\u0001")
        tap("Left")
        expectNext("$ESC[1;5D")
        compose.onNodeWithContentDescription("Ctrl locked").assertExists()
        tap("Ctrl locked")
        type("a")
        expectNext("a")
    }

    @Test
    fun shiftThenTabSendsBackTab() {
        tap("Shift")
        tap("Tab")
        expectNext("$ESC[Z")
        compose.onNodeWithContentDescription("Shift").assertExists()
    }

    @Test
    fun anArrowRepeatsWhileHeld() {
        val left = compose.onNodeWithContentDescription("Left").performScrollTo()
        left.performTouchInput { down(center) }
        compose.mainClock.advanceTimeBy(1_000)
        left.performTouchInput { up() }
        awaitTrue("the arrow repeated") { received.length() >= consumed + 5 * "$ESC[D".length }
        Thread.sleep(200)
        val bytes = String(received.readBytes(), Charsets.ISO_8859_1).substring(consumed)
        assertTrue("only Left was sent: ${visible(bytes)}", bytes.isNotEmpty() && bytes.replace("$ESC[D", "").isEmpty())
        assertTrue("held for a second it repeats: ${bytes.length / 3} times", bytes.length / 3 >= 5)
    }

    private fun tap(description: String) {
        compose.onNodeWithContentDescription(description).performScrollTo().performClick()
        compose.waitForIdle()
    }

    private fun type(text: String) {
        compose.runOnUiThread { terminalView().onCreateInputConnection(EditorInfo()).commitText(text, 1) }
        compose.waitForIdle()
    }

    private fun terminalView(): TerminalView = findTerminal(compose.activity.window.decorView)!!

    private fun findTerminal(view: View): TerminalView? = when (view) {
        is TerminalView -> view
        is ViewGroup -> (0 until view.childCount).firstNotNullOfOrNull { findTerminal(view.getChildAt(it)) }
        else -> null
    }

    private fun expectNext(expected: String) {
        awaitTrue("${visible(expected)} arrives") { received.length() >= consumed + expected.length }
        val bytes = String(received.readBytes(), Charsets.ISO_8859_1)
        assertEquals(visible(expected), visible(bytes.substring(consumed)))
        consumed = bytes.length
    }

    private fun awaitTrue(what: String, condition: () -> Boolean) {
        val deadline = System.nanoTime() + 5_000_000_000L
        while (!condition()) {
            assertTrue("timed out waiting until $what", System.nanoTime() < deadline)
            Thread.sleep(20)
        }
    }

    private fun visible(bytes: String): String = bytes.replace(ESC, "^[").map { if (it < ' ') "^" + ('@' + it.code) else "$it" }.joinToString("")
}
