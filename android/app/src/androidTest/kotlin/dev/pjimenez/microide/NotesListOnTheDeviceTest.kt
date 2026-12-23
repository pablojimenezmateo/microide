package dev.pjimenez.microide

import androidx.activity.ComponentActivity
import androidx.compose.foundation.text.input.TextFieldState
import androidx.compose.ui.test.assertIsDisplayed
import androidx.compose.ui.test.hasSetTextAction
import androidx.compose.ui.test.junit4.v2.createAndroidComposeRule
import androidx.compose.ui.test.onNodeWithText
import androidx.compose.ui.test.performClick
import androidx.compose.ui.test.performTextInput
import androidx.test.ext.junit.runners.AndroidJUnit4
import dev.pjimenez.microide.bridge.DeletedNote
import dev.pjimenez.microide.ui.DeletedNotes
import dev.pjimenez.microide.ui.Loaded
import dev.pjimenez.microide.ui.NotesList
import dev.pjimenez.microide.ui.NotesListing
import dev.pjimenez.microide.ui.NotesRow
import dev.pjimenez.microide.ui.theme.MicroideTheme
import dev.pjimenez.microide.ui.theme.Tone
import org.junit.Assert.assertEquals
import org.junit.Rule
import org.junit.Test
import org.junit.runner.RunWith

@RunWith(AndroidJUnit4::class)
class NotesListOnTheDeviceTest {
    @get:Rule
    val compose = createAndroidComposeRule<ComponentActivity>()

    private val done = mutableListOf<String>()

    private fun show(rows: List<NotesRow>, query: String = "", refusal: String? = null) = compose.setContent {
        MicroideTheme {
            NotesList(
                NotesListing(Loaded.Ready(rows), query, "Synced with qa." to Tone.Muted),
                TextFieldState(query),
                onSync = { done += "sync" },
                onFolder = { done += "folder $it" },
                onNote = { done += "note $it" },
            ) { name, isFolder ->
                done += "create $name $isFolder"
                refusal
            }
        }
    }

    @Test
    fun aRowOpensItsFolderOrItsNote() {
        show(listOf(NotesRow("Work", "Work", true, "Folder"), NotesRow("plan", "plan.md", false, "09:05")))
        compose.onNodeWithText("Work").performClick()
        compose.onNodeWithText("plan").performClick()
        compose.onNodeWithText("Synced with qa.").performClick()
        compose.runOnIdle { assertEquals(listOf("folder Work", "note plan.md", "sync"), done) }
    }

    @Test
    fun aRefusedNameKeepsTheEditorOpenAndSaysWhy() {
        show(emptyList(), refusal = "A note named “plan” already exists here.")
        compose.onNodeWithText("No notes here yet.").assertIsDisplayed()
        compose.onNodeWithText("New note").performClick()
        compose.onAllNodes(hasSetTextAction())[1].performTextInput("plan")
        compose.onNodeWithText("Create").performClick()
        compose.onNodeWithText("A note named “plan” already exists here.").assertIsDisplayed()
        compose.onNodeWithText("Create").assertIsDisplayed()
        compose.runOnIdle { assertEquals(listOf("create plan false"), done) }
    }

    @Test
    fun aSearchShowsTheMatchingLineAndOffersNoNewNote() {
        show(listOf(NotesRow("plan", "Work/plan.md", false, "Work · 09:05", "call the plumber")), query = "plumb")
        compose.onNodeWithText("call the plumber").assertIsDisplayed()
        compose.onNodeWithText("New note").assertDoesNotExist()
    }

    @Test
    fun aDeletedNoteSaysWhereItWasAndIsRestored() {
        compose.setContent {
            MicroideTheme {
                DeletedNotes(listOf(DeletedNote("n 2.md", "plan", "Work", false, 0)), null) { done += it }
            }
        }
        compose.onNodeWithText("plan").assertIsDisplayed()
        compose.onNodeWithText("Restore").performClick()
        compose.runOnIdle { assertEquals(listOf("n 2.md"), done) }
    }
}
