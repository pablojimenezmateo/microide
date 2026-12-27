package dev.pjimenez.microide

import androidx.compose.ui.graphics.Color
import dev.pjimenez.microide.bridge.NoteRun
import dev.pjimenez.microide.ui.annotated
import dev.pjimenez.microide.ui.theme.darkPalette
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test

class CodeInANoteIsToldApartByItsFillTest {
    private val text = listOf(listOf(NoteRun("run "), NoteRun("make test", code = true), NoteRun(" first"))).annotated(darkPalette)

    @Test
    fun anInlineCodeRunSitsOnTheRaisedSurface() {
        val filled = text.spanStyles.filter { it.item.background != Color.Unspecified }
        assertEquals(listOf("make test"), filled.map { text.text.substring(it.start, it.end) })
        assertEquals(darkPalette.surfaceRaised, filled.single().item.background)
    }

    @Test
    fun noRunBringsAFontOfItsOwn() {
        assertTrue(text.spanStyles.all { it.item.fontFamily == null })
    }
}
