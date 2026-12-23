package dev.pjimenez.microide

import android.graphics.Typeface
import android.os.SystemClock
import android.view.KeyCharacterMap
import android.view.KeyEvent
import android.view.View
import android.view.inputmethod.EditorInfo
import android.view.inputmethod.InputConnection
import androidx.activity.ComponentActivity
import androidx.test.core.app.ActivityScenario
import androidx.test.ext.junit.runners.AndroidJUnit4
import androidx.test.platform.app.InstrumentationRegistry
import dev.pjimenez.microide.bridge.TerminalNative
import dev.pjimenez.microide.ui.terminal.HardwareKeys
import dev.pjimenez.microide.ui.terminal.KeyAction
import dev.pjimenez.microide.ui.terminal.RECORDING_PREFETCH_LINES
import dev.pjimenez.microide.ui.terminal.RetainedTerminal
import dev.pjimenez.microide.ui.terminal.TerminalView
import java.io.File
import org.junit.After
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Before
import org.junit.Test
import org.junit.runner.RunWith

private const val END = "|"

@RunWith(AndroidJUnit4::class)
class TerminalInputOnTheDeviceTest {
    private val instrumentation = InstrumentationRegistry.getInstrumentation()
    private val context = instrumentation.targetContext
    private lateinit var activity: ActivityScenario<ComponentActivity>
    private lateinit var folder: File
    private lateinit var view: TerminalView
    private lateinit var keyboard: InputConnection

    @Before
    fun openAProgramThatKeepsWhatIsTyped() {
        folder = File(context.cacheDir, "terminal-input-test").apply {
            deleteRecursively()
            mkdirs()
        }
        val recording = File(folder, "empty.term").apply { writeText("") }
        val program = "stty raw -echo; touch '$folder/ready'; exec cat > '$folder/typed'"
        val handle = TerminalNative.openRecording(recording.path, "/system/bin/sh", program, 24, 80, RECORDING_PREFETCH_LINES)
        assertTrue(handle != 0L)
        await("the program reads") { File(folder, "ready").exists() }
        activity = ActivityScenario.launch(ComponentActivity::class.java)
        activity.onActivity {
            view = TerminalView(it, RetainedTerminal(handle), Typeface.MONOSPACE, onLink = {}, onState = {}, onBell = {})
            it.setContentView(view)
            view.requestFocus()
            keyboard = view.onCreateInputConnection(EditorInfo())
        }
        await("the terminal has the keyboard's focus") { view.hasWindowFocus() && view.isFocused }
    }

    @After
    fun closeTerminal() {
        activity.onActivity {
            it.setContentView(View(it))
            view.release()
            TerminalNative.close(view.terminal.handle)
        }
        activity.close()
        folder.deleteRecursively()
    }

    private fun await(what: String, reached: () -> Boolean) {
        val deadline = SystemClock.uptimeMillis() + 10_000
        while (!reached()) {
            assertTrue(what, SystemClock.uptimeMillis() < deadline)
            SystemClock.sleep(20)
        }
    }

    private fun typed(type: () -> Unit): String {
        instrumentation.runOnMainSync(type)
        instrumentation.waitForIdleSync()
        instrumentation.runOnMainSync { view.sendText(END) }
        val file = File(folder, "typed")
        await("the typed text arrives") { file.exists() && file.readText().endsWith(END) }
        return file.readText().removeSuffix(END)
    }

    @Test
    fun composedTextArrivesOnce() {
        assertEquals("你", typed {
            keyboard.setComposingText("ni", 1)
            keyboard.setComposingText("n", 1)
            keyboard.commitText("你", 1)
            keyboard.finishComposingText()
        })
    }

    @Test
    fun textFinishedWithoutACommitArrivesOnce() {
        assertEquals("abcx", typed {
            keyboard.setComposingText("abc", 1)
            keyboard.finishComposingText()
            keyboard.finishComposingText()
            keyboard.setComposingText("x", 1)
            keyboard.finishComposingText()
        })
    }

    @Test
    fun hardwareKeysReachTheProgram() {
        assertEquals("aA\u0001", typed {
            for (meta in listOf(0, KeyEvent.META_SHIFT_ON, KeyEvent.META_CTRL_ON)) {
                view.onKeyDown(KeyEvent.KEYCODE_A, KeyEvent(0, 0, KeyEvent.ACTION_DOWN, KeyEvent.KEYCODE_A, 0, meta))
            }
        })
    }

    @Test
    fun androidJoinsAnAccentWithTheNextCharacter() {
        val keys = HardwareKeys()
        val acute = 0xB4 or KeyCharacterMap.COMBINING_ACCENT
        assertEquals(KeyAction.AccentHeld, keys.press(0) { acute })
        assertEquals(KeyAction.Text("é"), keys.press(0) { 'e'.code })
        keys.press(0) { acute }
        assertEquals(KeyAction.Text("´"), keys.press(0) { ' '.code })
    }
}
