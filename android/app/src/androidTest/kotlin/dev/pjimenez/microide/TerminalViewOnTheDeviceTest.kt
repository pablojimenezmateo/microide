package dev.pjimenez.microide

import android.graphics.RenderNode
import android.graphics.Typeface
import android.os.Debug
import android.os.ParcelFileDescriptor
import android.os.SystemClock
import android.system.Os
import android.system.OsConstants
import android.system.StructPollfd
import android.view.View
import android.widget.FrameLayout
import androidx.activity.ComponentActivity
import androidx.test.core.app.ActivityScenario
import androidx.test.ext.junit.runners.AndroidJUnit4
import androidx.test.platform.app.InstrumentationRegistry
import dev.pjimenez.microide.bridge.TerminalFrame
import dev.pjimenez.microide.bridge.TerminalNative
import dev.pjimenez.microide.ui.terminal.RECORDING_PREFETCH_LINES
import dev.pjimenez.microide.ui.terminal.RetainedTerminal
import dev.pjimenez.microide.ui.terminal.TerminalView
import dev.pjimenez.microide.ui.theme.darkTerminalColors
import dev.pjimenez.microide.ui.theme.lightTerminalColors
import java.io.File
import java.nio.ByteOrder
import org.junit.After
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Before
import org.junit.Test
import org.junit.runner.RunWith

@RunWith(AndroidJUnit4::class)
class TerminalViewOnTheDeviceTest {
    private val instrumentation = InstrumentationRegistry.getInstrumentation()
    private val context = instrumentation.targetContext
    private lateinit var recording: File
    private var view: TerminalView? = null

    @Before
    fun writeRecording() {
        val esc = "\u001b"
        val text = buildString {
            append("$esc[1;32mdev@build$esc[0m:$esc[34m~$esc[0m$ ls\r\n")
            append("wide: 你好世界 emoji 🚀 $esc[4:3mcurly$esc[0m $esc[9mstruck$esc[0m $esc[7minverse$esc[0m\r\n")
            for (n in 1..400) {
                append("$esc[2mline$esc[0m $esc[3${n % 8}mstep $n$esc[0m of 400\r\n")
            }
        }
        recording = File(context.cacheDir, "terminal-view-test.term").apply { writeText(text) }
    }

    @After
    fun closeTerminal() {
        instrumentation.runOnMainSync {
            view?.let {
                it.release()
                it.terminal.end()
            }
        }
        recording.delete()
    }

    private fun openAndWaitForLines(lines: Int): Long {
        val handle = TerminalNative.openRecording(recording.path, "/system/bin/sh", "exec cat", 24, 80, RECORDING_PREFETCH_LINES)
        assertTrue(handle != 0L)
        val ops = TerminalNative.ops(handle).order(ByteOrder.nativeOrder()).asIntBuffer()
        val deadline = SystemClock.uptimeMillis() + 10_000
        while (SystemClock.uptimeMillis() < deadline) {
            TerminalNative.frame(handle)
            if (ops.get(TerminalFrame.LINE_COUNT) >= lines) {
                return handle
            }
            SystemClock.sleep(20)
        }
        throw AssertionError("the recording did not reach $lines lines")
    }

    @Test
    fun aBellBurstOnTheTerminalIsOneBell() {
        val bells = File(context.cacheDir, "terminal-bell-test.term").apply { writeText("ding\u0007\u0007\u0007\r\nafter\r\n") }
        val handle = TerminalNative.openRecording(bells.path, "/system/bin/sh", "exec cat", 24, 80, RECORDING_PREFETCH_LINES)
        assertTrue(handle != 0L)
        var rung = 0
        var lines = 0
        instrumentation.runOnMainSync {
            view = TerminalView(context, RetainedTerminal(handle), Typeface.MONOSPACE, onLink = {}, onState = {}, onBell = { rung++ })
                .apply {
                    measure(
                        View.MeasureSpec.makeMeasureSpec(1080, View.MeasureSpec.EXACTLY),
                        View.MeasureSpec.makeMeasureSpec(1600, View.MeasureSpec.EXACTLY),
                    )
                    layout(0, 0, 1080, 1600)
                }
        }
        val ops = TerminalNative.ops(handle).order(ByteOrder.nativeOrder()).asIntBuffer()
        var step = 0
        val pull = {
            instrumentation.runOnMainSync {
                view?.setColors(if (step++ % 2 == 0) darkTerminalColors else lightTerminalColors)
                lines = ops.get(TerminalFrame.LINE_COUNT)
            }
        }
        val deadline = SystemClock.uptimeMillis() + 10_000
        while (lines < 2 && SystemClock.uptimeMillis() < deadline) {
            pull()
            SystemClock.sleep(20)
        }
        repeat(3) { pull() }
        bells.delete()
        assertTrue("the recording reached its second line", lines >= 2)
        assertEquals("bells rung for one burst of three", 1, rung)
    }

