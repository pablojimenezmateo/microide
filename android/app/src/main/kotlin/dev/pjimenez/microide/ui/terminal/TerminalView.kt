package dev.pjimenez.microide.ui.terminal

import android.annotation.SuppressLint
import android.content.Context
import android.graphics.Canvas
import android.graphics.Paint
import android.graphics.RenderNode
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
import android.view.inputmethod.BaseInputConnection
import android.view.inputmethod.EditorInfo
import android.view.inputmethod.InputConnection
import dev.pjimenez.microide.bridge.TerminalFrame
import dev.pjimenez.microide.bridge.TerminalNative
import java.nio.ByteOrder
import java.nio.CharBuffer
import java.nio.IntBuffer
import kotlin.math.ceil
import kotlin.math.floor
import kotlin.math.max
import kotlin.math.roundToInt

@SuppressLint("ViewConstructor")
class TerminalView(
    context: Context,
    val terminal: RetainedTerminal,
    typeface: Typeface,
    private val onLink: (String) -> Unit,
    private val onState: (TerminalKeyState) -> Unit,
) : View(context) {
    private val faces = Array(4) { face ->
        Paint(Paint.ANTI_ALIAS_FLAG or Paint.SUBPIXEL_TEXT_FLAG).apply {
            this.typeface = typeface
            isFakeBoldText = face and 1 != 0
            textSkewX = if (face and 2 != 0) -0.25f else 0f
        }
    }
    private val fill = Paint()
    private val wave = Paint(Paint.ANTI_ALIAS_FLAG).apply { style = Paint.Style.STROKE }
    private val minTextSize = sp(8f)
    private val maxTextSize = sp(32f)
    private val handle = terminal.handle
    private var cellWidth = 1f
    private var lineHeight = 1f
    private var baseline = 0f
    private var rows = 0
    private var columns = 0
    private var ops: IntBuffer = IntBuffer.allocate(0)
    private var text: CharBuffer = CharBuffer.allocate(0)
    private var glyphs = CharArray(64)
    private var rowNodes: Array<RenderNode> = emptyArray()
    private val cursor = IntArray(TerminalFrame.HEADER_INTS)
    private var background = 0
    private var keyState = TerminalKeyState()
    private var scrollRemainder = 0f
    private var tapped = false
    private var palette: IntArray? = null
    private val wake: ParcelFileDescriptor = ParcelFileDescriptor.fromFd(TerminalNative.wakeFd(handle))
    private val wakeListener = MessageQueue.OnFileDescriptorEventListener { _, _ ->
        pullFrame()
        MessageQueue.OnFileDescriptorEventListener.EVENT_INPUT
    }

    init {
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
    }

    fun sendKey(keycode: Int) {
        TerminalNative.key(handle, keycode, 0, 0, 0)
        pullFrame()
    }

    fun sendText(value: String) {
        TerminalNative.commitText(handle, value)
        pullFrame()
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
        context.mainLooper.queue.addOnFileDescriptorEventListener(
            wake.fileDescriptor,
            MessageQueue.OnFileDescriptorEventListener.EVENT_INPUT,
            wakeListener,
        )
        pullFrame()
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

    private fun applyTextSize() {
        for (paint in faces) {
            paint.textSize = terminal.textSize
        }
        val metrics = faces[0].fontMetrics
        cellWidth = faces[0].measureText("M")
        lineHeight = ceil(metrics.descent - metrics.ascent + metrics.leading)
        baseline = -metrics.ascent
    }

    private fun layoutGrid() {
        if (width == 0 || height == 0) {
            return
        }
        val newRows = max(1, floor(height / lineHeight).toInt())
        val newColumns = max(1, floor(width / cellWidth).toInt())
        if (newRows != rows || newColumns != columns) {
            rows = newRows
            columns = newColumns
            TerminalNative.resize(handle, rows, columns)
            ops = TerminalNative.ops(handle).order(ByteOrder.nativeOrder()).asIntBuffer()
            text = TerminalNative.text(handle).order(ByteOrder.nativeOrder()).asCharBuffer()
            rowNodes = Array(rows) { RenderNode("terminal row $it") }
        }
        TerminalNative.repaint(handle)
        val rowHeight = ceil(lineHeight).toInt()
        for ((row, node) in rowNodes.withIndex()) {
            val top = (row * lineHeight).roundToInt()
            node.setPosition(0, top, width, top + rowHeight)
        }
        pullFrame()
    }

    private fun pullFrame() {
        if (!TerminalNative.frame(handle) || rows == 0) {
            return
        }
        applyFrame()
        invalidate()
    }

    private fun applyFrame() {
        for (index in 0 until TerminalFrame.HEADER_INTS) {
            cursor[index] = ops.get(index)
        }
        background = cursor[TerminalFrame.BACKGROUND]
        val armed = cursor[TerminalFrame.ARMED]
        val locked = cursor[TerminalFrame.LOCKED]
        val selecting = cursor[TerminalFrame.SELECTING] != 0
        if (armed != keyState.armed || locked != keyState.locked || selecting != keyState.selecting) {
            keyState = TerminalKeyState(armed, locked, selecting)
            onState(keyState)
        }
        var at = TerminalFrame.HEADER_INTS
        repeat(ops.get(TerminalFrame.DAMAGED_ROWS)) {
            at = recordRow(at)
        }
    }

    private fun recordRow(start: Int): Int {
        val row = ops.get(start)
        val fills = ops.get(start + 1)
        val glyphCount = ops.get(start + 2)
        val decorations = ops.get(start + 3)
        var at = start + TerminalFrame.ROW_HEADER_INTS
        val node = rowNodes[row]
        val canvas = node.beginRecording(width, ceil(lineHeight).toInt())
        try {
            canvas.drawColor(background)
            repeat(fills) {
                fill.color = ops.get(at + 2)
                canvas.drawRect(ops.get(at) * cellWidth, 0f, ops.get(at + 1) * cellWidth, lineHeight, fill)
                at += TerminalFrame.FILL_INTS
            }
            repeat(glyphCount) {
                drawGlyph(canvas, ops.get(at) * cellWidth, baseline, ops.get(at + 1), ops.get(at + 2), ops.get(at + 3), ops.get(at + 4))
                at += TerminalFrame.GLYPH_INTS
            }
            repeat(decorations) {
                drawDecoration(canvas, at)
                at += TerminalFrame.DECORATION_INTS
            }
        } finally {
            node.endRecording()
        }
        return at
    }

    private fun drawGlyph(canvas: Canvas, x: Float, y: Float, color: Int, face: Int, offset: Int, length: Int) {
        if (length <= 0) {
            return
        }
        if (glyphs.size < length) {
            glyphs = CharArray(length * 2)
        }
        text.position(offset)
        text.get(glyphs, 0, length)
        val paint = faces[face and 3]
        paint.color = color
        canvas.drawText(glyphs, 0, length, x, y, paint)
    }

    private fun drawDecoration(canvas: Canvas, at: Int) {
        val left = ops.get(at) * cellWidth
        val right = ops.get(at + 1) * cellWidth
        val bits = ops.get(at + 2)
        val variant = ops.get(at + 3)
        val thickness = max(1f, (lineHeight / 14f).roundToInt().toFloat())
        val underlineTop = lineHeight - thickness - 1f
        if (bits and TerminalFrame.STRIKETHROUGH != 0) {
            fill.color = ops.get(at + 4)
            val top = (lineHeight * 0.45f).roundToInt().toFloat()
            canvas.drawRect(left, top, right, top + thickness, fill)
        }
        fill.color = ops.get(at + 5)
        if (bits and TerminalFrame.DOUBLE_UNDERLINE != 0) {
            val upper = lineHeight - thickness * 3f - 1f
            canvas.drawRect(left, upper, right, upper + thickness, fill)
            canvas.drawRect(left, underlineTop, right, underlineTop + thickness, fill)
        }
        if (bits and TerminalFrame.UNDERLINE == 0) {
            return
        }
        when (variant) {
            TerminalFrame.VARIANT_CURLY -> {
                val amplitude = thickness * 1.5f
                val half = max(2f, thickness * 2f)
                val top = underlineTop - amplitude + thickness + thickness / 2f
                wave.color = fill.color
                wave.strokeWidth = thickness
                var x = left
                var up = true
                while (x < right) {
                    val next = minOf(x + half, right)
                    canvas.drawLine(x, if (up) top + amplitude else top, next, if (up) top else top + amplitude, wave)
                    x += half
                    up = !up
                }
            }
            TerminalFrame.VARIANT_DOTTED, TerminalFrame.VARIANT_DASHED -> {
                val dotted = variant == TerminalFrame.VARIANT_DOTTED
                val mark = if (dotted) thickness else max(3f, cellWidth * 0.5f)
                val pitch = if (dotted) thickness * 2f else mark + max(2f, cellWidth * 0.25f)
                var x = left
                while (x < right) {
                    canvas.drawRect(x, underlineTop, minOf(x + mark, right), underlineTop + thickness, fill)
                    x += pitch
                }
            }
            else -> canvas.drawRect(left, underlineTop, right, underlineTop + thickness, fill)
        }
    }

    override fun onDraw(canvas: Canvas) {
        fill.color = background
        canvas.drawRect(0f, 0f, width.toFloat(), height.toFloat(), fill)
        if (!canvas.isHardwareAccelerated) {
            return
        }
        for (node in rowNodes) {
            canvas.drawRenderNode(node)
        }
        drawCursor(canvas)
    }

    private fun drawCursor(canvas: Canvas) {
        if (cursor[TerminalFrame.CURSOR_SHOWN] == 0) {
            return
        }
        val left = cursor[TerminalFrame.CURSOR_COLUMN] * cellWidth
        val top = (cursor[TerminalFrame.CURSOR_ROW] * lineHeight).roundToInt().toFloat()
        val thickness = max(2f, (lineHeight / 10f).roundToInt().toFloat())
        fill.color = cursor[TerminalFrame.CURSOR_COLOR]
        when (cursor[TerminalFrame.CURSOR_SHAPE]) {
            TerminalFrame.SHAPE_UNDERLINE -> canvas.drawRect(left, top + lineHeight - thickness, left + cellWidth, top + lineHeight, fill)
            TerminalFrame.SHAPE_BAR -> canvas.drawRect(left, top, left + thickness, top + lineHeight, fill)
            else -> {
                canvas.drawRect(left, top, left + cellWidth, top + lineHeight, fill)
                drawGlyph(
                    canvas,
                    left,
                    top + baseline,
                    cursor[TerminalFrame.CURSOR_GLYPH_COLOR],
                    cursor[TerminalFrame.CURSOR_GLYPH_FACE],
                    cursor[TerminalFrame.CURSOR_GLYPH_OFFSET],
                    cursor[TerminalFrame.CURSOR_GLYPH_LENGTH],
                )
            }
        }
    }

    private fun rowAt(y: Float): Int = (y / lineHeight).toInt().coerceIn(0, max(rows - 1, 0))

    private fun columnAt(x: Float): Int = (x / cellWidth).toInt().coerceIn(0, max(columns - 1, 0))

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
                val whole = (scrollRemainder / lineHeight).toInt()
                if (whole != 0) {
                    scrollRemainder -= whole * lineHeight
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
        return object : BaseInputConnection(this, false) {
            override fun commitText(text: CharSequence, newCursorPosition: Int): Boolean {
                sendText(text.toString())
                return true
            }

            override fun deleteSurroundingText(beforeLength: Int, afterLength: Int): Boolean {
                repeat(beforeLength) { TerminalNative.key(handle, KeyEvent.KEYCODE_DEL, 0, 0, 0) }
                repeat(afterLength) { TerminalNative.key(handle, KeyEvent.KEYCODE_FORWARD_DEL, 0, 0, 0) }
                pullFrame()
                return true
            }
        }
    }

    override fun onKeyDown(keyCode: Int, event: KeyEvent): Boolean {
        val plainMeta = event.metaState and (KeyEvent.META_CTRL_MASK or KeyEvent.META_ALT_MASK or KeyEvent.META_META_MASK).inv()
        if (TerminalNative.key(handle, keyCode, event.metaState, event.getUnicodeChar(plainMeta), event.getUnicodeChar(0))) {
            pullFrame()
            return true
        }
        return super.onKeyDown(keyCode, event)
    }
}
