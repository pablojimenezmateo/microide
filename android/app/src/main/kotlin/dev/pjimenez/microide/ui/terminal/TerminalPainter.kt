package dev.pjimenez.microide.ui.terminal

import android.graphics.Canvas
import android.graphics.Paint
import android.graphics.RenderNode
import android.graphics.Typeface
import dev.pjimenez.microide.bridge.TerminalFrame
import java.nio.CharBuffer
import java.nio.IntBuffer
import kotlin.math.ceil
import kotlin.math.max
import kotlin.math.roundToInt

internal class TerminalPainter(typeface: Typeface) {
    private val faces = Array(4) { face ->
        Paint(Paint.ANTI_ALIAS_FLAG or Paint.SUBPIXEL_TEXT_FLAG).apply {
            this.typeface = typeface
            isFakeBoldText = face and 1 != 0
            textSkewX = if (face and 2 != 0) -0.25f else 0f
        }
    }
    private val fill = Paint()
    private val wave = Paint(Paint.ANTI_ALIAS_FLAG).apply { style = Paint.Style.STROKE }
    var cellWidth = 1f
        private set
    var lineHeight = 1f
        private set
    private var baseline = 0f
    private var ops: IntBuffer = IntBuffer.allocate(0)
    private var text: CharBuffer = CharBuffer.allocate(0)
    private var glyphs = CharArray(64)
    private var rowNodes: Array<RenderNode> = emptyArray()
    private val cursor = IntArray(TerminalFrame.HEADER_INTS)
    private var background = 0
    private var notYetTyped = ""

    fun show(notYetTyped: String): Boolean {
        if (notYetTyped == this.notYetTyped) {
            return false
        }
        this.notYetTyped = notYetTyped
        return true
    }

    fun setTextSize(size: Float) {
        for (paint in faces) {
            paint.textSize = size
        }
        val metrics = faces[0].fontMetrics
        cellWidth = faces[0].measureText("M")
        lineHeight = ceil(metrics.descent - metrics.ascent + metrics.leading)
        baseline = -metrics.ascent
    }

    fun bind(ops: IntBuffer, text: CharBuffer, rows: Int) {
        this.ops = ops
        this.text = text
        rowNodes = Array(rows) { RenderNode("terminal row $it") }
    }

    fun place(width: Int) {
        val rowHeight = ceil(lineHeight).toInt()
        for ((row, node) in rowNodes.withIndex()) {
            val top = (row * lineHeight).roundToInt()
            node.setPosition(0, top, width, top + rowHeight)
        }
    }

    fun record(width: Int): IntArray {
        for (index in 0 until TerminalFrame.HEADER_INTS) {
            cursor[index] = ops.get(index)
        }
        background = cursor[TerminalFrame.BACKGROUND]
        var at = TerminalFrame.HEADER_INTS
        repeat(ops.get(TerminalFrame.DAMAGED_ROWS)) {
            at = recordRow(at, width)
        }
        return cursor
    }

    private fun recordRow(start: Int, width: Int): Int {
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

    fun draw(canvas: Canvas, width: Int, height: Int) {
        fill.color = background
        canvas.drawRect(0f, 0f, width.toFloat(), height.toFloat(), fill)
        if (!canvas.isHardwareAccelerated) {
            return
        }
        for (node in rowNodes) {
            canvas.drawRenderNode(node)
        }
        drawCursor(canvas)
        drawNotYetTyped(canvas, width)
    }

    private fun drawNotYetTyped(canvas: Canvas, width: Int) {
        if (notYetTyped.isEmpty()) {
            return
        }
        val paint = faces[0]
        val wide = paint.measureText(notYetTyped)
        val left = (cursor[TerminalFrame.CURSOR_COLUMN] * cellWidth).coerceAtMost(max(0f, width - wide))
        val top = (cursor[TerminalFrame.CURSOR_ROW] * lineHeight).roundToInt().toFloat()
        val thickness = max(1f, (lineHeight / 14f).roundToInt().toFloat())
        fill.color = background
        canvas.drawRect(left, top, left + wide, top + lineHeight, fill)
        paint.color = cursor[TerminalFrame.CURSOR_COLOR]
        canvas.drawText(notYetTyped, left, top + baseline, paint)
        fill.color = cursor[TerminalFrame.CURSOR_COLOR]
        canvas.drawRect(left, top + lineHeight - thickness, left + wide, top + lineHeight, fill)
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
}