    private fun await(what: String, reached: () -> Boolean) {
        val deadline = SystemClock.uptimeMillis() + 10_000
        while (!reached()) {
            assertTrue(what, SystemClock.uptimeMillis() < deadline)
            SystemClock.sleep(20)
        }
    }

    private fun linesInTheLastFrame(handle: Long): Int {
        var lines = 0
        instrumentation.runOnMainSync {
            lines = TerminalNative.ops(handle).order(ByteOrder.nativeOrder()).asIntBuffer().get(TerminalFrame.LINE_COUNT)
        }
        return lines
    }

    @Test
    fun outputThatComesBeforeTheViewHasASizeIsShownOnceItHasOne() {
        val empty = File(context.cacheDir, "terminal-size-test.term").apply { writeText("") }
        val handle = TerminalNative.openRecording(empty.path, "/system/bin/sh", "exec cat", 24, 80, RECORDING_PREFETCH_LINES)
        assertTrue(handle != 0L)
        ActivityScenario.launch(ComponentActivity::class.java).use { activity ->
            activity.onActivity {
                val shown = TerminalView(it, RetainedTerminal(handle), Typeface.MONOSPACE, onLink = {}, onState = {}, onBell = {})
                view = shown
                it.setContentView(FrameLayout(it).apply { addView(shown, FrameLayout.LayoutParams(0, 0)) })
                shown.sendText("one\n")
            }
            val output = StructPollfd().apply {
                fd = ParcelFileDescriptor.fromFd(TerminalNative.wakeFd(handle)).fileDescriptor
                events = OsConstants.POLLIN.toShort()
            }
            assertEquals("the output waits", 1, Os.poll(arrayOf(output), 10_000))
            instrumentation.waitForIdleSync()
            assertEquals("no frame is taken by a view without a size", 0, linesInTheLastFrame(handle))

            activity.onActivity {
                view!!.layoutParams = FrameLayout.LayoutParams(FrameLayout.LayoutParams.MATCH_PARENT, FrameLayout.LayoutParams.MATCH_PARENT)
            }
            await("the first frame shows it") { linesInTheLastFrame(handle) >= 2 }
            val before = linesInTheLastFrame(handle)
            activity.onActivity { view!!.sendText("two\n") }
            await("and later output is shown as it comes") { linesInTheLastFrame(handle) > before }
            activity.onActivity { it.setContentView(View(it)) }
        }
        empty.delete()
    }

    @Test
    fun aTerminalEndedWhileItsViewShowsItIsClosedWhenTheViewIsReleased() {
        val handle = openAndWaitForLines(1)
        val closed = ArrayList<Long>()
        val terminal = RetainedTerminal(handle) {
            closed += it
            TerminalNative.close(it)
        }
        instrumentation.runOnMainSync {
            val shown = TerminalView(context, terminal, Typeface.MONOSPACE, onLink = {}, onState = {}, onBell = {})
            terminal.end()
            assertEquals("the view still reads the terminal", emptyList<Long>(), closed)
            shown.setColors(darkTerminalColors)
            shown.release()
            assertEquals(listOf(handle), closed)
        }
    }

    @Suppress("DEPRECATION")
    @Test
    fun drawingFramesAllocatesNothingOnTheJavaHeap() {
        val handle = openAndWaitForLines(400)
        var counted = -1
        var guard = 0
        instrumentation.runOnMainSync {
            val terminal = TerminalView(context, RetainedTerminal(handle), Typeface.MONOSPACE, onLink = {}, onState = {}, onBell = {})
            view = terminal
            terminal.measure(
                View.MeasureSpec.makeMeasureSpec(1080, View.MeasureSpec.EXACTLY),
                View.MeasureSpec.makeMeasureSpec(1600, View.MeasureSpec.EXACTLY),
            )
            terminal.layout(0, 0, 1080, 1600)
            val target = RenderNode("probe").apply { setPosition(0, 0, 1080, 1600) }
            fun round(step: Int) {
                TerminalNative.scroll(handle, if (step % 2 == 0) 7 else -7)
                terminal.setColors(if (step % 2 == 0) darkTerminalColors else lightTerminalColors)
                val canvas = target.beginRecording()
                terminal.draw(canvas)
                target.endRecording()
            }
            repeat(4, ::round)

            Debug.startAllocCounting()
            Debug.resetThreadAllocCount()
            val probe = IntArray(4)
            guard = Debug.getThreadAllocCount()
            check(probe.size == 4)
            Debug.resetThreadAllocCount()
            repeat(50, ::round)
            counted = Debug.getThreadAllocCount()
            Debug.stopAllocCounting()
        }
        assertTrue("the allocation counter must see a deliberate allocation", guard > 0)
        assertEquals("objects allocated over 50 drawn frames", 0, counted)
    }
}
