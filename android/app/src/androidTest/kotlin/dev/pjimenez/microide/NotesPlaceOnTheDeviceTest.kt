package dev.pjimenez.microide

import android.content.Context
import android.net.Uri
import android.os.SystemClock
import androidx.activity.compose.LocalActivityResultRegistryOwner
import androidx.activity.result.ActivityResultRegistry
import androidx.activity.result.ActivityResultRegistryOwner
import androidx.activity.result.contract.ActivityResultContract
import androidx.compose.runtime.CompositionLocalProvider
import androidx.compose.ui.test.junit4.v2.createComposeRule
import androidx.compose.ui.test.onNodeWithText
import androidx.compose.ui.test.performClick
import androidx.core.app.ActivityOptionsCompat
import androidx.test.ext.junit.runners.AndroidJUnit4
import androidx.test.platform.app.InstrumentationRegistry
import dev.pjimenez.microide.bridge.Bridge
import dev.pjimenez.microide.bridge.secondsNow
import dev.pjimenez.microide.ui.AppState
import dev.pjimenez.microide.ui.NoteEditorScreen
import dev.pjimenez.microide.ui.Screen
import dev.pjimenez.microide.ui.Shared
import dev.pjimenez.microide.ui.UnsavedText
import dev.pjimenez.microide.ui.picturesFolder
import dev.pjimenez.microide.ui.theme.MicroideTheme
import java.io.File
import java.util.concurrent.CountDownLatch
import java.util.concurrent.atomic.AtomicInteger
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.cancel
import kotlinx.coroutines.launch
import kotlinx.coroutines.runBlocking
import org.junit.After
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Before
import org.junit.Rule
import org.junit.Test
import org.junit.runner.RunWith

private val PHOTO = byteArrayOf(1, 2, 3)

@RunWith(AndroidJUnit4::class)
class NotesPlaceOnTheDeviceTest {
    @get:Rule
    val compose = createComposeRule()

    private val instrumentation = InstrumentationRegistry.getInstrumentation()
    private val context: Context = instrumentation.targetContext
    private val root = File(context.cacheDir, "notes-place-test")
    private val files = File(root, "files")
    private val note = File(files, "notes/n.md")
    private lateinit var bridge: Bridge
    private lateinit var state: AppState

    @Before
    fun oneNote() {
        root.deleteRecursively()
        note.parentFile!!.mkdirs()
        note.writeText("first\n")
        bridge = Bridge(files, File(root, "no-backup").apply { mkdirs() })
        onMain { state = AppState() }
    }

    @After
    fun closeTheNotes() {
        onMain { state.notes.shutDown() }
        root.deleteRecursively()
        picturesFolder(context).deleteRecursively()
    }

    private fun onMain(act: () -> Unit) = instrumentation.runOnMainSync(act)

    private fun await(what: String, reached: () -> Boolean) {
        val deadline = SystemClock.uptimeMillis() + 10_000
        while (!reached()) {
            assertTrue(what, SystemClock.uptimeMillis() < deadline)
            SystemClock.sleep(20)
        }
    }

    private fun openTheNotes() = onMain { state.notes.start({ bridge.openNotes("test phone") }, {}, {}) }

    private fun aCameraThatReturnsBeforeTheNotesAreOpen() = object : ActivityResultRegistryOwner {
        override val activityResultRegistry = object : ActivityResultRegistry() {
            override fun <I, O> onLaunch(requestCode: Int, contract: ActivityResultContract<I, O>, input: I, options: ActivityOptionsCompat?) {
                context.contentResolver.openOutputStream(input as Uri)!!.use { it.write(PHOTO) }
                dispatchResult(requestCode, true)
            }
        }
    }

    @Test
    fun aPhotoTakenBeforeTheAppEndedIsAddedOnceTheNotesAreOpen() {
        onMain { state.notes.editors.restore(listOf(UnsavedText("n.md", "first\n", "first\nmine\n"))) }
        val editor = state.notes.editors.shown("n.md")!!
        compose.setContent {
            CompositionLocalProvider(LocalActivityResultRegistryOwner provides aCameraThatReturnsBeforeTheNotesAreOpen()) {
                MicroideTheme { NoteEditorScreen(state.notes, editor) }
            }
        }
        compose.onNodeWithText("Camera").performClick()
        compose.waitForIdle()
        assertNull("nothing failed yet", editor.pictureProblem)

        openTheNotes()

        await("the photo is linked in the saved note") { "](attachments/photo-" in note.readText() }
        assertTrue("with the text typed before", "mine" in note.readText())
        val stored = File(note.parentFile, "attachments").listFiles().orEmpty()
        assertEquals("the photo is stored once", listOf(PHOTO.toList()), stored.map { it.readBytes().toList() })
        await("and its copy is removed") { picturesFolder(context).listFiles().orEmpty().isEmpty() }
        assertNull(editor.pictureProblem)
    }

    @Test
    fun theRemindersAreAttendedOnceTheNotesOpenAndAfterEachChange() {
        val attended = AtomicInteger()
        onMain { state.notes.start({ bridge.openNotes("test phone") }, {}, { attended.incrementAndGet() }) }
        await("at the start") { attended.get() >= 1 }
        await("the notes are open") { state.notes.revision.second == 1 }
        runBlocking(Dispatchers.Main) {
            val before = attended.get()
            assertEquals("a change that fails half way may have moved a reminder", "refused", state.notes.change { error("refused") })
            assertTrue("before the change is over", attended.get() > before)
        }
    }

    @Test
    fun anOpenedNotesReminderIsSeen() {
        val reminder = File(files, "notes/.reminders/n.md")
        openTheNotes()
        runBlocking(Dispatchers.Main) {
            assertNull(state.notes.change { it.remind("n.md", "1h", secondsNow() - 2 * 60 * 60) })
            assertNull(state.notes.change { it.ringDue(secondsNow()) })
        }
        assertTrue("it rang and was not seen", reminder.exists())
        onMain { state.notes.seen("n.md") }
        await("the PC can follow") { !reminder.exists() }
    }

    @Test
    fun aRenameIsFinishedAfterItsScreenIsLeft() {
        openTheNotes()
        onMain {
            state.open(Screen.Notes(""))
            state.open(Screen.Note("n.md"))
            state.open(Screen.NotesEntry("n.md", folder = false))
        }
        val screen = CoroutineScope(Dispatchers.Main)
        val running = CountDownLatch(1)
        val mayGoOn = CountDownLatch(1)
        screen.launch {
            state.notes.change {
                running.countDown()
                mayGoOn.await()
            }
        }
        running.await()
        onMain { screen.launch { state.notes.rename("n.md", isFolder = false, name = "renamed") } }
        instrumentation.waitForIdleSync()
        onMain { state.back() }
        screen.cancel()
        mayGoOn.countDown()

        await("the pages of the old name are left") { state.screen == Screen.Notes("") }
        assertTrue("the note has its new name", File(note.parentFile, "renamed.md").exists())
        assertEquals("the lists read the notes again after both changes", 3, state.notes.revision.second)
    }

    @Test
    fun aSharedTextIsAddedOnceAndTheScreenLeftMeanwhileStaysLeft() {
        openTheNotes()
        onMain {
            state.share(Shared("shared", emptyList()))
            state.addShared(context, "n.md")
            state.addShared(context, "n.md")
            state.back()
        }
        await("the share is taken") { state.shared == null }
        assertEquals("first\n\nshared\n", note.readText())
        assertEquals("the page of the note is not opened over another", Screen.Hosts, state.screen)
    }
}
