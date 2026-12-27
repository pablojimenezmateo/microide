package dev.pjimenez.microide

import java.io.File
import org.junit.Assert.assertTrue
import org.junit.Test

class ScreensUseTheSizeTokensTest {
    private val rawSizesAllowed = 0

    private val sources = File("src/main/kotlin/dev/pjimenez/microide")
    private val theme = File(sources, "ui/theme")
    private val outsideTheTheme = sources.walkTopDown().filter { it.extension == "kt" && !it.startsWith(theme) }.toList()
    private val rawSize = Regex("""\d[\d_]*(\.\d+)?[fF]?\s*\.dp\b""")

    private fun rawSizes(): List<String> = outsideTheTheme.flatMap { file ->
        file.readLines().withIndex().flatMap { (at, line) ->
            rawSize.findAll(line).map { "${file.relativeTo(sources)}:${at + 1}: ${it.value}" }
        }
    }

    @Test
    fun theSourcesAreFound() {
        assertTrue("the app's sources are where this test looks", outsideTheTheme.size >= 20 && theme.isDirectory)
    }

    @Test
    fun theRuleSeesASizeWrittenAsANumber() {
        assertTrue(listOf("18.dp", "1.5.dp", "0.5f.dp", "4 .dp").all { rawSize.containsMatchIn("Modifier.size($it)") })
        assertTrue(listOf("GapL", "(line - MarkSize) / 2", "GapL * 2").none { rawSize.containsMatchIn("Modifier.size($it)") })
    }

    @Test
    fun rawSizesOutsideTheThemeOnlyGoDown() {
        val found = rawSizes()
        assertTrue(
            "${found.size} sizes are written as numbers outside ui/theme and $rawSizesAllowed are allowed: use a token of " +
                "ui/theme (TouchHeight, GapS, GapM, GapL, AccentBar, Hairline, MarkSize, GlyphSize, GlyphStroke) or an expression of them\n" +
                found.joinToString("\n"),
            found.size <= rawSizesAllowed,
        )
        assertTrue(
            "${found.size} sizes are left and the cap is $rawSizesAllowed: lower rawSizesAllowed to ${found.size}",
            found.size == rawSizesAllowed,
        )
    }
}
