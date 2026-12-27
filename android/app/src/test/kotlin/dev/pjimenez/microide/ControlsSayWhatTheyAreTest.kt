package dev.pjimenez.microide

import java.io.File
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test

class ControlsSayWhatTheyAreTest {
    private val ui = File("src/main/kotlin/dev/pjimenez/microide/ui")
    private val sources = ui.walkTopDown().filter { it.extension == "kt" }.toList()
    private val field = Regex("""\bBasicTextField\s*\(""")
    private val ownView = Regex("""\)\s*:\s*View\s*\(""")
    private val pressed = Regex("""\.pointerInput\s*\(""")
    private val described = Regex("""\bcontentDescription\s*=""")

    private fun unnamed(source: String, control: Regex): List<String> =
        functionsOf(source).filter { (_, body) -> control.containsMatchIn(body) && !described.containsMatchIn(body) }.keys.toList()

    private fun unnamedIn(control: Regex): List<String> =
        sources.flatMap { file -> unnamed(file.readText(), control).map { "${file.relativeTo(ui)}: $it" } }

    @Test
    fun theRuleSeesAFieldWithoutADescription() {
        val silent = "fun Silent() {\n    BasicTextField(state = state)\n}\n"
        val named = "fun Named() {\n    BasicTextField(state = state, modifier = Modifier.semantics { contentDescription = label })\n}\n"
        assertEquals(listOf("Silent"), unnamed(silent + named, field))
    }

    @Test
    fun theFieldsTheKeysAndTheTerminalAreFound() {
        val fields = sources.count { field.containsMatchIn(it.readText()) }
        val views = sources.count { ownView.containsMatchIn(it.readText()) }
        val keys = sources.count { pressed.containsMatchIn(it.readText()) }
        assertTrue("the text fields ($fields), the app's own views ($views) and what takes presses itself ($keys) are where this test looks", fields >= 2 && views >= 1 && keys >= 1)
    }

    @Test
    fun aTextFieldSaysWhatItIsFor() {
        assertEquals("a text field has a contentDescription: empty, it shows a screen reader nothing else", emptyList<String>(), unnamedIn(field))
    }

    @Test
    fun whatTakesPressesItselfSaysWhatItIs() {
        assertEquals("a control built on pointerInput has a contentDescription", emptyList<String>(), unnamedIn(pressed))
    }

    @Test
    fun aViewOfTheAppsOwnSaysWhatItIs() {
        val silent = sources.filter { ownView.containsMatchIn(it.readText()) && !described.containsMatchIn(it.readText()) }.map { it.relativeTo(ui).path }
        assertEquals("a View the app draws itself sets its contentDescription", emptyList<String>(), silent)
    }
}
