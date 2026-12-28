package dev.pjimenez.microide

import android.os.SystemClock
import androidx.test.ext.junit.runners.AndroidJUnit4
import androidx.test.platform.app.InstrumentationRegistry
import dev.pjimenez.microide.bridge.Bridge
import dev.pjimenez.microide.bridge.Notes
import dev.pjimenez.microide.ui.NotesPlace
import java.io.File
import java.util.concurrent.atomic.AtomicInteger
import org.junit.After
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Before
import org.junit.Test
import org.junit.runner.RunWith

@RunWith(AndroidJUnit4::class)
class NotesLinkLifetimeOnTheDeviceTest {
    private val instrumentation = InstrumentationRegistry.getInstrumentation()
    private val root = File(instrumentation.targetContext.cacheDir, "link-lifetime-test")
    private val links = AtomicInteger()
    private val ended = AtomicInteger()
    private lateinit var bridge: Bridge
    private lateinit var place: NotesPlace

    private val open = { bridge.openNotes("test phone") }
    private val link = { _: Notes -> links.incrementAndGet().let {} }

    @Before
    fun openTheNotesOnTheScreen() {
        root.deleteRecursively()
        bridge = Bridge(File(root, "files").apply { mkdirs() }, File(root, "no-backup").apply { mkdirs() })
        onMain {
            place = NotesPlace()
            place.show()
            place.start(open, link, {})
        }
        await("the notes are linked at the start") { links.get() == 1 && place.holdsLink }
    }

    @After
    fun closeTheNotes() {
        onMain { place.shutDown() }
        root.deleteRecursively()
    }

    @Test
    fun leavingTheScreenEndsTheLinkAndComingBackLinksAgain() {
        onMain { place.hide(onWifi = true) }
        await("off the screen the link ends once its sync is over") { !place.holdsLink }
        assertEquals("nothing linked the notes meanwhile", 1, links.get())

        onMain { place.show() }
        await("back on the screen the notes are linked again") { links.get() == 2 }
        assertTrue(place.holdsLink)
    }

    @Test
    fun aBackgroundSyncOfAStoppedAppLinksForItsRunOnly() {
        onMain { place.hide(onWifi = true) }
        await("off the screen the link ends") { !place.holdsLink }

        onMain { place.syncInBackground(onWifi = true, open, link, {}) { ended.incrementAndGet() } }
        await("the run links the notes afresh and ends") { links.get() == 2 && ended.get() == 1 }
        await("and the link ends with it") { !place.holdsLink }
    }

    @Test
    fun aBackgroundSyncOfAClosedAppAttendsTheRemindersBeforeItEnds() {
        onMain { place.shutDown() }
        val attended = AtomicInteger()
        val attendedAtTheEnd = AtomicInteger(-1)
        onMain {
            place = NotesPlace()
            place.syncInBackground(onWifi = true, open, link, { attended.incrementAndGet() }) { attendedAtTheEnd.set(attended.get()) }
        }
        await("the run ends") { attendedAtTheEnd.get() >= 0 }
        assertTrue("the next reminder is armed by then", attendedAtTheEnd.get() >= 1)
    }

    @Test
    fun aBackgroundSyncGivesWayWhenTheAppIsOpenedAndTheLinkStays() {
        onMain {
            place.hide(onWifi = true)
            place.syncInBackground(onWifi = true, open, link, {}) { ended.incrementAndGet() }
            place.show()
        }
        assertEquals("the run ends at once", 1, ended.get())
        await("the notes are linked") { links.get() == 2 }
        instrumentation.waitForIdleSync()
        assertTrue("and stay linked on the screen", place.holdsLink)
    }

    private fun onMain(act: () -> Unit) = instrumentation.runOnMainSync(act)

    private fun await(what: String, reached: () -> Boolean) {
        val deadline = SystemClock.uptimeMillis() + 10_000
        while (!reached()) {
            assertTrue(what, SystemClock.uptimeMillis() < deadline)
            SystemClock.sleep(20)
        }
    }
}
