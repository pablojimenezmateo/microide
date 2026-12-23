package dev.pjimenez.microide

import dev.pjimenez.microide.ui.Screen
import dev.pjimenez.microide.ui.changedAt
import dev.pjimenez.microide.ui.entryName
import dev.pjimenez.microide.ui.folderDisplay
import dev.pjimenez.microide.ui.isWithinNotes
import dev.pjimenez.microide.ui.moveDestinations
import dev.pjimenez.microide.ui.opensOutside
import dev.pjimenez.microide.ui.photoName
import dev.pjimenez.microide.ui.sampleSize
import dev.pjimenez.microide.ui.sharedText
import java.time.ZoneId
import java.time.ZonedDateTime
import java.util.Locale
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Before
import org.junit.Test

class TheNotesListIsReadableTest {
    private val now = ZonedDateTime.of(2026, 12, 22, 18, 30, 0, 0, ZoneId.of("Europe/Madrid"))

    @Before
    fun english() = Locale.setDefault(Locale.ENGLISH)

    @Test
    fun aChangeShowsTheTimeTodayAndTheDateBefore() {
        assertEquals("09:05", changedAt(now.withHour(9).withMinute(5).toInstant().toEpochMilli(), now))
        assertEquals("21 Dec", changedAt(now.minusDays(1).toInstant().toEpochMilli(), now))
        assertEquals("22 Dec 2025", changedAt(now.minusYears(1).toInstant().toEpochMilli(), now))
    }

    @Test
    fun aFolderAndANoteAreNamedLikeOnTheDesktop() {
        assertEquals("Notes", folderDisplay(""))
        assertEquals("Work › Deep", folderDisplay("Work/Deep"))
        assertEquals("plan", entryName("Work/plan.md", folder = false))
        assertEquals("old.md", entryName("Work/old.md", folder = true))
    }

    @Test
    fun aMoveOffersOnlyPlacesThatChangeSomething() {
        val folders = listOf("Home", "Work", "Work/Deep", "Workshop")
        assertEquals(listOf("", "Home", "Work/Deep", "Workshop"), moveDestinations("Work/plan.md", false, folders))
        assertEquals(listOf("Home", "Workshop"), moveDestinations("Work", true, folders))
    }

    @Test
    fun leavingAFolderLeavesEveryScreenInsideItAndNoOther() {
        assertTrue(Screen.Notes("Work").isWithinNotes("Work"))
        assertTrue(Screen.NotesEntry("Work/plan.md", folder = false).isWithinNotes("Work"))
        assertFalse(Screen.Notes("Workshop").isWithinNotes("Work"))
        assertFalse(Screen.Notes("").isWithinNotes("Work"))
        assertFalse(Screen.Hosts.isWithinNotes("Work"))
    }

    @Test
    fun onlyWebAndMailLinksLeaveTheApp() {
        assertTrue(opensOutside("https://example.org"))
        assertTrue(opensOutside("mailto:a@example.org"))
        assertFalse(opensOutside("other.md"))
        assertFalse(opensOutside("intent://x"))
        assertFalse(opensOutside("file:///x"))
    }

    @Test
    fun aLargePictureIsReadSmaller() {
        assertEquals(1, sampleSize(800, 600))
        assertEquals(4, sampleSize(8000, 6000))
    }

    @Test
    fun aSharedPageKeepsItsTitleAndItsLinkOnce() {
        assertEquals("Title\nhttps://example.org", sharedText("Title", "https://example.org"))
        assertEquals("Title https://example.org", sharedText("Title", "Title https://example.org"))
        assertEquals("Title", sharedText("Title", null))
        assertEquals("", sharedText(null, " "))
    }

    @Test
    fun aPhotoIsNamedByWhenItWasTaken() {
        assertEquals("photo-2026-12-22-183000.jpg", photoName(now.toLocalDateTime()))
    }
}
