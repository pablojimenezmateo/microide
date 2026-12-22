package dev.pjimenez.microide

import androidx.activity.ComponentActivity
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import androidx.compose.ui.test.junit4.v2.createAndroidComposeRule
import androidx.compose.ui.test.onNodeWithText
import androidx.compose.ui.test.performClick
import androidx.test.ext.junit.runners.AndroidJUnit4
import dev.pjimenez.microide.bridge.KeptTwice
import dev.pjimenez.microide.bridge.NotesState
import dev.pjimenez.microide.bridge.NotesStatus
import dev.pjimenez.microide.ui.NotesActions
import dev.pjimenez.microide.ui.NotesSyncPage
import dev.pjimenez.microide.ui.theme.MicroideTheme
import org.junit.Assert.assertEquals
import org.junit.Rule
import org.junit.Test
import org.junit.runner.RunWith

@RunWith(AndroidJUnit4::class)
class NotesPageOnTheDeviceTest {
    @get:Rule
    val compose = createAndroidComposeRule<ComponentActivity>()

    private val done = mutableListOf<String>()
    private val actions = NotesActions(
        sync = { done += "sync" },
        relink = { done += "relink" },
        deleteHeld = { done += "delete" },
        keepHeld = { done += "keep" },
        forgetCopies = { done += "forget" },
    )
    private var status by mutableStateOf<NotesStatus?>(null)
    private var problem by mutableStateOf<String?>(null)
    private var copies by mutableStateOf<List<KeptTwice>>(emptyList())

    private fun show() = compose.setContent { MicroideTheme { NotesSyncPage(status, problem, copies, actions) } }

    private fun press(label: String) = compose.onNodeWithText(label).performClick()

    @Test
    fun aMassDeletionIsAskedAboutAndGoneOnceAnswered() {
        status = NotesStatus(NotesState.Synced, "desk", heldDeletes = 40)
        show()
        compose.onNodeWithText("The hub removed 40 notes at once. Remove them here too?").assertExists()
        press("Delete Them")
        press("Keep Them")
        assertEquals(listOf("delete", "keep"), done)
        status = NotesStatus(NotesState.Synced, "desk")
        compose.onNodeWithText("Delete Them").assertDoesNotExist()
        press("Sync now")
        assertEquals("sync", done.last())
    }

    @Test
    fun aFailureToLinkSaysWhyAndIsTriedAgain() {
        problem = "No host is the notes hub"
        show()
        compose.onNodeWithText("No host is the notes hub.").assertExists()
        press("Try again")
        assertEquals(listOf("relink"), done)
    }

    @Test
    fun aCopyIsShownUntilTheUserHasSeenIt() {
        status = NotesStatus(NotesState.Synced, "desk")
        copies = listOf(KeptTwice("Work/plan.md", "Work/plan 🌱.md"))
        show()
        compose.onNodeWithText("this phone's is in plan 🌱.", substring = true).assertExists()
        press("Got it")
        assertEquals(listOf("forget"), done)
    }
}
