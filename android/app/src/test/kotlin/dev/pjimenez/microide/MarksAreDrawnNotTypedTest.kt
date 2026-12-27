package dev.pjimenez.microide

import java.io.File
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test

class MarksAreDrawnNotTypedTest {
    private val marks = "\u25C6\u25D0\u25CF\u25CB\u25CC\u2713\u2715\u00D7\u25A0\u25B8\u25BE\u2304\u2303\u2039\u2191\u2193\u22EF\u21C5"
    private val ui = File("src/main/kotlin/dev/pjimenez/microide/ui")
    private val sources = ui.walkTopDown().filter { it.extension == "kt" }.toList()

    private fun typedMarks(line: String): List<Char> = line.filter { it in marks }.toList()

    @Test
    fun theSourcesAreFound() {
        assertTrue("the ui sources are where this test looks", sources.size >= 20)
    }

    @Test
    fun theRuleSeesATypedMarkAndLeavesTheEllipsisOfALabel() {
        assertEquals(18, marks.toSet().size)
        assertEquals(listOf('\u2713'), typedMarks("Text(\"\u2713 Done\")"))
        assertEquals(listOf('\u2191', '\u2193'), typedMarks("Key(\"\u2191\"); Key(\"\u2193\")"))
        assertEquals(emptyList<Char>(), typedMarks("TextAction(\"Delete\u2026\")"))
    }

    @Test
    fun noScreenTypesAMark() {
        val found = sources.flatMap { file ->
            file.readLines().withIndex().filter { (_, line) -> typedMarks(line).isNotEmpty() }
                .map { (at, line) -> "${file.relativeTo(ui)}:${at + 1}: ${line.trim()}" }
        }
        assertEquals("a mark is a drawn glyph, as the key row's are (a Canvas of GlyphSize), never a typed character", emptyList<String>(), found)
    }
}
