package dev.pjimenez.microide

import android.graphics.Bitmap
import android.graphics.Canvas
import android.graphics.Paint
import android.graphics.RenderNode
import android.graphics.Typeface
import android.os.SystemClock
import android.view.KeyCharacterMap
import android.view.KeyEvent
import android.view.View
import android.view.inputmethod.CorrectionInfo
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

private class DrawnWords : Canvas(Bitmap.createBitmap(1, 1, Bitmap.Config.ARGB_8888)) {
    val words = ArrayList<String>()

    override fun isHardwareAccelerated(): Boolean = true

    override fun drawRenderNode(renderNode: RenderNode) = Unit

    override fun drawText(text: String, x: Float, y: Float, paint: Paint) {
        words += text
    }
}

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
            view.terminal.end()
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
    fun aChosenSuggestionReplacesTheWordBeingComposed() {
        assertEquals("hello world", typed {
            for (word in listOf("h", "he", "hel")) {
                keyboard.setComposingText(word, 1)
            }
            keyboard.commitText("hello ", 1)
            keyboard.setComposingText("wrld", 1)
            keyboard.commitCorrection(CorrectionInfo(6, "wrld", "world"))
            keyboard.commitText("world", 1)
        })
    }

    @Test
    fun aWordMarkedAsComposedAgainIsTypedOnce() {
        assertEquals("the", typed {
            keyboard.setComposingText("teh", 1)
            keyboard.setComposingRegion(0, 3)
            keyboard.setComposingText("the", 1)
            keyboard.finishComposingText()
        })
    }

    @Test
    fun anEmptyRegionFinishesWhatWasComposed() {
        assertEquals("abcd", typed {
            keyboard.setComposingText("abc", 1)
            keyboard.setComposingRegion(3, 3)
            keyboard.setComposingText("d", 1)
            keyboard.finishComposingText()
        })
    }

    @Test
    fun aSentenceChosenPieceByPieceArrivesInOrder() {
        assertEquals("你好吗", typed {
            keyboard.setComposingText("ni'hao", 1)
            keyboard.commitText("你", 1)
            keyboard.setComposingText("hao", 1)
            keyboard.commitText("好", 1)
            keyboard.setComposingText("ma", 1)
            keyboard.setComposingText("吗", 1)
            keyboard.finishComposingText()
            keyboard.setComposingText("x", 1)
            keyboard.setComposingText("", 1)
            keyboard.finishComposingText()
        })
    }

    @Test
    fun deletingAroundTheCursorLeavesWhatIsComposed() {
        assertEquals("\u007f\u007f\u001b[3~你", typed {
            keyboard.setComposingText("ni", 1)
            keyboard.deleteSurroundingTextInCodePoints(2, 1)
            keyboard.commitText("你", 1)
        })
    }

    @Test
    fun aKeyOfTheKeyboardArrivesBetweenTheTextAroundIt() {
        assertEquals("a\rb\rc", typed {
            keyboard.commitText("a", 1)
            keyboard.sendKeyEvent(KeyEvent(KeyEvent.ACTION_DOWN, KeyEvent.KEYCODE_ENTER))
            keyboard.sendKeyEvent(KeyEvent(KeyEvent.ACTION_UP, KeyEvent.KEYCODE_ENTER))
            keyboard.commitText("b", 1)
            keyboard.performEditorAction(EditorInfo.IME_ACTION_UNSPECIFIED)
            keyboard.commitText("c", 1)
        })
    }

    @Test
    fun whatIsComposedIsDrawnUntilItIsTyped() {
        instrumentation.runOnMainSync {
            assertEquals(emptyList<String>(), notYetTypedAsDrawn())
            keyboard.setComposingText("ni", 1)
            assertTrue("the view asks to be drawn again", view.isDirty)
            assertEquals(listOf("ni"), notYetTypedAsDrawn())
            keyboard.setComposingText("nih", 1)
            assertEquals(listOf("nih"), notYetTypedAsDrawn())
            keyboard.commitText("你", 1)
            assertEquals(emptyList<String>(), notYetTypedAsDrawn())
        }
    }

    private fun notYetTypedAsDrawn(): List<String> = DrawnWords().also { view.draw(it) }.words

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
