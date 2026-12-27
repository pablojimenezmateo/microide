package dev.pjimenez.microide

import androidx.compose.material3.Typography
import androidx.compose.ui.text.TextStyle
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.unit.sp
import dev.pjimenez.microide.ui.theme.asTypography
import dev.pjimenez.microide.ui.theme.typeScale
import java.io.File
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test

class ScreensUseTheTypeScaleTest {
    private val sources = File("src/main/kotlin/dev/pjimenez/microide")
    private val theme = File(sources, "ui/theme")
    private val outsideTheTheme = sources.walkTopDown().filter { it.extension == "kt" && !it.startsWith(theme) }.toList()

    private val ownTypeChoices = listOf(
        Regex("""\bMaterialTheme\s*\.\s*typography\b"""),
        Regex("""\.sp\b"""),
        Regex("""\bTextStyle\s*\("""),
        Regex("""\bFontFamily\b"""),
        Regex("""\bfontFamily\s*="""),
    )

    @Test
    fun theSourcesAreFound() {
        assertTrue("the app's sources are where this test looks", outsideTheTheme.size >= 20 && theme.isDirectory)
    }

    @Test
    fun noScreenPicksAStockStyleOrASizeOfItsOwn() {
        val found = outsideTheTheme.flatMap { file ->
            file.readLines().withIndex().filter { (_, line) -> ownTypeChoices.any { it.containsMatchIn(line) } }
                .map { (at, line) -> "${file.relativeTo(sources)}:${at + 1}: ${line.trim()}" }
        }
        assertEquals("text takes one of the five roles of ui/theme/Type.kt (Type.Body and the others) and names no font of its own", emptyList<String>(), found)
    }

    @Test
    fun theScaleIsFiveSizesInOneFontAndOneWeight() {
        val scale = typeScale(FontFamily.Monospace)
        assertEquals(
            listOf(24.sp to 32.sp, 20.sp to 28.sp, 16.sp to 24.sp, 14.sp to 20.sp, 12.sp to 16.sp),
            scale.roles.map { it.fontSize to it.lineHeight },
        )
        assertEquals(1, scale.roles.map { it.fontFamily to it.fontWeight }.distinct().size)
    }

    @Test
    fun everyStockSlotIsOneOfTheFiveRoles() {
        val scale = typeScale(FontFamily.Monospace)
        val typography = scale.asTypography()
        val slots = Typography::class.java.declaredMethods
            .filter { it.returnType == TextStyle::class.java && it.parameterCount == 0 && it.name.startsWith("get") }
            .map { it.name to it.invoke(typography) as TextStyle }
        assertTrue("Material's slots are found", slots.size >= 15)
        assertEquals("no stock piece brings a sixth style", emptyList<String>(), slots.filter { (_, style) -> style !in scale.roles }.map { it.first })
    }
}
