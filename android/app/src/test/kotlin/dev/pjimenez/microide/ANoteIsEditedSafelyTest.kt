package dev.pjimenez.microide

import androidx.compose.runtime.snapshots.Snapshot
import dev.pjimenez.microide.bridge.SavedNote
import dev.pjimenez.microide.ui.LinePrefix
import dev.pjimenez.microide.ui.Loaded
import dev.pjimenez.microide.ui.NoteEditor
import dev.pjimenez.microide.ui.NoteEditors
import dev.pjimenez.microide.ui.MAX_KEPT_CHARACTERS
import dev.pjimenez.microide.ui.Shaped
import dev.pjimenez.microide.ui.UnsavedText
import dev.pjimenez.microide.ui.insertParagraph
import dev.pjimenez.microide.ui.toggleLinePrefix
import dev.pjimenez.microide.ui.wrapSelection
import kotlinx.coroutines.CompletableDeferred
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotSame
import org.junit.Assert.assertSame
import org.junit.Assert.assertTrue
import org.junit.Test

class ANoteIsEditedSafelyTest {
    private var disk = "first"
    private val writes = mutableListOf<Pair<String, String>>()
    private val written = mutableListOf<String>()
    private var answer: suspend (String) -> Loaded<SavedNote> = { Loaded.Ready(SavedNote(it, "")) }
    private val replaced = mutableListOf<String>()
    private var notOpen: Loaded.Failed? = null
    private val editors = NoteEditors { path -> newEditor(path) }
    private val editor = newEditor("n.md")

