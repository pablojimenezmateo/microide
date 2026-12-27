package dev.pjimenez.microide

import java.io.File
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test

class QuestionsAreAskedByOneControlTest {
    private val sources = File("src/main/kotlin/dev/pjimenez/microide")
    private val theme = File(sources, "ui/theme")
    private val outsideTheTheme = sources.walkTopDown().filter { it.extension == "kt" && !it.startsWith(theme) }.toList()
    private val ownKeepAnswer = Regex("""\bTextAction\s*\(\s*"Keep\b""")

    @Test
    fun theSourcesAreFound() {
        assertTrue("the app's sources are where this test looks", outsideTheTheme.size >= 20)
        assertTrue("the question control gives the Keep answer", ownKeepAnswer.containsMatchIn(File(theme, "Controls.kt").readText()))
    }

    @Test
    fun noScreenBuildsAQuestionOfItsOwn() {
        val found = outsideTheTheme.flatMap { file ->
            file.readLines().withIndex().filter { (_, line) -> ownKeepAnswer.containsMatchIn(line) }
                .map { (at, line) -> "${file.relativeTo(sources)}:${at + 1}: ${line.trim()}" }
        }
        assertEquals("a question with its Keep answer is Question or AskFirst of ui/theme", emptyList<String>(), found)
    }
}
