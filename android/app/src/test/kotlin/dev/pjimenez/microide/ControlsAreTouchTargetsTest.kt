package dev.pjimenez.microide

import java.io.File
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test

class ControlsAreTouchTargetsTest {
    private val ui = File("src/main/kotlin/dev/pjimenez/microide/ui")
    private val controls = File(ui, "theme/Controls.kt").readText()
    private val sources = ui.walkTopDown().filter { it.extension == "kt" }.toList()
    private val tapped = Regex("""\.(clickable|toggleable|selectable)\s*\(""")
    private val tall = Regex("""\.heightIn\s*\(\s*min\s*=\s*TouchHeight\s*\)""")

    private fun functions(source: String): Map<String, String> {
        val starts = Regex("""(?m)^(?:private\s+|internal\s+)?fun\s+(?:<[^>]+>\s+)?(\w+)""").findAll(source).toList()
        return starts.mapIndexed { at, start ->
            start.groupValues[1] to source.substring(start.range.first, starts.getOrNull(at + 1)?.range?.first ?: source.length)
        }.toMap()
    }

    private fun shortTargets(source: String): List<String> =
        functions(source).filter { (_, body) -> tapped.containsMatchIn(body) && !tall.containsMatchIn(body) }.keys.toList()

    @Test
    fun theControlsAreFound() {
        val tappedControls = functions(controls).filter { (_, body) -> tapped.containsMatchIn(body) }.keys
        assertTrue("the tapped controls are where this test looks: $tappedControls", tappedControls.containsAll(listOf("PrimaryAction", "TextAction", "TextToggle", "PickOne", "ListRow")))
    }

    @Test
    fun theRuleSeesATargetWithoutTheMinimum() {
        val short = "fun Short() {\n    Box(Modifier.clickable(onClick = {}).padding(GapM))\n}\n"
        val tall = "fun Tall() {\n    Box(Modifier.heightIn(min = TouchHeight).toggleable(on, onValueChange = {}))\n}\n"
        assertEquals(listOf("Short"), shortTargets(short + tall))
    }

    @Test
    fun theSourcesAreFound() {
        assertTrue("the app's screens are where this test looks", sources.size >= 20)
    }

    @Test
    fun everythingTappedIsAtLeastATouchHigh() {
        val found = sources.flatMap { file -> shortTargets(file.readText()).map { "${file.relativeTo(ui)}: $it" } }
        assertEquals("what is tapped declares heightIn(min = TouchHeight), or is a control of ui/theme that does", emptyList<String>(), found)
    }
}