    private fun newEditor(path: String) = NoteEditor(
        path,
        CoroutineScope(Dispatchers.Unconfined),
        read = { Loaded.Ready(disk) },
        write = { editor, base, text ->
            writes += base to text
            written += editor.path
            answer(text)
        },
        wasSaved = { _, kept -> notOpen ?: Loaded.Ready(disk != kept.base && kept.text in replaced + disk) },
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
    fun italicIsAddedToBoldNotTakenFromIt() {
        assertEquals(Shaped("***x***", 3, 4), wrapSelection("**x**", 2, 3, "*"))
        assertEquals(Shaped("**x**", 2, 3), wrapSelection("***x***", 3, 4, "*"))
        assertEquals(Shaped("*x*", 1, 2), wrapSelection("***x***", 3, 4, "**"))
        assertEquals(Shaped("x", 0, 1), wrapSelection("*x*", 1, 2, "*"))
    }

    @Test
    fun theScreenAsksForAnEditorWithoutMakingOne() {
        Snapshot.takeSnapshot().run {
            try {
                enter { assertEquals(null, editors.shown("a.md")) }
            } finally {
                dispose()
            }
        }
        val opened = editors.open("a.md")
        assertSame(opened, editors.shown("a.md"))
    }

    @Test
    fun editorsFollowAMoveInOneStepForWhoeverReadsThem() {
        val first = editors.open("work/a.md")
        first.refresh()
        first.content.edit { append(" and unsaved") }
        val second = editors.open("work/b.md")
        val applied = mutableListOf<Int>()
        Snapshot.sendApplyNotifications()
        val watching = Snapshot.registerApplyObserver { changed, _ -> applied += changed.size }
        try {
            editors.follow("work", "home")
        } finally {
            watching.dispose()
        }
        assertEquals(listOf("home/a.md", "home/b.md"), listOf(first.path, second.path))
        assertEquals("both paths changed in one applied snapshot", listOf(2), applied)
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

    @Test
    fun aNoteThatCouldNotBeSavedIsKeptWhileAnotherIsOpened() {
        val refused = editors.open("n.md")
        refused.refresh()
        answer = { Loaded.Failed("full") }
        refused.content.edit { replace(0, length, "mine") }
        refused.save()
        editors.open("other.md")
        assertEquals(listOf(refused), editors.withNotice)
        assertSame(refused, editors.open("n.md"))
        assertEquals("mine", refused.content.text.toString())

        answer = { Loaded.Ready(SavedNote(it, "")) }
        refused.save()
        assertEquals(emptyList<NoteEditor>(), editors.withNotice)
        editors.open("third.md")
        assertNotSame("a saved one is let go", refused, editors.open("n.md"))
    }

    @Test
    fun aPictureStoredAfterTheEditorIsLeftIsStillLinkedAndSaved() {
        val left = editors.open("n.md")
        left.refresh()
        val stored = CompletableDeferred<Loaded<String>>()
        left.attach { stored.await() }
        left.save()
        editors.open("other.md")
        assertSame(left, editors.open("n.md"))
        stored.complete(Loaded.Ready("![p](attachments/p.jpg)"))
        assertEquals("first" to left.content.text.toString(), writes.last())
        assertTrue(writes.last().second.contains("![p](attachments/p.jpg)"))
        assertFalse(left.mustStay)
    }

    @Test
    fun aPictureForANoteThatIsNotLoadedYetWaitsForItsText() {
        editor.attach { Loaded.Ready("P") }
        assertEquals("P\n\nfirst", editor.content.text.toString())
        assertEquals(listOf("first" to "P\n\nfirst"), writes)
    }

    private fun refuse(path: String, text: String): NoteEditor {
        answer = { Loaded.Failed("full") }
        return editors.open(path).also {
            it.refresh()
            it.content.edit { replace(0, length, text) }
            it.save()
        }
    }

    @Test
    fun unsavedTextComesBackAndIsSavedFromTheTextItBeganFrom() {
        refuse("n.md", "mine")
        val kept = editors.unsaved()
        assertEquals(listOf(UnsavedText("n.md", "first", "mine")), kept)

        writes.clear()
        disk = "changed meanwhile"
        answer = { Loaded.Ready(SavedNote("merged", "")) }
        val afterwards = NoteEditors { path -> newEditor(path) }
        afterwards.restore(kept)
        val restored = afterwards.open("n.md")
        restored.refresh()
        assertEquals("mine", restored.content.text.toString())
        afterwards.saveAll()
        assertEquals(listOf("first" to "mine"), writes)
        assertEquals("merged", restored.content.text.toString())
        assertEquals(emptyList<UnsavedText>(), afterwards.unsaved())
    }

    @Test
    fun textThatWasSavedJustBeforeTheAppEndedIsNotUnsavedWhenItComesBack() {
        val afterwards = NoteEditors { path -> newEditor(path) }
        disk = "mine"
        afterwards.restore(listOf(UnsavedText("n.md", "first", "mine")))

        afterwards.saveAll()

        assertEquals("the save reached the disk before the app ended: nothing is written again", emptyList<Pair<String, String>>(), writes)
        assertEquals(emptyList<UnsavedText>(), afterwards.unsaved())
        val restored = afterwards.open("n.md")
        restored.content.edit { replace(0, length, "mine and more") }
        restored.save()
        assertEquals("and the next edit begins from what is on disk", listOf("mine" to "mine and more"), writes)
    }

    @Test
    fun textThatWasSavedAndThenChangedElsewhereGivesWayToTheChange() {
        replaced += "mine"
        disk = "theirs"
        val afterwards = NoteEditors { path -> newEditor(path) }
        afterwards.restore(listOf(UnsavedText("n.md", "first", "mine")))

        afterwards.saveAll()

        assertEquals("the save landed before the change: it is not written over it", emptyList<Pair<String, String>>(), writes)
        assertEquals("theirs", afterwards.open("n.md").content.text.toString())
    }

    @Test
    fun whatIsTypedAfterARestoreIsAnEditOfTheTextThatWasSaved() {
        replaced += "mine"
        disk = "theirs"
        val afterwards = NoteEditors { path -> newEditor(path) }
        afterwards.restore(listOf(UnsavedText("n.md", "first", "mine")))
        val restored = afterwards.open("n.md")
        restored.content.edit { append(" and more") }

        restored.save()

        assertEquals(listOf("mine" to "mine and more"), writes)
    }

    @Test
    fun aRestoredTextIsStillLookedForOnceTheNotesOpenAtASecondTry() {
        replaced += "mine"
        disk = "theirs"
        val afterwards = NoteEditors { path -> newEditor(path) }
        afterwards.restore(listOf(UnsavedText("n.md", "first", "mine")))
        notOpen = Loaded.Failed("no space")
        answer = { Loaded.Failed("no space") }
        afterwards.saveAll()
        assertEquals("no space", afterwards.open("n.md").problem)
        writes.clear()

        notOpen = null
        afterwards.saveAll()

        assertEquals(emptyList<Pair<String, String>>(), writes)
        assertEquals("theirs", afterwards.open("n.md").content.text.toString())
    }

    @Test
    fun aTextTooLongToKeepIsKnownBeforeTheAppEnds() {
        val long = refuse("long.md", "x".repeat(MAX_KEPT_CHARACTERS))
        val short = refuse("short.md", "mine")
        assertFalse(editors.outlivesTheApp(long))
        assertTrue(editors.outlivesTheApp(short))
        assertEquals(listOf("short.md"), editors.unsaved().map { it.path })
    }

    @Test
    fun unsavedTextFollowsItsNoteToANewNameAndGoesWithADeletedOne() {
        val renamed = refuse("a.md", "mine")
        val moved = refuse("Old/Deep/b.md", "mine")
        val deleted = refuse("c.md", "mine")
        val beside = refuse("Older/d.md", "mine")
        editors.follow("a.md", "z.md")
        editors.follow("Old", "New")
        editors.follow("c.md", null)
        assertEquals(listOf(renamed, moved, beside), editors.withNotice)
        assertSame(renamed, editors.open("z.md"))
        assertEquals(listOf("z.md", "New/Deep/b.md", "Older/d.md"), editors.unsaved().map { it.path })

        written.clear()
        answer = { Loaded.Ready(SavedNote(it, "")) }
        editors.saveAll()
        deleted.save()
        assertEquals(listOf("z.md", "New/Deep/b.md", "Older/d.md"), written)
        assertNotSame(deleted, editors.open("c.md"))
    }

    @Test
    fun aPictureThatFailsAfterTheEditorIsLeftIsStillReported() {
        val left = editors.open("n.md")
        left.refresh()
        val stored = CompletableDeferred<Loaded<String>>()
        left.attach { stored.await() }
        editors.open("other.md")
        stored.complete(Loaded.Failed("full"))
        editors.open("third.md")
        assertEquals(listOf(left), editors.withNotice)
        assertEquals("full", left.pictureProblem)
        assertFalse(left.isRefused)
        left.forgetPictureProblem()
        assertEquals(emptyList<NoteEditor>(), editors.withNotice)
    }

    @Test
    fun aClashFoundOnLeavingSaysWhereTheTextIs() {
        val left = editors.open("n.md")
        left.refresh()
        answer = { Loaded.Ready(SavedNote("theirs", "n (conflict).md")) }
        left.content.edit { replace(0, length, "mine") }
        left.save()
        editors.open("other.md")
        assertEquals(listOf(left), editors.withNotice)
        left.forgetCopy()
        assertEquals(emptyList<NoteEditor>(), editors.withNotice)
    }
}
