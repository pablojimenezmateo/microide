package dev.pjimenez.microide

import android.Manifest
import android.content.Context
import android.content.ContextWrapper
import android.content.pm.PackageManager
import androidx.activity.compose.LocalActivityResultRegistryOwner
import androidx.activity.result.ActivityResultRegistry
import androidx.activity.result.ActivityResultRegistryOwner
import androidx.activity.result.contract.ActivityResultContract
import androidx.compose.runtime.CompositionLocalProvider
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.test.hasSetTextAction
import androidx.compose.ui.test.hasText
import androidx.compose.ui.test.junit4.v2.createComposeRule
import androidx.compose.ui.test.onNodeWithText
import androidx.compose.ui.test.performClick
import androidx.compose.ui.test.performTextInput
import androidx.core.app.ActivityOptionsCompat
import androidx.test.ext.junit.runners.AndroidJUnit4
import androidx.test.platform.app.InstrumentationRegistry
import dev.pjimenez.microide.bridge.Bridge
import dev.pjimenez.microide.ui.NotesPlace
import dev.pjimenez.microide.ui.ReminderSection
import dev.pjimenez.microide.ui.theme.MicroideTheme
import dev.pjimenez.microide.ui.theme.Page
import java.io.File
import org.junit.After
import org.junit.Assert.assertEquals
import org.junit.Before
import org.junit.Rule
import org.junit.Test
import org.junit.runner.RunWith

@RunWith(AndroidJUnit4::class)
class ReminderSectionOnTheDeviceTest {
    @get:Rule
    val compose = createComposeRule()

    private val instrumentation = InstrumentationRegistry.getInstrumentation()
    private val context: Context = instrumentation.targetContext
    private val root = File(context.cacheDir, "reminder-section-test")
    private val asked = mutableListOf<Any?>()
    private lateinit var place: NotesPlace

    private val withoutPermission = object : ContextWrapper(context) {
        override fun checkSelfPermission(permission: String): Int = PackageManager.PERMISSION_DENIED
    }

    private val refusing = object : ActivityResultRegistryOwner {
        override val activityResultRegistry = object : ActivityResultRegistry() {
            override fun <I, O> onLaunch(requestCode: Int, contract: ActivityResultContract<I, O>, input: I, options: ActivityOptionsCompat?) {
                asked += input
                dispatchResult(requestCode, false)
            }
        }
    }

    @Before
    fun showTheSection() {
        root.deleteRecursively()
        File(root, "files/notes").mkdirs()
        File(root, "files/notes/plan.md").writeText("plan\n")
        val bridge = Bridge(File(root, "files"), File(root, "no-backup").apply { mkdirs() })
        instrumentation.runOnMainSync {
            place = NotesPlace()
            place.start({ bridge.openNotes("test phone") }, {}, {})
        }
        compose.setContent {
            CompositionLocalProvider(LocalContext provides withoutPermission, LocalActivityResultRegistryOwner provides refusing) {
                MicroideTheme { Page { ReminderSection(place, "plan.md") } }
            }
        }
        awaitText("Remind in 15 Minutes")
    }

    @After
    fun closeTheNotes() {
        instrumentation.runOnMainSync { place.shutDown() }
        root.deleteRecursively()
    }

    private fun awaitText(text: String) =
        compose.waitUntil(10_000) { compose.onAllNodes(hasText(text, substring = true)).fetchSemanticsNodes().isNotEmpty() }

    @Test
    fun aChoiceSetsTheReminderAsksToShowItAndItCanBeRemoved() {
        assertEquals("nothing is asked before a reminder is set", emptyList<Any?>(), asked)
        compose.onNodeWithText("Remove Reminder").assertDoesNotExist()
        compose.onNodeWithText("Remind in 1 Hour").performClick()
        awaitText("Reminder: ")
        compose.waitUntil(10_000) { asked.isNotEmpty() }
        assertEquals(listOf<Any?>(Manifest.permission.POST_NOTIFICATIONS), asked)
        compose.onNodeWithText("Remove Reminder").performClick()
        compose.waitUntil(10_000) { compose.onAllNodes(hasText("Reminder: ", substring = true)).fetchSemanticsNodes().isEmpty() }
    }

    @Test
    fun aTypedTimeIsPreviewedAndARefusedOneSaysWhy() {
        compose.onNodeWithText("Remind Me…").performClick()
        awaitText("When should plan remind you?")
        compose.onNode(hasSetTextAction()).performTextInput("soonish")
        compose.onNodeWithText("Remind").performClick()
        awaitText("Can't read that time.")
        assertEquals("a refused time asks for nothing", emptyList<Any?>(), asked)
        compose.onNodeWithText("Cancel").performClick()
        compose.onNodeWithText("Remind Me…").performClick()
        compose.onNode(hasSetTextAction()).performTextInput("every day 9:00")
        awaitText("Reminds about plan every day 09:00, next on ")
        compose.onNodeWithText("Remind").performClick()
        awaitText("Reminder: every day 09:00")
    }
}
