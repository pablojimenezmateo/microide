package dev.pjimenez.microide

import dev.pjimenez.microide.bridge.SavedNote
import dev.pjimenez.microide.ui.LinePrefix
import dev.pjimenez.microide.ui.Loaded
import dev.pjimenez.microide.ui.NoteEditor
import dev.pjimenez.microide.ui.Shaped
import dev.pjimenez.microide.ui.insertParagraph
import dev.pjimenez.microide.ui.toggleLinePrefix
import dev.pjimenez.microide.ui.wrapSelection
import kotlinx.coroutines.CompletableDeferred
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import org.junit.Assert.assertEquals
import org.junit.Test

class ANoteIsEditedSafelyTest {
    private var disk = "first"
    private val writes = mutableListOf<Pair<String, String>>()
    private var answer: suspend (String) -> Loaded<SavedNote> = { Loaded.Ready(SavedNote(it, "")) }
    private val editor = NoteEditor(
        "n.md",
        CoroutineScope(Dispatchers.Unconfined),
        read = { Loaded.Ready(disk) },
        write = { base, text ->
            writes += base to text
            answer(text)
        },
        onSaved = {},
    )

    private fun type(text: String) = editor.content.edit { replace(0, length, text) }

    @Test
    fun onlyAChangeIsSavedAndEachSaveNamesTheOneBefore() {
        editor.refresh()
        editor.save()
        type("second")
        editor.save()
        editor.save()
        type("third")
        editor.save()
        assertEquals(listOf("first" to "second", "second" to "third"), writes)
    }

    @Test
    fun aPulledChangeIsShownOnlyWhileNothingIsUnsaved() {
        editor.refresh()
        disk = "pulled"
        editor.refresh()
        assertEquals("pulled", editor.content.text.toString())
        type("mine")
        disk = "pulled again"
        editor.refresh()
        assertEquals("mine", editor.content.text.toString())
    }

    @Test
    fun aMergedSaveIsShownAndTextTypedMeanwhileIsKept() {
        editor.refresh()
        answer = { Loaded.Ready(SavedNote("$it + theirs", "")) }
        type("mine")
        editor.save()
        assertEquals("mine + theirs", editor.content.text.toString())

        val slow = CompletableDeferred<Loaded<SavedNote>>()
        answer = { slow.await() }
        type("more")
        editor.save()
        type("more typed")
        slow.complete(Loaded.Ready(SavedNote("more + theirs", "")))
        assertEquals("more typed", editor.content.text.toString())
        answer = { Loaded.Ready(SavedNote(it, "")) }
        editor.save()
        assertEquals("more" to "more typed", writes.last())
    }

    @Test
    fun aFailedSaveSaysWhyAndIsTriedAgain() {
        editor.refresh()
        answer = { Loaded.Failed("full") }
        type("mine")
        editor.save()
        assertEquals("full", editor.problem)
        answer = { Loaded.Ready(SavedNote(it, "")) }
        editor.save()
        assertEquals(null, editor.problem)
        assertEquals(listOf("first" to "mine", "first" to "mine"), writes)
    }

    @Test
    fun aMarkIsPutAroundTheSelectionAndTakenAwayAgain() {
        val bold = wrapSelection("a word b", 2, 6, "**")
        assertEquals(Shaped("a **word** b", 4, 8), bold)
        assertEquals(Shaped("a word b", 2, 6), wrapSelection(bold.text, bold.start, bold.end, "**"))
        assertEquals(Shaped("****", 2, 2), wrapSelection("", 0, 0, "**"))
    }

    @Test
    fun aLineBecomesATaskAListItemAHeadingAndPlainAgain() {
        assertEquals(Shaped("a\n- [ ] milk", 12, 12), toggleLinePrefix("a\nmilk", 6, 6, LinePrefix.Task))
        assertEquals("a\n- milk", toggleLinePrefix("a\n- [x] milk", 12, 12, LinePrefix.Bullet).text)
        assertEquals("a\nmilk", toggleLinePrefix("a\n- milk", 8, 8, LinePrefix.Bullet).text)
        assertEquals("  - [ ] a\n  - [ ] b", toggleLinePrefix("  a\n  - b", 0, 9, LinePrefix.Task).text)
        assertEquals(Shaped("# ", 2, 2), toggleLinePrefix("", 0, 0, LinePrefix.Heading))
    }

    @Test
    fun aPictureGetsAParagraphOfItsOwn() {
        assertEquals(Shaped("a\n\nP\n\nb", 6, 6), insertParagraph("a\nb", 1, 1, "P"))
        assertEquals(Shaped("a\n\nP\n\n", 6, 6), insertParagraph("a", 1, 1, "P"))
        assertEquals(Shaped("P\n\n", 3, 3), insertParagraph("", 0, 0, "P"))
        assertEquals("a\n\nP\n\nb", insertParagraph("a\n\n\n\nb", 3, 3, "P").text)
    }
}
