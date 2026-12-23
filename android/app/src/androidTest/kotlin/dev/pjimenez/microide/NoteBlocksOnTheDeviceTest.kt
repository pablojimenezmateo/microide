package dev.pjimenez.microide

import androidx.activity.ComponentActivity
import androidx.compose.ui.test.assertIsOff
import androidx.compose.ui.test.assertIsOn
import androidx.compose.ui.test.junit4.v2.createAndroidComposeRule
import androidx.compose.ui.test.onNodeWithText
import androidx.compose.ui.test.performClick
import androidx.test.ext.junit.runners.AndroidJUnit4
import dev.pjimenez.microide.bridge.BlockKind
import dev.pjimenez.microide.bridge.BlockMarker
import dev.pjimenez.microide.bridge.NoteBlock
import dev.pjimenez.microide.bridge.NoteRun
import dev.pjimenez.microide.ui.NoteBlocks
import dev.pjimenez.microide.ui.theme.MicroideTheme
import org.junit.Assert.assertEquals
import org.junit.Rule
import org.junit.Test
import org.junit.runner.RunWith

@RunWith(AndroidJUnit4::class)
class NoteBlocksOnTheDeviceTest {
    @get:Rule
    val compose = createAndroidComposeRule<ComponentActivity>()

    private fun text(vararg words: String) = words.map { listOf(NoteRun(it)) }

    @Test
    fun aTaskShowsItsStateAndATapNamesItsLine() {
        val toggled = mutableListOf<Int>()
        compose.setContent {
            MicroideTheme {
                NoteBlocks(
                    listOf(
                        NoteBlock(BlockKind.Paragraph, text("milk"), indent = 1, marker = BlockMarker.TaskOpen, sourceLine = 3),
                        NoteBlock(BlockKind.Paragraph, text("bread"), indent = 1, marker = BlockMarker.TaskDone, sourceLine = 4),
                    ),
                ) { toggled += it.sourceLine }
            }
        }
        compose.onNodeWithText("milk").assertIsOff().performClick()
        compose.onNodeWithText("bread").assertIsOn()
        compose.runOnIdle { assertEquals(listOf(3), toggled) }
    }

    @Test
    fun aTableAndAMissingImageAreShown() {
        compose.setContent {
            MicroideTheme {
                NoteBlocks(
                    listOf(
                        NoteBlock(BlockKind.Table, text("a", "b", "1", "2"), aligns = listOf("left", "right")),
                        NoteBlock(BlockKind.Image, text("the plan")),
                    ),
                ) {}
            }
        }
        listOf("a", "b", "1", "2", "Image not found: the plan").forEach { compose.onNodeWithText(it).assertExists() }
    }
}
