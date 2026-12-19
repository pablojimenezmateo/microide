package dev.pjimenez.microide

import java.io.File
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test

class ScreensUseThePaletteTest {
    private val screens = File("src/main/kotlin/dev/pjimenez/microide/ui").listFiles { file -> file.extension == "kt" }.orEmpty()

    private val colourLiterals = listOf(
        Regex("""\bColor\s*\("""),
        Regex("""\bColor\.[A-Z]"""),
        Regex("""\b0x[0-9A-Fa-f]{8}\b"""),
        Regex("""\bcolorScheme\b"""),
        Regex("""\bandroidx\.compose\.material3\.(Button|OutlinedButton|FilledTonalButton|ElevatedButton|TextButton|Switch|Checkbox|RadioButton|OutlinedTextField|TextField)\b"""),
    )

    @Test
    fun theScreensAreFound() {
        assertTrue("the ui sources are where this test looks", screens.size >= 5)
    }

    @Test
    fun noScreenNamesAColourOrAStockControl() {
        val found = screens.flatMap { file ->
            file.readLines().withIndex().filter { (_, line) -> colourLiterals.any { it.containsMatchIn(line) } }
                .map { (at, line) -> "${file.name}:${at + 1}: ${line.trim()}" }
        }
        assertEquals("screens take colours from LocalPalette and controls from ui/theme", emptyList<String>(), found)
    }
}
