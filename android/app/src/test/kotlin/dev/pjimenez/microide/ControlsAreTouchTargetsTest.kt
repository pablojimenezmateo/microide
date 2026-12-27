package dev.pjimenez.microide

import java.io.File
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test

class ControlsAreTouchTargetsTest {
    private val ui = File("src/main/kotlin/dev/pjimenez/microide/ui")
    private val controls = File(ui, "theme/Controls.kt").readText()
    private val sources = ui.walkTopDown().filter { it.extension == "kt" }.toList()
    private val tapped = Regex("""\.(clickable|combinedClickable|toggleable|selectable|pointerInput)\s*\(""")
    private val linked = Regex("""\bLinkAnnotation\.""")
    private val tall = Regex("""\.heightIn\s*\(\s*min\s*=\s*TouchHeight\s*\)""")
    private val tallAndWide = Regex("""\.sizeIn\s*\(\s*minWidth\s*=\s*TouchHeight\s*,\s*minHeight\s*=\s*TouchHeight\s*\)""")
    private val narrowByDesign = mapOf("terminal/KeyRow.kt: Modifier" to "the adjacent keys of a keyboard row")
    private val linksInText = setOf("NoteScreen.kt")

    private fun tappedIn(source: String): Map<String, String> = functionsOf(source).filter { (_, body) -> tapped.containsMatchIn(body) }

    private fun shortTargets(source: String): List<String> =
        tappedIn(source).filter { (_, body) -> !tall.containsMatchIn(body) && !tallAndWide.containsMatchIn(body) }.keys.toList()

    private fun narrowTargets(source: String): List<String> =
        tappedIn(source).filter { (_, body) -> !tallAndWide.containsMatchIn(body) }.keys.toList()

    private fun inEverySource(found: (String) -> List<String>): List<String> =
        sources.flatMap { file -> found(file.readText()).map { "${file.relativeTo(ui)}: $it" } }

    @Test
    fun theControlsAreFound() {
        assertTrue("the tapped controls are where this test looks: ${tappedIn(controls).keys}", tappedIn(controls).keys.containsAll(listOf("PrimaryAction", "TextAction", "TextToggle", "PickOne", "ListRow")))
    }

    @Test
    fun theKeyRowIsFound() {
        val keyRow = tappedIn(File(ui, "terminal/KeyRow.kt").readText()).keys
        assertEquals("the key row's keys take their presses in one place", setOf("Modifier"), keyRow)
    }

    @Test
    fun theRuleSeesATargetWithoutTheMinimum() {
        val short = "fun Short() {\n    Box(Modifier.clickable(onClick = {}).padding(GapM))\n}\n"
        val tall = "fun Tall() {\n    Box(Modifier.heightIn(min = TouchHeight).toggleable(on, onValueChange = {}))\n}\n"
        val pressed = "fun Pressed() {\n    Box(Modifier.pointerInput(Unit) { awaitEachGesture {} })\n}\n"
        val whole = "fun Whole() {\n    Box(Modifier.sizeIn(minWidth = TouchHeight, minHeight = TouchHeight).clickable(onClick = {}))\n}\n"
        assertEquals(listOf("Short", "Pressed"), shortTargets(short + tall + pressed + whole))
        assertEquals(listOf("Short", "Tall", "Pressed"), narrowTargets(short + tall + pressed + whole))
    }

    @Test
    fun theSourcesAreFound() {
        assertTrue("the app's screens are where this test looks", sources.size >= 20)
    }

    @Test
    fun everythingTappedIsAtLeastATouchHigh() {
        assertEquals("what is tapped declares the TouchHeight minimum, or is a control of ui/theme that does", emptyList<String>(), inEverySource(::shortTargets))
    }

    @Test
    fun everythingTappedIsAtLeastATouchWideButWhatIsNarrowByDesign() {
        assertEquals(
            "what is tapped declares sizeIn(minWidth = TouchHeight, minHeight = TouchHeight); what the guideline exempts is listed here with its reason",
            narrowByDesign.keys.toList(),
            inEverySource(::narrowTargets),
        )
    }

    @Test
    fun aLinkInsideTextIsOnlyANotesOwn() {
        val files = sources.filter { linked.containsMatchIn(it.readText()) }.map { it.name }.toSet()
        assertEquals("a link in running text is as small as its text; only a note's text has them", linksInText, files)
    }
}
