package dev.pjimenez.microide.bridge

import java.nio.ByteBuffer

object TerminalNative {
    init {
        System.loadLibrary("microide_mobile")
    }

    const val MODIFIER_CTRL = 1
    const val MODIFIER_ALT = 2
    const val MODIFIER_SHIFT = 4

    @JvmStatic external fun openRecording(recording: String, shell: String, after: String, rows: Int, columns: Int, prefetchLines: Int): Long

    @JvmStatic external fun attach(link: Long, terminal: Long, rows: Int, columns: Int): Long

    @JvmStatic external fun start(link: Long, folder: String, command: String, rows: Int, columns: Int): Long

    @JvmStatic external fun end(handle: Long): Boolean

    @JvmStatic external fun close(handle: Long)

    @JvmStatic external fun wakeFd(handle: Long): Int

    @JvmStatic external fun setPalette(handle: Long, argb: IntArray)

    @JvmStatic external fun resize(handle: Long, rows: Int, columns: Int)

    @JvmStatic external fun repaint(handle: Long)

    @JvmStatic external fun scroll(handle: Long, rowsTowardOlder: Int)

    @JvmStatic external fun followOutput(handle: Long)

    @JvmStatic external fun frame(handle: Long): Boolean

    @JvmStatic external fun ops(handle: Long): ByteBuffer

    @JvmStatic external fun text(handle: Long): ByteBuffer

    @JvmStatic external fun key(handle: Long, keycode: Int, metaState: Int, unicode: Int, base: Int): Boolean

    @JvmStatic external fun commitText(handle: Long, text: String)

    @JvmStatic external fun paste(handle: Long, text: String)

    @JvmStatic external fun tapModifier(handle: Long, modifier: Int)

    @JvmStatic external fun repeatKey(handle: Long)

    @JvmStatic external fun selectWord(handle: Long, row: Int, column: Int): Boolean

    @JvmStatic external fun extendSelection(handle: Long, row: Int, column: Int)

    @JvmStatic external fun clearSelection(handle: Long)

    @JvmStatic external fun selectionText(handle: Long): String

    @JvmStatic external fun linkAt(handle: Long, row: Int, column: Int): String
}

object TerminalFrame {
    const val FLAGS = 0
    const val DAMAGED_ROWS = 1
    const val ROWS = 2
    const val COLUMNS = 3
    const val FIRST_ROW = 4
    const val LINE_COUNT = 5
    const val SCROLL_BACK = 6
    const val CURSOR_SHOWN = 7
    const val CURSOR_ROW = 8
    const val CURSOR_COLUMN = 9
    const val CURSOR_SHAPE = 10
    const val CURSOR_COLOR = 11
    const val CURSOR_GLYPH_COLOR = 12
    const val CURSOR_GLYPH_OFFSET = 13
    const val CURSOR_GLYPH_LENGTH = 14
    const val CURSOR_GLYPH_FACE = 15
    const val BACKGROUND = 16
    const val ARMED = 17
    const val LOCKED = 18
    const val SELECTING = 19
    const val BELL = 20
    const val HEADER_INTS = 21

    const val EVERY_ROW = 2
    const val ROW_HEADER_INTS = 4
    const val FILL_INTS = 3
    const val GLYPH_INTS = 5
    const val DECORATION_INTS = 6

    const val SHAPE_UNDERLINE = 1
    const val SHAPE_BAR = 2

    const val UNDERLINE = 1 shl 3
    const val DOUBLE_UNDERLINE = 1 shl 4
    const val STRIKETHROUGH = 1 shl 8

    const val VARIANT_CURLY = 1
    const val VARIANT_DOTTED = 2
    const val VARIANT_DASHED = 3
}
