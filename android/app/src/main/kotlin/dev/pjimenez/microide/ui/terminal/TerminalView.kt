package dev.pjimenez.microide.ui.terminal

import android.annotation.SuppressLint
import android.content.Context
import android.graphics.Canvas
import android.graphics.Typeface
import android.os.MessageQueue
import android.os.ParcelFileDescriptor
import android.text.InputType
import android.util.TypedValue
import android.view.GestureDetector
import android.view.HapticFeedbackConstants
import android.view.KeyEvent
import android.view.MotionEvent
import android.view.ScaleGestureDetector
import android.view.View
import android.view.WindowInsets
import android.view.inputmethod.EditorInfo
import android.view.inputmethod.InputConnection
import dev.pjimenez.microide.bridge.TerminalFrame
import dev.pjimenez.microide.bridge.TerminalNative
import java.nio.ByteOrder
import kotlin.math.floor
import kotlin.math.max

const val TERMINAL_DESCRIPTION = "Terminal"

@SuppressLint("ViewConstructor")
class TerminalView(
    context: Context,
    val terminal: RetainedTerminal,
    typeface: Typeface,
    private val onLink: (String) -> Unit,
    private val onState: (TerminalKeyState) -> Unit,
    private val onBell: () -> Unit,
) : View(context), TerminalTyping {
    private val painter = TerminalPainter(typeface)
    private val hardwareKeys = HardwareKeys()
    private val minTextSize = sp(8f)
    private val maxTextSize = sp(32f)
    private val handle = terminal.handle
    private var rows = 0
    private var columns = 0
    private var keyState = TerminalKeyState()
    private var scrollRemainder = 0f
    private var tapped = false
    private var composing = ""
    private var palette: IntArray? = null
    private val wake: ParcelFileDescriptor = ParcelFileDescriptor.fromFd(TerminalNative.wakeFd(handle))
    private val wakeListener = MessageQueue.OnFileDescriptorEventListener { _, _ ->
        pullFrame()
        MessageQueue.OnFileDescriptorEventListener.EVENT_INPUT
    }

    init {
        terminal.hold()
        contentDescription = TERMINAL_DESCRIPTION
        isFocusable = true
        isFocusableInTouchMode = true
        if (terminal.textSize == 0f) {
            terminal.textSize = sp(13f)
        }
        applyTextSize()
    }

    fun setColors(argb: IntArray) {
        if (argb === palette) {
            return
        }
        palette = argb
        TerminalNative.setPalette(handle, argb)
        pullFrame()
    }

    fun release() {
        context.mainLooper.queue.removeOnFileDescriptorEventListener(wake.fileDescriptor)
        wake.close()
        terminal.letGo()
    }

    override fun sendKey(keycode: Int, times: Int) {
        repeat(times) { TerminalNative.key(handle, keycode, 0, 0, 0) }
        pullFrame()
    }

    override fun sendText(value: String) {
        TerminalNative.commitText(handle, value)
        pullFrame()
    }

    override fun showComposing(value: String) {
        composing = value
        showNotYetTyped()
    }

    private fun showNotYetTyped() {
        val notYetTyped = composing + hardwareKeys.heldAccent
        if (!painter.show(notYetTyped)) {
            return
        }
        if (notYetTyped.isNotEmpty()) {
            TerminalNative.followOutput(handle)
            pullFrame()
        }
        invalidate()
    }

    fun paste(value: String) {
        TerminalNative.paste(handle, value)
        pullFrame()
    }

    fun repeatKey() {
        TerminalNative.repeatKey(handle)
        pullFrame()
    }

    fun tapModifier(modifier: Int) {
        TerminalNative.tapModifier(handle, modifier)
        pullFrame()
    }

    fun takeSelection(): String {
        val selected = TerminalNative.selectionText(handle)
        TerminalNative.clearSelection(handle)
        pullFrame()
        return selected
    }

    fun showKeyboard() {
        requestFocus()
        windowInsetsController?.show(WindowInsets.Type.ime())
    }

    fun hideKeyboard() {
        windowInsetsController?.hide(WindowInsets.Type.ime())
    }

    override fun onAttachedToWindow() {
        super.onAttachedToWindow()
        listenOnceThereAreRows()
        pullFrame()
    }

    private fun listenOnceThereAreRows() {
        if (rows == 0 || !isAttachedToWindow) {
            return
        }
        context.mainLooper.queue.addOnFileDescriptorEventListener(
            wake.fileDescriptor,
            MessageQueue.OnFileDescriptorEventListener.EVENT_INPUT,
            wakeListener,
        )
    }

    override fun onDetachedFromWindow() {
        context.mainLooper.queue.removeOnFileDescriptorEventListener(wake.fileDescriptor)
        super.onDetachedFromWindow()
    }

    override fun onSizeChanged(w: Int, h: Int, oldw: Int, oldh: Int) {
        super.onSizeChanged(w, h, oldw, oldh)
        layoutGrid()
    }

    private fun sp(value: Float): Float = TypedValue.applyDimension(TypedValue.COMPLEX_UNIT_SP, value, resources.displayMetrics)

    private fun applyTextSize() = painter.setTextSize(terminal.textSize)

    private fun layoutGrid() {
        if (width == 0 || height == 0) {
            return
        }
        val newRows = max(1, floor(height / painter.lineHeight).toInt())
        val newColumns = max(1, floor(width / painter.cellWidth).toInt())
        if (newRows != rows || newColumns != columns) {
            val hadNoRows = rows == 0
            rows = newRows
            columns = newColumns
            if (hadNoRows) {
                listenOnceThereAreRows()
            }
            TerminalNative.resize(handle, rows, columns)
            painter.bind(
                TerminalNative.ops(handle).order(ByteOrder.nativeOrder()).asIntBuffer(),
                TerminalNative.text(handle).order(ByteOrder.nativeOrder()).asCharBuffer(),
                rows,
            )
        }
        TerminalNative.repaint(handle)
        painter.place(width)
        pullFrame()
    }

    private fun pullFrame() {
        if (rows == 0 || !TerminalNative.frame(handle)) {
            return
        }
        applyFrame()
        invalidate()
    }

    private fun applyFrame() {
        val header = painter.record(width)
        val armed = header[TerminalFrame.ARMED]
        val locked = header[TerminalFrame.LOCKED]
        val selecting = header[TerminalFrame.SELECTING] != 0
        if (header[TerminalFrame.BELL] != 0) {
            onBell()
        }
        if (armed != keyState.armed || locked != keyState.locked || selecting != keyState.selecting) {
            keyState = TerminalKeyState(armed, locked, selecting)
            onState(keyState)
        }
    }

    override fun onDraw(canvas: Canvas) = painter.draw(canvas, width, height)

    private fun rowAt(y: Float): Int = (y / painter.lineHeight).toInt().coerceIn(0, max(rows - 1, 0))

    private fun columnAt(x: Float): Int = (x / painter.cellWidth).toInt().coerceIn(0, max(columns - 1, 0))

    private val gestures = GestureDetector(
        context,
        object : GestureDetector.SimpleOnGestureListener() {
            override fun onDown(e: MotionEvent): Boolean = true

            override fun onSingleTapUp(e: MotionEvent): Boolean {
                if (keyState.selecting) {
                    TerminalNative.clearSelection(handle)
                    pullFrame()
                    return true
                }
                val link = TerminalNative.linkAt(handle, rowAt(e.y), columnAt(e.x))
                if (link.isNotEmpty()) {
                    onLink(link)
                } else {
                    tapped = true
                }
                return true
            }

            override fun onLongPress(e: MotionEvent) {
                if (TerminalNative.selectWord(handle, rowAt(e.y), columnAt(e.x))) {
                    performHapticFeedback(HapticFeedbackConstants.LONG_PRESS)
                    pullFrame()
                }
            }

            override fun onScroll(e1: MotionEvent?, e2: MotionEvent, distanceX: Float, distanceY: Float): Boolean {
                if (keyState.selecting) {
                    TerminalNative.extendSelection(handle, rowAt(e2.y), columnAt(e2.x))
                    pullFrame()
                    return true
                }
                scrollRemainder -= distanceY
                val whole = (scrollRemainder / painter.lineHeight).toInt()
                if (whole != 0) {
                    scrollRemainder -= whole * painter.lineHeight
                    TerminalNative.scroll(handle, whole)
                    pullFrame()
                }
                return true
            }
        },
    ).apply { setIsLongpressEnabled(true) }

    private val pinch = ScaleGestureDetector(
        context,
        object : ScaleGestureDetector.SimpleOnScaleGestureListener() {
            override fun onScale(detector: ScaleGestureDetector): Boolean {
                val next = (terminal.textSize * detector.scaleFactor).coerceIn(minTextSize, maxTextSize)
                if (next != terminal.textSize) {
                    terminal.textSize = next
                    applyTextSize()
                    layoutGrid()
                }
                return true
            }
        },
    )

    override fun onTouchEvent(event: MotionEvent): Boolean {
        pinch.onTouchEvent(event)
        if (pinch.isInProgress) {
            return true
        }
        if (keyState.selecting && event.actionMasked == MotionEvent.ACTION_MOVE) {
            TerminalNative.extendSelection(handle, rowAt(event.y), columnAt(event.x))
            pullFrame()
        }
        val handled = gestures.onTouchEvent(event)
        if (tapped) {
            tapped = false
            performClick()
        }
        return handled || super.onTouchEvent(event)
    }

    override fun performClick(): Boolean {
        super.performClick()
        showKeyboard()
        return true
    }

    override fun onCheckIsTextEditor(): Boolean = true

    override fun onCreateInputConnection(outAttrs: EditorInfo): InputConnection {
        outAttrs.inputType = InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_VARIATION_VISIBLE_PASSWORD or
            InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS
        outAttrs.imeOptions = EditorInfo.IME_FLAG_NO_EXTRACT_UI or EditorInfo.IME_FLAG_NO_FULLSCREEN or
            EditorInfo.IME_ACTION_NONE
        return TerminalInputConnection(this)
    }

    override fun onKeyDown(keyCode: Int, event: KeyEvent): Boolean {
        if (KeyEvent.isModifierKey(keyCode)) {
            return super.onKeyDown(keyCode, event)
        }
        val action = hardwareKeys.press(withHeldShift(event.metaState, keyState), event::getUnicodeChar)
        showNotYetTyped()
        when (action) {
            KeyAction.AccentHeld -> Unit
            is KeyAction.Text -> sendText(action.text)
            is KeyAction.Press -> {
                if (action.typedBefore.isNotEmpty()) {
                    sendText(action.typedBefore)
                }
                if (!TerminalNative.key(handle, keyCode, action.metaState, action.character, action.base)) {
                    return super.onKeyDown(keyCode, event)
                }
                pullFrame()
            }
        }
        return true
    }
}
